/*
 * PROJECT:     LiberNT WDDM tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     GPU virtual addresses of the test GPU's miniport: page tables, address spaces and submissions
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "wddmgpu.h"

C_ASSERT(TESTGPU_PAGE_SIZE == PAGE_SIZE);
C_ASSERT(TESTGPU_TABLE_ENTRIES * sizeof(ULONG64) == TESTGPU_PAGE_SIZE);

VOID GpuQueryMmuCaps(DXGK_GPUMMUCAPS *Caps)
{
    RtlZeroMemory(Caps, sizeof(*Caps));
    Caps->ReadOnlyMemorySupported = 1;
    Caps->ZeroInPteSupported = 1;
    Caps->PageTableUpdateMode = (DriverOptions & TESTGPU_OPTION_CPU_TABLES) ? DXGK_PAGETABLEUPDATE_CPU_VIRTUAL :
                                DXGK_PAGETABLEUPDATE_GPU_VIRTUAL;
    Caps->VirtualAddressBitCount = TESTGPU_VIRTUAL_BITS;
    Caps->PageTableLevelCount = TESTGPU_TABLE_LEVELS;
}

NTSTATUS GpuQueryPageTableLevel(ULONG Level, DXGK_PAGE_TABLE_LEVEL_DESC *Description)
{
    if (Level >= TESTGPU_TABLE_LEVELS)
        return STATUS_INVALID_PARAMETER;
    Description->PageTableIndexBitCount = TESTGPU_TABLE_BITS;
    Description->PageTableSegmentId = TESTGPU_SEGMENT;
    Description->PagingProcessPageTableSegmentId = TESTGPU_SEGMENT;
    Description->PageTableSizeInBytes = TESTGPU_PAGE_SIZE;
    Description->PageTableAlignmentInBytes = TESTGPU_PAGE_SIZE;
    return STATUS_SUCCESS;
}

static ULONG64 Aperture[TESTGPU_APERTURE_SIZE >> PAGE_SHIFT];

VOID GpuSetAperture(PWDDMGPU_DEVICE Device, SIZE_T Index, ULONG64 Address)
{
    ASSERT(Index < RTL_NUMBER_OF(Aperture));
    ASSERT((Address & (PAGE_SIZE - 1)) == 0);
    ASSERT(Address >> PAGE_SHIFT <= MAXULONG);
    Aperture[Index] = Address;
    GpuWrite(Device, TESTGPU_REG_APERTURE_INDEX, (ULONG)Index);
    GpuWrite(Device, TESTGPU_REG_APERTURE_PAGE, (ULONG)(Address >> PAGE_SHIFT));
}

ULONG64 GpuPhysicalAddress(ULONG SegmentId, ULONG64 Address)
{
    ASSERT(SegmentId <= TESTGPU_SEGMENT_APERTURE);
    if (SegmentId == TESTGPU_SEGMENT_APERTURE)
    {
        ASSERT(Address < TESTGPU_APERTURE_SIZE);
        ASSERT(Aperture[Address >> PAGE_SHIFT] != 0);
        return Aperture[Address >> PAGE_SHIFT] + (Address & (PAGE_SIZE - 1));
    }
    return SegmentId != 0 ? TESTGPU_ADDRESS_VRAM | Address : Address;
}

static ULONG64 NativeEntry(const DXGK_PTE *Entry)
{
    ULONG64 Value;

    if (Entry->Zero)
        return TESTGPU_ENTRY_ZERO;
    if (!Entry->Valid)
        return 0;
    ASSERT(Entry->PageAddress <= (TESTGPU_ENTRY_ADDRESS & ~TESTGPU_ADDRESS_VRAM) >> PAGE_SHIFT);
    Value = GpuPhysicalAddress((ULONG)Entry->Segment, Entry->PageAddress << PAGE_SHIFT) | TESTGPU_ENTRY_VALID;
    return Entry->ReadOnly ? Value | TESTGPU_ENTRY_READ_ONLY : Value;
}

BOOLEAN GpuUpdatePageTable(PDXGKARG_BUILDPAGINGBUFFER Paging, PTESTGPU_COMMAND *Command, ULONG Room)
{
    const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *Update = &Paging->UpdatePageTable;
    ULONG Index = Paging->MultipassOffset, Run;
    ULONG64 Value, Increment;

    ASSERT(Update->PageTableLevel < TESTGPU_TABLE_LEVELS);
    ASSERT(Update->StartIndex < TESTGPU_TABLE_ENTRIES);
    ASSERT(Update->NumPageTableEntries <= TESTGPU_TABLE_ENTRIES - Update->StartIndex);
    if (Update->UpdateMode == DXGK_PAGETABLEUPDATE_CPU_VIRTUAL)
    {
        volatile ULONG64 *Table = Update->PageTableAddress.CpuVirtual;

        for (Index = 0; Index < Update->NumPageTableEntries; Index++)
            Table[Update->StartIndex + Index] = NativeEntry(&Update->pPageTableEntries[Update->Flags.Repeat ? 0 : Index]);
        KeMemoryBarrier();
        return TRUE;
    }
    for (; Index < Update->NumPageTableEntries; Index += Run, Room--)
    {
        if (Room == 0)
        {
            Paging->MultipassOffset = Index;
            return FALSE;
        }
        Value = NativeEntry(&Update->pPageTableEntries[Update->Flags.Repeat ? 0 : Index]);
        Increment = 0;
        Run = 1;
        if (Update->Flags.Repeat)
        {
            Run = Update->NumPageTableEntries - Index;
        }
        else if (Index + 1 < Update->NumPageTableEntries)
        {
            Increment = NativeEntry(&Update->pPageTableEntries[Index + 1]) - Value;
            if (Increment != 0 && Increment != PAGE_SIZE)
                Increment = 0;
            while (Index + Run < Update->NumPageTableEntries &&
                   NativeEntry(&Update->pPageTableEntries[Index + Run]) == Value + Run * Increment)
            {
                Run++;
            }
        }
        RtlZeroMemory(*Command, sizeof(**Command));
        (*Command)->Operation = TESTGPU_CMD_ENTRIES;
        (*Command)->Length = Run * sizeof(ULONG64);
        (*Command)->Source = Value;
        (*Command)->SourcePitch = (ULONG)Increment;
        if (Update->UpdateMode == DXGK_PAGETABLEUPDATE_GPU_PHYSICAL)
        {
            (*Command)->Operation |= TESTGPU_CMD_PHYSICAL;
            (*Command)->Target = GpuPhysicalAddress(Update->PageTableAddress.GpuPhysical.SegmentId,
                                                    Update->PageTableAddress.GpuPhysical.SegmentOffset);
        }
        else
        {
            (*Command)->Target = Update->PageTableAddress.GpuVirtual;
        }
        (*Command)->Target += (Update->StartIndex + Index) * sizeof(ULONG64);
        (*Command)++;
    }
    return TRUE;
}

NTSTATUS APIENTRY GpuCreateProcess(IN_CONST_HANDLE hAdapter, INOUT_PDXGKARG_CREATEPROCESS pArgs)
{
    PTESTGPU_TRACE_RECORD Record = TRACE3(CreateProcess, pArgs->hDxgkProcess, pArgs->Flags.Value, pArgs->NumPasid);

    UNREFERENCED_PARAMETER(hAdapter);
    pArgs->hKmdProcess = pArgs->hDxgkProcess;
    return TraceDone(Record, STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuDestroyProcess(IN_CONST_HANDLE hAdapter, IN_CONST_HANDLE hKmdProcess)
{
    UNREFERENCED_PARAMETER(hAdapter);
    return TraceDone(TRACE1(DestroyProcess, hKmdProcess), STATUS_SUCCESS);
}

SIZE_T APIENTRY GpuGetRootPageTableSize(IN_CONST_HANDLE hAdapter, INOUT_PDXGKARG_GETROOTPAGETABLESIZE pArgs)
{
    UNREFERENCED_PARAMETER(hAdapter);
    TraceDone(TRACE2(GetRootPageTableSize, pArgs->NumberOfPte, pArgs->PhysicalAdapterIndex), STATUS_SUCCESS);
    pArgs->NumberOfPte = TESTGPU_TABLE_ENTRIES;
    return TESTGPU_PAGE_SIZE;
}

VOID APIENTRY GpuSetRootPageTable(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_SETROOTPAGETABLE pSetPageTable)
{
    PWDDMGPU_CONTEXT Context = (PWDDMGPU_CONTEXT)pSetPageTable->hContext;

    UNREFERENCED_PARAMETER(hAdapter);
    TraceDone(TRACE5(SetRootPageTable, Context, Context->Node, pSetPageTable->Address.SegmentId, pSetPageTable->Address.SegmentOffset,
                     pSetPageTable->NumEntries), STATUS_SUCCESS);
    ASSERT((pSetPageTable->Address.SegmentOffset & (PAGE_SIZE - 1)) == 0);
    Context->Root = GpuPhysicalAddress(pSetPageTable->Address.SegmentId, pSetPageTable->Address.SegmentOffset) | TESTGPU_ROOT_ENABLE;
}

VOID GpuSubmit(PWDDMGPU_DEVICE Device, ULONG Node, ULONG64 Address, ULONG64 Root, ULONG Length, ULONG Fence)
{
    Device->Engines[Node].Submitted = Fence;
    GpuWrite(Device, TESTGPU_ENGINE(Node, TESTGPU_ENGINE_ADDRESS_LOW), (ULONG)Address);
    GpuWrite(Device, TESTGPU_ENGINE(Node, TESTGPU_ENGINE_ADDRESS_HIGH), (ULONG)(Address >> 32));
    GpuWrite(Device, TESTGPU_ENGINE(Node, TESTGPU_ENGINE_ROOT_LOW), (ULONG)Root);
    GpuWrite(Device, TESTGPU_ENGINE(Node, TESTGPU_ENGINE_ROOT_HIGH), (ULONG)(Root >> 32));
    GpuWrite(Device, TESTGPU_ENGINE(Node, TESTGPU_ENGINE_LENGTH), Length);
    GpuWrite(Device, TESTGPU_ENGINE(Node, TESTGPU_ENGINE_FENCE), Fence);
    GpuWrite(Device, TESTGPU_ENGINE(Node, TESTGPU_ENGINE_SUBMIT), 1);
}

NTSTATUS APIENTRY GpuSubmitCommandVirtual(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_SUBMITCOMMANDVIRTUAL pSubmitCommand)
{
    PWDDMGPU_DEVICE Device = (PWDDMGPU_DEVICE)hAdapter;
    PWDDMGPU_CONTEXT Context = (PWDDMGPU_CONTEXT)pSubmitCommand->hContext;
    ULONG Node = pSubmitCommand->NodeOrdinal;
    PTESTGPU_TRACE_RECORD Record = TRACE7(SubmitCommandVirtual, Node, pSubmitCommand->SubmissionFenceId, pSubmitCommand->Flags.Value,
                                          pSubmitCommand->DmaBufferSize, pSubmitCommand->DmaBufferVirtualAddress,
                                          Context ? Context->Root : 0, pSubmitCommand->VidPnSourceId);

    ASSERT(Node < TESTGPU_ENGINES);
    ASSERT(Context != NULL);
    ASSERT(Context->Root != 0);
    GpuSubmit(Device, Node, pSubmitCommand->DmaBufferVirtualAddress, Context->Root, pSubmitCommand->DmaBufferSize,
              pSubmitCommand->SubmissionFenceId);
    return TraceDone(Record, STATUS_SUCCESS);
}
