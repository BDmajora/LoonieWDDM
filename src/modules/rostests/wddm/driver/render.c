/*
 * PROJECT:     LiberNT WDDM tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Allocations, command buffers, paging and engine recovery of the test GPU's miniport
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "wddmgpu.h"

#define PATCH_TARGET    0
#define PATCH_SOURCE    1

/* An address outside the segment stays outside VRAM, so the device faults on it */
static ULONG64 VramAddress(ULONG64 Address)
{
    ULONG64 Offset = Address - TESTGPU_SEGMENT_BASE;

    if (Address < TESTGPU_SEGMENT_BASE || Offset >= TESTGPU_VRAM_SIZE)
        Offset = TESTGPU_VRAM_SIZE | (Address & 0xFFFFFFFF);
    return TESTGPU_ADDRESS_VRAM | Offset;
}

static ULONG64 SegmentAddress(ULONG SegmentId, ULONG64 Address)
{
    if (SegmentId != TESTGPU_SEGMENT_APERTURE)
        return VramAddress(Address);
    ASSERT(Address >= TESTGPU_APERTURE_BASE);
    ASSERT(Address - TESTGPU_APERTURE_BASE < TESTGPU_APERTURE_SIZE);
    return TESTGPU_ADDRESS_APERTURE | (Address - TESTGPU_APERTURE_BASE);
}

NTSTATUS APIENTRY GpuCreateDevice(IN_CONST_HANDLE hAdapter, INOUT_PDXGKARG_CREATEDEVICE pCreateDevice)
{
    PTESTGPU_TRACE_RECORD Record = TRACE2(CreateDevice, pCreateDevice->hDevice, pCreateDevice->Flags.Value);

    pCreateDevice->hDevice = (HANDLE)hAdapter;
    return TraceDone(Record, STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuDestroyDevice(IN_CONST_HANDLE hDevice)
{
    return TraceDone(TRACE1(DestroyDevice, hDevice), STATUS_SUCCESS);
}

/* Windows 11 gives the physical addresses of DMA buffers without a segment even to a card that needs logical ones */
static BOOLEAN BufferInAperture(VOID)
{
    return (DriverOptions & TESTGPU_OPTION_IOMMU) && (DriverOptions & TESTGPU_OPTION_GPU_MMU);
}

NTSTATUS APIENTRY GpuCreateContext(IN_CONST_HANDLE hDevice, INOUT_PDXGKARG_CREATECONTEXT pCreateContext)
{
    PTESTGPU_TRACE_RECORD Record = TRACE4(CreateContext, pCreateContext->NodeOrdinal, pCreateContext->EngineAffinity,
                                          pCreateContext->Flags.Value, pCreateContext->PrivateDriverDataSize);
    PWDDMGPU_CONTEXT Context;

    if (pCreateContext->NodeOrdinal >= TESTGPU_ENGINES)
        return TraceDone(Record, STATUS_INVALID_PARAMETER);
    Context = ExAllocatePoolWithTag(NonPagedPoolNx, sizeof(*Context), WDDMGPU_TAG);
    if (!Context)
        return TraceDone(Record, STATUS_NO_MEMORY);
    Context->Device = (PWDDMGPU_DEVICE)hDevice;
    Context->Node = pCreateContext->NodeOrdinal;
    Context->Virtual = pCreateContext->Flags.VirtualAddressing;
    Context->Root = TESTGPU_ROOT_NONE;
    Context->System = pCreateContext->hContext;
    pCreateContext->hContext = Context;
    RtlZeroMemory(&pCreateContext->ContextInfo, sizeof(pCreateContext->ContextInfo));
    pCreateContext->ContextInfo.DmaBufferSize = WDDMGPU_DMA_SIZE;
    pCreateContext->ContextInfo.DmaBufferSegmentSet = Context->Virtual || BufferInAperture() ? 1 << (TESTGPU_SEGMENT_APERTURE - 1) : 0;
    pCreateContext->ContextInfo.AllocationListSize = 256;
    pCreateContext->ContextInfo.PatchLocationListSize = 2 * WDDMGPU_DMA_SIZE / sizeof(TESTGPU_COMMAND);
    pCreateContext->ContextInfo.Caps.NoPatchingRequired = Context->Virtual;
    return TraceDone(Record, STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuDestroyContext(IN_CONST_HANDLE hContext)
{
    PWDDMGPU_CONTEXT Context = (PWDDMGPU_CONTEXT)hContext;
    PTESTGPU_TRACE_RECORD Record = TRACE1(DestroyContext, Context->Node);

    ExFreePoolWithTag(Context, WDDMGPU_TAG);
    return TraceDone(Record, STATUS_SUCCESS);
}

ULONG BytesPerPixel(D3DDDIFORMAT Format)
{
    switch (Format)
    {
        case D3DDDIFMT_P8: return 1;
        case D3DDDIFMT_R5G6B5: return 2;
        case D3DDDIFMT_R8G8B8: return 3;
        case D3DDDIFMT_A16B16G16R16F: return 8;
        default: return 4;
    }
}

static BOOLEAN DescribeSurface(PTESTGPU_ALLOCATION_DATA Data, ULONG Width, ULONG Height, D3DDDIFORMAT Format, ULONG Flags,
                               ULONG Source)
{
    ULONG64 Pitch = ALIGN_UP_BY((ULONG64)Width * BytesPerPixel(Format), TESTGPU_PITCH_ALIGNMENT);
    ULONG64 Size = Pitch * Height;

    if (Size == 0 || Size > TESTGPU_VRAM_SIZE)
        return FALSE;
    RtlZeroMemory(Data, sizeof(*Data));
    Data->Magic = TESTGPU_ALLOCATION_MAGIC;
    Data->Flags = Flags;
    Data->Width = Width;
    Data->Height = Height;
    Data->Pitch = (ULONG)Pitch;
    Data->Format = Format;
    Data->Size = (ULONG)Size;
    Data->Source = Source;
    return TRUE;
}

NTSTATUS APIENTRY GpuGetStandardAllocation(IN_CONST_HANDLE hAdapter,
                                           INOUT_PDXGKARG_GETSTANDARDALLOCATIONDRIVERDATA pGetStandardAllocationDriverData)
{
    INOUT_PDXGKARG_GETSTANDARDALLOCATIONDRIVERDATA Args = pGetStandardAllocationDriverData;
    PTESTGPU_TRACE_RECORD Record =
        TRACE3(GetStandardAllocation, Args->StandardAllocationType, Args->pAllocationPrivateDriverData, Args->AllocationPrivateDriverDataSize);
    TESTGPU_ALLOCATION_DATA Data;
    BOOLEAN Valid;

    UNREFERENCED_PARAMETER(hAdapter);

    switch (Args->StandardAllocationType)
    {
        case D3DKMDT_STANDARDALLOCATION_SHAREDPRIMARYSURFACE:
            Valid = DescribeSurface(&Data, Args->pCreateSharedPrimarySurfaceData->Width, Args->pCreateSharedPrimarySurfaceData->Height,
                                    Args->pCreateSharedPrimarySurfaceData->Format, TESTGPU_ALLOCATION_PRIMARY | TESTGPU_ALLOCATION_CPU_VISIBLE,
                                    Args->pCreateSharedPrimarySurfaceData->VidPnSourceId);
            break;

        case D3DKMDT_STANDARDALLOCATION_SHADOWSURFACE:
            Valid = DescribeSurface(&Data, Args->pCreateShadowSurfaceData->Width, Args->pCreateShadowSurfaceData->Height,
                                    Args->pCreateShadowSurfaceData->Format, TESTGPU_ALLOCATION_CPU_VISIBLE, 0);
            if (Valid)
                Args->pCreateShadowSurfaceData->Pitch = Data.Pitch;
            break;

        case D3DKMDT_STANDARDALLOCATION_STAGINGSURFACE:
            Valid = DescribeSurface(&Data, Args->pCreateStagingSurfaceData->Width, Args->pCreateStagingSurfaceData->Height,
                                    D3DDDIFMT_A8R8G8B8, TESTGPU_ALLOCATION_CPU_VISIBLE, 0);
            if (Valid)
                Args->pCreateStagingSurfaceData->Pitch = Data.Pitch;
            break;

        case D3DKMDT_STANDARDALLOCATION_GDISURFACE:
            Valid = DescribeSurface(&Data, Args->pCreateGdiSurfaceData->Width, Args->pCreateGdiSurfaceData->Height,
                                    Args->pCreateGdiSurfaceData->Format, TESTGPU_ALLOCATION_CPU_VISIBLE, 0);
            if (Valid)
                Args->pCreateGdiSurfaceData->Pitch = Data.Pitch;
            break;

        default:
            return TraceDone(Record, STATUS_NOT_SUPPORTED);
    }
    if (!Valid)
        return TraceDone(Record, STATUS_INVALID_PARAMETER);
    if (Args->pAllocationPrivateDriverData)
    {
        if (Args->AllocationPrivateDriverDataSize < sizeof(Data))
            return TraceDone(Record, STATUS_BUFFER_TOO_SMALL);
        RtlCopyMemory(Args->pAllocationPrivateDriverData, &Data, sizeof(Data));
    }
    Args->AllocationPrivateDriverDataSize = sizeof(Data);
    Args->ResourcePrivateDriverDataSize = 0;
    return TraceDone(Record, STATUS_SUCCESS);
}

static PWDDMGPU_ALLOCATION NewAllocation(PVOID PrivateData, ULONG Size, D3DKMT_HANDLE Handle)
{
    PTESTGPU_ALLOCATION_DATA Data = PrivateData;
    PWDDMGPU_ALLOCATION Allocation;

    if (!Data || Size < sizeof(*Data) || Data->Magic != TESTGPU_ALLOCATION_MAGIC || Data->Size == 0 || Data->Size > TESTGPU_VRAM_SIZE)
        return NULL;
    Allocation = ExAllocatePoolWithTag(NonPagedPoolNx, sizeof(*Allocation), WDDMGPU_TAG);
    if (!Allocation)
        return NULL;
    Allocation->Data = *Data;
    Allocation->Handle = Handle;
    return Allocation;
}

NTSTATUS APIENTRY GpuCreateAllocation(IN_CONST_HANDLE hAdapter, INOUT_PDXGKARG_CREATEALLOCATION pCreateAllocation)
{
    PTESTGPU_TRACE_RECORD Record =
        TRACE4(CreateAllocation, pCreateAllocation->NumAllocations, pCreateAllocation->Flags.Value, pCreateAllocation->hResource,
               pCreateAllocation->NumAllocations ? pCreateAllocation->pAllocationInfo[0].PrivateDriverDataSize : 0);
    PWDDMGPU_ALLOCATION Allocation;
    DXGK_ALLOCATIONINFO *Info;
    PWDDMGPU_DEVICE Device = (PWDDMGPU_DEVICE)hAdapter;
    ULONG Index;

    for (Index = 0; Index < pCreateAllocation->NumAllocations; Index++)
    {
        Info = &pCreateAllocation->pAllocationInfo[Index];
        Allocation = NewAllocation(Info->pPrivateDriverData, Info->PrivateDriverDataSize, 0);
        if (!Allocation)
        {
            while (Index-- > 0)
                ExFreePoolWithTag(pCreateAllocation->pAllocationInfo[Index].hAllocation, WDDMGPU_TAG);
            return TraceDone(Record, STATUS_INVALID_PARAMETER);
        }
        Info->Alignment = 0;
        Info->Size = Allocation->Data.Size;
        Info->PitchAlignedSize = 0;
        Info->HintedBank.Value = 0;
        Info->PreferredSegment.Value = 0;
        Info->PreferredSegment.SegmentId0 = TESTGPU_SEGMENT;
        Info->SupportedReadSegmentSet = 1 << (TESTGPU_SEGMENT - 1);
        Info->SupportedWriteSegmentSet = 1 << (TESTGPU_SEGMENT - 1);
        Info->EvictionSegmentSet = 0;
        Info->MaximumRenamingListLength = 0;
        Info->hAllocation = Allocation;
        Info->Flags.Value = 0;
        Info->Flags.CpuVisible = (Allocation->Data.Flags & TESTGPU_ALLOCATION_CPU_VISIBLE) != 0;
        /* Windows 11 stops when it draws the desktop of a WDDM 2.2 driver into video memory */
        if ((DriverOptions & TESTGPU_OPTION_TIMINGS) && (DriverOptions & TESTGPU_OPTION_GPU_MMU) &&
            !(Allocation->Data.Flags & (TESTGPU_ALLOCATION_PRIMARY | TESTGPU_ALLOCATION_UPLOAD)))
        {
            Info->PreferredSegment.SegmentId0 = TESTGPU_SEGMENT_APERTURE;
            Info->SupportedReadSegmentSet = 1 << (TESTGPU_SEGMENT_APERTURE - 1);
            Info->SupportedWriteSegmentSet = 1 << (TESTGPU_SEGMENT_APERTURE - 1);
        }
        if (DriverOptions & TESTGPU_OPTION_APERTURE)
            Info->FlagsWddm2.AccessedPhysically = 1;
        Info->pAllocationUsageHint = NULL;
        Info->AllocationPriority = D3DDDI_ALLOCATIONPRIORITY_NORMAL;
    }
    InterlockedAdd(&Device->Allocations, pCreateAllocation->NumAllocations);
    return TraceDone(Record, STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuDestroyAllocation(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_DESTROYALLOCATION pDestroyAllocation)
{
    PTESTGPU_TRACE_RECORD Record =
        TRACE3(DestroyAllocation, pDestroyAllocation->NumAllocations, pDestroyAllocation->Flags.Value, pDestroyAllocation->hResource);
    PWDDMGPU_DEVICE Device = (PWDDMGPU_DEVICE)hAdapter;
    ULONG Index;

    for (Index = 0; Index < pDestroyAllocation->NumAllocations; Index++)
        ExFreePoolWithTag(pDestroyAllocation->pAllocationList[Index], WDDMGPU_TAG);
    InterlockedAdd(&Device->Allocations, -(LONG)pDestroyAllocation->NumAllocations);
    return TraceDone(Record, STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuDescribeAllocation(IN_CONST_HANDLE hAdapter, INOUT_PDXGKARG_DESCRIBEALLOCATION pDescribeAllocation)
{
    PWDDMGPU_ALLOCATION Allocation = pDescribeAllocation->hAllocation;
    PTESTGPU_TRACE_RECORD Record = TRACE3(DescribeAllocation, Allocation, Allocation->Data.Width, Allocation->Data.Height);

    UNREFERENCED_PARAMETER(hAdapter);

    pDescribeAllocation->Width = Allocation->Data.Width;
    pDescribeAllocation->Height = Allocation->Data.Height;
    pDescribeAllocation->Format = (D3DDDIFORMAT)Allocation->Data.Format;
    pDescribeAllocation->MultisampleMethod.NumSamples = 1;
    pDescribeAllocation->MultisampleMethod.NumQualityLevels = 0;
    pDescribeAllocation->RefreshRate.Numerator = Allocation->Data.Refresh ? Allocation->Data.Refresh : 60;
    pDescribeAllocation->RefreshRate.Denominator = 1;
    pDescribeAllocation->PrivateDriverFormatAttribute = 0;
    return TraceDone(Record, STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuOpenAllocation(IN_CONST_HANDLE hDevice, IN_CONST_PDXGKARG_OPENALLOCATION pOpenAllocation)
{
    PTESTGPU_TRACE_RECORD Record = TRACE3(OpenAllocation, pOpenAllocation->NumAllocations, pOpenAllocation->Flags.Value,
                                          pOpenAllocation->NumAllocations ? pOpenAllocation->pOpenAllocation[0].hAllocation : 0);
    DXGK_OPENALLOCATIONINFO *Info;
    ULONG Index;

    UNREFERENCED_PARAMETER(hDevice);

    for (Index = 0; Index < pOpenAllocation->NumAllocations; Index++)
    {
        Info = &pOpenAllocation->pOpenAllocation[Index];
        Info->hDeviceSpecificAllocation = NewAllocation(Info->pPrivateDriverData, Info->PrivateDriverDataSize, Info->hAllocation);
        if (!Info->hDeviceSpecificAllocation)
        {
            while (Index-- > 0)
                ExFreePoolWithTag(pOpenAllocation->pOpenAllocation[Index].hDeviceSpecificAllocation, WDDMGPU_TAG);
            return TraceDone(Record, STATUS_INVALID_PARAMETER);
        }
    }
    return TraceDone(Record, STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuCloseAllocation(IN_CONST_HANDLE hDevice, IN_CONST_PDXGKARG_CLOSEALLOCATION pCloseAllocation)
{
    PTESTGPU_TRACE_RECORD Record = TRACE1(CloseAllocation, pCloseAllocation->NumAllocations);
    ULONG Index;

    UNREFERENCED_PARAMETER(hDevice);

    for (Index = 0; Index < pCloseAllocation->NumAllocations; Index++)
        ExFreePoolWithTag(pCloseAllocation->pOpenHandleList[Index], WDDMGPU_TAG);
    return TraceDone(Record, STATUS_SUCCESS);
}

static VOID AddPatch(D3DDDI_PATCHLOCATIONLIST **Patches, ULONG Allocation, ULONG Slot, ULONG Offset, ULONG CommandOffset)
{
    D3DDDI_PATCHLOCATIONLIST *Patch = (*Patches)++;

    RtlZeroMemory(Patch, sizeof(*Patch));
    Patch->AllocationIndex = Allocation;
    Patch->SlotId = Slot;
    Patch->DriverId = Slot;
    Patch->AllocationOffset = Offset;
    Patch->PatchOffset = CommandOffset + (Slot == PATCH_TARGET ? FIELD_OFFSET(TESTGPU_COMMAND, Target) : FIELD_OFFSET(TESTGPU_COMMAND, Source));
    Patch->SplitOffset = CommandOffset;
}

/* dxgkrnl calls Patch only for allocations that moved since the addresses the driver was given here */
static VOID PrePatch(PVOID DmaBuffer, const D3DDDI_PATCHLOCATIONLIST *Patches, const D3DDDI_PATCHLOCATIONLIST *End,
                     const DXGK_ALLOCATIONLIST *Allocations)
{
    for (; Patches != End; Patches++)
    {
        const DXGK_ALLOCATIONLIST *Allocation = &Allocations[Patches->AllocationIndex];

        if (Allocation->SegmentId != 0)
            *(UNALIGNED ULONG64 *)((PUCHAR)DmaBuffer + Patches->PatchOffset) =
                SegmentAddress(Allocation->SegmentId, Allocation->PhysicalAddress.QuadPart) + Patches->AllocationOffset;
    }
}

static NTSTATUS TranslateCommands(PDXGKARG_RENDER Render)
{
    const TESTGPU_USER_COMMAND *Input = Render->pCommand;
    ULONG Count = Render->CommandLength / sizeof(*Input);
    PTESTGPU_COMMAND Output = Render->pDmaBuffer;
    D3DDDI_PATCHLOCATIONLIST *Patches = Render->pPatchLocationListOut;
    TESTGPU_USER_COMMAND Command;
    ULONG Index, Offset;

    if (Count == 0 || Render->CommandLength % sizeof(*Input) != 0)
        return STATUS_ILLEGAL_INSTRUCTION;
    if (Count > Render->DmaSize / sizeof(*Output) || 2 * Count > Render->PatchLocationListOutSize)
        return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
    for (Index = 0; Index < Count; Index++)
    {
        Command = Input[Index];
        Offset = Index * sizeof(*Output);
        if (Command.TargetIndex != TESTGPU_NO_ALLOCATION)
        {
            if (Command.TargetIndex >= Render->AllocationListSize || Command.Command.Target > MAXULONG)
                return STATUS_ILLEGAL_INSTRUCTION;
            AddPatch(&Patches, Command.TargetIndex, PATCH_TARGET, (ULONG)Command.Command.Target, Offset);
            Command.Command.Target = 0;
        }
        if (Command.SourceIndex != TESTGPU_NO_ALLOCATION)
        {
            if (Command.SourceIndex >= Render->AllocationListSize || Command.Command.Source > MAXULONG)
                return STATUS_ILLEGAL_INSTRUCTION;
            AddPatch(&Patches, Command.SourceIndex, PATCH_SOURCE, (ULONG)Command.Command.Source, Offset);
            Command.Command.Source = 0;
        }
        Output[Index] = Command.Command;
    }
    PrePatch(Output, Render->pPatchLocationListOut, Patches, Render->pAllocationList);
    Render->pDmaBuffer = Output + Count;
    Render->pPatchLocationListOut = Patches;
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY GpuRender(IN_CONST_HANDLE hContext, INOUT_PDXGKARG_RENDER pRender)
{
    PWDDMGPU_CONTEXT Context = (PWDDMGPU_CONTEXT)hContext;
    PTESTGPU_TRACE_RECORD Record =
        TRACE6(Render, Context->Node, pRender->CommandLength, pRender->DmaSize, pRender->AllocationListSize,
               pRender->PatchLocationListOutSize, pRender->MultipassOffset);
    NTSTATUS Status;

    _SEH2_TRY
    {
        Status = TranslateCommands(pRender);
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = _SEH2_GetExceptionCode();
    }
    _SEH2_END;
    return TraceDone(Record, Status);
}

static PWDDMGPU_ALLOCATION PresentSurface(PWDDMGPU_CONTEXT Context, PDXGKARG_PRESENT Present, ULONG Index)
{
    return Context->Virtual ? Present->pAllocationInfo[Index].hDeviceSpecificAllocation :
           Present->pAllocationList[Index].hDeviceSpecificAllocation;
}

static ULONG64 PresentAddress(PWDDMGPU_CONTEXT Context, D3DDDI_PATCHLOCATIONLIST **Patches, PDXGKARG_PRESENT Present, ULONG Index,
                              ULONG Slot, ULONG Offset, ULONG CommandOffset)
{
    if (Context->Virtual)
        return Present->pAllocationInfo[Index].AllocationVirtualAddress + Offset;
    AddPatch(Patches, Index, Slot, Offset, CommandOffset);
    return 0;
}

static VOID BuildRectangle(PWDDMGPU_CONTEXT Context, PTESTGPU_COMMAND Command, D3DDDI_PATCHLOCATIONLIST **Patches, ULONG Offset,
                           PDXGKARG_PRESENT Present, const RECT *Target)
{
    PWDDMGPU_ALLOCATION TargetSurface = PresentSurface(Context, Present, DXGK_PRESENT_DESTINATION_INDEX);
    PWDDMGPU_ALLOCATION SourceSurface;
    ULONG Pixel = BytesPerPixel((D3DDDIFORMAT)TargetSurface->Data.Format);
    LONG SourceX, SourceY;

    RtlZeroMemory(Command, sizeof(*Command));
    Command->Length = (Target->right - Target->left) * Pixel;
    Command->Rows = Target->bottom - Target->top;
    Command->TargetPitch = TargetSurface->Data.Pitch;
    Command->Target = PresentAddress(Context, Patches, Present, DXGK_PRESENT_DESTINATION_INDEX, PATCH_TARGET,
                                     Target->top * TargetSurface->Data.Pitch + Target->left * Pixel, Offset);
    if (Present->Flags.ColorFill)
    {
        Command->Operation = TESTGPU_CMD_FILL;
        Command->Value = Present->Color;
        return;
    }
    SourceSurface = PresentSurface(Context, Present, DXGK_PRESENT_SOURCE_INDEX);
    SourceX = Target->left - Present->DstRect.left + Present->SrcRect.left;
    SourceY = Target->top - Present->DstRect.top + Present->SrcRect.top;
    Command->Operation = TESTGPU_CMD_COPY;
    Command->SourcePitch = SourceSurface->Data.Pitch;
    Command->Source = PresentAddress(Context, Patches, Present, DXGK_PRESENT_SOURCE_INDEX, PATCH_SOURCE,
                                     SourceY * SourceSurface->Data.Pitch + SourceX * Pixel, Offset);
}

/* The rectangles of a turned copy are those of the desktop; the target keeps the shape of the monitor */
static VOID BuildTurnedRectangle(PWDDMGPU_CONTEXT Context, PTESTGPU_COMMAND Command, D3DDDI_PATCHLOCATIONLIST **Patches, ULONG Offset,
                                 PDXGKARG_PRESENT Present, const RECT *Target)
{
    PWDDMGPU_ALLOCATION TargetSurface = PresentSurface(Context, Present, DXGK_PRESENT_DESTINATION_INDEX);
    PWDDMGPU_ALLOCATION SourceSurface = PresentSurface(Context, Present, DXGK_PRESENT_SOURCE_INDEX);
    LONG Pitch = TargetSurface->Data.Pitch, Width = TargetSurface->Data.Width, Height = TargetSurface->Data.Height;
    LONG SourceX = Target->left - Present->DstRect.left + Present->SrcRect.left;
    LONG SourceY = Target->top - Present->DstRect.top + Present->SrcRect.top;
    LONG X = Target->left, Y = Target->top, Step = 4, Row = Pitch;
    ULONG Head;

    for (Head = 0; Head < TESTGPU_HEADS - 1 && Context->Device->Heads[Head].Rotation <= D3DKMDT_VPPR_IDENTITY; Head++);
    switch (Context->Device->Heads[Head].Rotation)
    {
        case D3DKMDT_VPPR_ROTATE90:
            X = Target->top;
            Y = Height - 1 - Target->left;
            Step = -Pitch;
            Row = 4;
            break;
        case D3DKMDT_VPPR_ROTATE180:
            X = Width - 1 - Target->left;
            Y = Height - 1 - Target->top;
            Step = -4;
            Row = -Pitch;
            break;
        case D3DKMDT_VPPR_ROTATE270:
            X = Width - 1 - Target->top;
            Y = Target->left;
            Step = Pitch;
            Row = -4;
            break;
        default:
            break;
    }
    RtlZeroMemory(Command, sizeof(*Command));
    Command->Operation = TESTGPU_CMD_TURN;
    Command->Length = (Target->right - Target->left) * 4;
    Command->Rows = Target->bottom - Target->top;
    Command->TargetPitch = Row;
    Command->TargetStep = Step;
    Command->SourcePitch = SourceSurface->Data.Pitch;
    Command->Target = PresentAddress(Context, Patches, Present, DXGK_PRESENT_DESTINATION_INDEX, PATCH_TARGET, Y * Pitch + X * 4, Offset);
    Command->Source = PresentAddress(Context, Patches, Present, DXGK_PRESENT_SOURCE_INDEX, PATCH_SOURCE,
                                     SourceY * SourceSurface->Data.Pitch + SourceX * 4, Offset);
}

static ULONG64 PackRectangle(const RECT *Rectangle)
{
    return (ULONG64)(USHORT)Rectangle->left << 48 | (ULONG64)(USHORT)Rectangle->top << 32 | (ULONG64)(USHORT)Rectangle->right << 16 |
           (USHORT)Rectangle->bottom;
}

static ULONG64 PackSize(const WDDMGPU_ALLOCATION *Surface)
{
    return (ULONG64)Surface->Data.Width << 32 | Surface->Data.Height;
}

NTSTATUS GpuBuildPresent(PWDDMGPU_CONTEXT Context, DXGKARG_PRESENT *pPresent, PTESTGPU_TRACE_RECORD Record)
{
    PTESTGPU_COMMAND Output = pPresent->pDmaBuffer;
    D3DDDI_PATCHLOCATIONLIST *Patches = pPresent->pPatchLocationListOut;
    ULONG Room = pPresent->DmaSize / (ULONG)sizeof(*Output);
    const RECT *Rectangles = pPresent->SubRectCnt ? pPresent->pDstSubRects : &pPresent->DstRect;
    ULONG Total = pPresent->SubRectCnt ? pPresent->SubRectCnt : 1;
    ULONG Index, Count = 0;

    if (!Context->Virtual)
        Room = min(Room, pPresent->PatchLocationListOutSize / 2);
    if (pPresent->Flags.Flip)
    {
        if (Output && pPresent->DmaSize >= sizeof(*Output))
        {
            RtlZeroMemory(Output, sizeof(*Output));
            pPresent->pDmaBuffer = Output + 1;
        }
        return TraceDone(Record, STATUS_SUCCESS);
    }
    if (!pPresent->Flags.Blt && !pPresent->Flags.ColorFill)
        return TraceDone(Record, STATUS_NOT_SUPPORTED);
    if (pPresent->Flags.Rotate && pPresent->MultipassOffset == 0)
        TraceDone(TRACE7(PresentRotated, PackRectangle(&pPresent->SrcRect), PackRectangle(&pPresent->DstRect), PackRectangle(&Rectangles[0]),
                         PackRectangle(&Rectangles[Total - 1]), Total, PackSize(PresentSurface(Context, pPresent, DXGK_PRESENT_SOURCE_INDEX)),
                         PackSize(PresentSurface(Context, pPresent, DXGK_PRESENT_DESTINATION_INDEX))), STATUS_SUCCESS);
    for (Index = pPresent->MultipassOffset; Index < Total && Count < Room; Index++, Count++)
    {
        if (pPresent->Flags.Rotate && pPresent->Flags.Blt)
            BuildTurnedRectangle(Context, &Output[Count], &Patches, Count * sizeof(*Output), pPresent, &Rectangles[Index]);
        else
            BuildRectangle(Context, &Output[Count], &Patches, Count * sizeof(*Output), pPresent, &Rectangles[Index]);
    }
    pPresent->MultipassOffset = Index;
    if (!Context->Virtual)
        PrePatch(Output, pPresent->pPatchLocationListOut, Patches, pPresent->pAllocationList);
    pPresent->pDmaBuffer = Output + Count;
    pPresent->pPatchLocationListOut = Patches;
    return TraceDone(Record, Index < Total ? STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER : STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuPresent(IN_CONST_HANDLE hContext, INOUT_PDXGKARG_PRESENT pPresent)
{
    PWDDMGPU_CONTEXT Context = (PWDDMGPU_CONTEXT)hContext;

    return GpuBuildPresent(Context, pPresent, TRACE7(Present, Context->Node, pPresent->Flags.Value, pPresent->FlipInterval,
                           pPresent->SubRectCnt, pPresent->DmaSize, pPresent->PatchLocationListOutSize, pPresent->MultipassOffset));
}

NTSTATUS APIENTRY GpuPatch(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_PATCH pPatch)
{
    PTESTGPU_TRACE_RECORD Record =
        TRACE7(Patch, pPatch->SubmissionFenceId, pPatch->Flags.Value, pPatch->DmaBufferSubmissionStartOffset,
               pPatch->DmaBufferSubmissionEndOffset, pPatch->PatchLocationListSubmissionStart, pPatch->PatchLocationListSubmissionLength,
               pPatch->AllocationListSize);
    ULONG Index;

    UNREFERENCED_PARAMETER(hAdapter);

    for (Index = 0; Index < pPatch->PatchLocationListSubmissionLength; Index++)
    {
        const D3DDDI_PATCHLOCATIONLIST *Patch = &pPatch->pPatchLocationList[pPatch->PatchLocationListSubmissionStart + Index];
        const DXGK_ALLOCATIONLIST *Allocation = &pPatch->pAllocationList[Patch->AllocationIndex];

        ASSERT(Patch->AllocationIndex < pPatch->AllocationListSize);
        ASSERT(Patch->PatchOffset <= pPatch->DmaBufferSize - sizeof(ULONG64));
        *(UNALIGNED ULONG64 *)((PUCHAR)pPatch->pDmaBuffer + Patch->PatchOffset) =
            SegmentAddress(Allocation->SegmentId, Allocation->PhysicalAddress.QuadPart) + Patch->AllocationOffset;
    }
    return TraceDone(Record, STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuSubmitCommand(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_SUBMITCOMMAND pSubmitCommand)
{
    PWDDMGPU_DEVICE Device = (PWDDMGPU_DEVICE)hAdapter;
    ULONG Node = pSubmitCommand->NodeOrdinal;
    ULONG Length = pSubmitCommand->DmaBufferSubmissionEndOffset - pSubmitCommand->DmaBufferSubmissionStartOffset;
    PTESTGPU_TRACE_RECORD Record = TRACE7(SubmitCommand, Node, pSubmitCommand->SubmissionFenceId, pSubmitCommand->Flags.Value, Length,
                                          pSubmitCommand->FlipInterval, pSubmitCommand->VidPnSourceId, pSubmitCommand->DmaBufferSegmentId);
    ULONG64 Address = pSubmitCommand->DmaBufferPhysicalAddress.QuadPart + pSubmitCommand->DmaBufferSubmissionStartOffset;

    ASSERT(Node < TESTGPU_ENGINES);
    ASSERT(pSubmitCommand->DmaBufferSubmissionEndOffset >= pSubmitCommand->DmaBufferSubmissionStartOffset);
    if (pSubmitCommand->DmaBufferSegmentId != 0)
        Address = SegmentAddress(pSubmitCommand->DmaBufferSegmentId, Address);
    GpuSubmit(Device, Node, Address, 0, Length, pSubmitCommand->SubmissionFenceId);
    return TraceDone(Record, STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuPreemptCommand(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_PREEMPTCOMMAND pPreemptCommand)
{
    PTESTGPU_TRACE_RECORD Record =
        TRACE3(PreemptCommand, pPreemptCommand->NodeOrdinal, pPreemptCommand->PreemptionFenceId, pPreemptCommand->Flags.Value);

    ASSERT(pPreemptCommand->NodeOrdinal < TESTGPU_ENGINES);
    GpuWrite((PWDDMGPU_DEVICE)hAdapter, TESTGPU_ENGINE(pPreemptCommand->NodeOrdinal, TESTGPU_ENGINE_PREEMPT),
             pPreemptCommand->PreemptionFenceId);
    return TraceDone(Record, STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuCancelCommand(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_CANCELCOMMAND pCancelCommand)
{
    UNREFERENCED_PARAMETER(hAdapter);
    return TraceDone(TRACE2(CancelCommand, pCancelCommand->DmaBufferSubmissionStartOffset, pCancelCommand->DmaBufferSubmissionEndOffset),
                     STATUS_SUCCESS);
}

typedef struct _PAGING_CURSOR
{
    PTESTGPU_COMMAND Command;
    ULONG Room;
} PAGING_CURSOR, *PPAGING_CURSOR;

static BOOLEAN EmitPaging(PPAGING_CURSOR Cursor, ULONG Operation, ULONG64 Target, ULONG64 Source, ULONG Length, ULONG Value)
{
    if (Cursor->Room == 0)
        return FALSE;
    RtlZeroMemory(Cursor->Command, sizeof(*Cursor->Command));
    Cursor->Command->Operation = Operation;
    Cursor->Command->Target = Target;
    Cursor->Command->Source = Source;
    Cursor->Command->Length = Length;
    Cursor->Command->Value = Value;
    Cursor->Command++;
    Cursor->Room--;
    return TRUE;
}

static ULONG64 TransferAddress(ULONG SegmentId, LARGE_INTEGER Base, PMDL Mdl, ULONG64 Offset, ULONG TransferOffset,
                               ULONG MdlOffset)
{
    if (SegmentId != 0)
        return SegmentAddress(SegmentId, Base.QuadPart + TransferOffset + Offset);
    ASSERT(MdlOffset + (Offset >> PAGE_SHIFT) < ADDRESS_AND_SIZE_TO_SPAN_PAGES(MmGetMdlVirtualAddress(Mdl), MmGetMdlByteCount(Mdl)));
    return ((ULONG64)MmGetMdlPfnArray(Mdl)[MdlOffset + (ULONG)(Offset >> PAGE_SHIFT)] << PAGE_SHIFT) + (Offset & (PAGE_SIZE - 1));
}

NTSTATUS APIENTRY GpuBuildPagingBuffer(IN_CONST_HANDLE hAdapter, IN_PDXGKARG_BUILDPAGINGBUFFER pBuildPagingBuffer)
{
    DXGK_BUILDPAGINGBUFFER_TRANSFER *Transfer = &pBuildPagingBuffer->Transfer;
    DXGK_BUILDPAGINGBUFFER_FILL *Fill = &pBuildPagingBuffer->Fill;
    PTESTGPU_TRACE_RECORD Record;
    PAGING_CURSOR Cursor;
    ULONG64 Offset;
    ULONG Index;
    NTSTATUS Status = STATUS_SUCCESS;

    UNREFERENCED_PARAMETER(hAdapter);
    PAGED_CODE();

    Cursor.Command = pBuildPagingBuffer->pDmaBuffer;
    Cursor.Room = Cursor.Command ? pBuildPagingBuffer->DmaSize / sizeof(TESTGPU_COMMAND) : 0;
    switch (pBuildPagingBuffer->Operation)
    {
        case DXGK_OPERATION_TRANSFER:
            Record = TRACE7(BuildPagingBuffer, pBuildPagingBuffer->Operation, Transfer->TransferOffset, Transfer->TransferSize,
                            Transfer->Source.SegmentId ? (ULONG64)Transfer->Source.SegmentAddress.QuadPart : 0,
                            Transfer->Destination.SegmentId ? (ULONG64)Transfer->Destination.SegmentAddress.QuadPart : 0,
                            Transfer->MdlOffset, Transfer->Flags.Value);
            for (Offset = (ULONG64)pBuildPagingBuffer->MultipassOffset << PAGE_SHIFT; Offset < Transfer->TransferSize; Offset += PAGE_SIZE)
            {
                if (!EmitPaging(&Cursor, TESTGPU_CMD_COPY | TESTGPU_CMD_PHYSICAL,
                                TransferAddress(Transfer->Destination.SegmentId, Transfer->Destination.SegmentAddress,
                                                Transfer->Destination.pMdl, Offset, Transfer->TransferOffset, Transfer->MdlOffset),
                                TransferAddress(Transfer->Source.SegmentId, Transfer->Source.SegmentAddress, Transfer->Source.pMdl,
                                                Offset, Transfer->TransferOffset, Transfer->MdlOffset),
                                (ULONG)min(PAGE_SIZE, Transfer->TransferSize - Offset), 0))
                {
                    pBuildPagingBuffer->MultipassOffset = (UINT)(Offset >> PAGE_SHIFT);
                    Status = STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
                    break;
                }
            }
            break;

        case DXGK_OPERATION_FILL:
            Record = TRACE5(BuildPagingBuffer, pBuildPagingBuffer->Operation, Fill->FillSize, Fill->FillPattern,
                            Fill->Destination.SegmentId, Fill->Destination.SegmentAddress.QuadPart);
            if (!EmitPaging(&Cursor, TESTGPU_CMD_FILL | TESTGPU_CMD_PHYSICAL, SegmentAddress(Fill->Destination.SegmentId, Fill->Destination.SegmentAddress.QuadPart), 0,
                            (ULONG)Fill->FillSize, Fill->FillPattern))
                Status = STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
            break;

        case DXGK_OPERATION_DISCARD_CONTENT:
            Record = TRACE4(BuildPagingBuffer, pBuildPagingBuffer->Operation, pBuildPagingBuffer->DiscardContent.Flags.Value,
                            pBuildPagingBuffer->DiscardContent.SegmentId, pBuildPagingBuffer->DiscardContent.SegmentAddress.QuadPart);
            break;

        case DXGK_OPERATION_VIRTUAL_TRANSFER:
            Record = TRACE7(BuildPagingBuffer, pBuildPagingBuffer->Operation, pBuildPagingBuffer->TransferVirtual.TransferSizeInBytes,
                            pBuildPagingBuffer->TransferVirtual.SourceVirtualAddress,
                            pBuildPagingBuffer->TransferVirtual.DestinationVirtualAddress,
                            pBuildPagingBuffer->TransferVirtual.TransferDirection,
                            pBuildPagingBuffer->TransferVirtual.AllocationOffsetInBytes,
                            *(const UINT *)&pBuildPagingBuffer->TransferVirtual.Flags);
            ASSERT(pBuildPagingBuffer->TransferVirtual.TransferSizeInBytes <= TESTGPU_VRAM_SIZE);
            if (!EmitPaging(&Cursor, TESTGPU_CMD_COPY, pBuildPagingBuffer->TransferVirtual.DestinationVirtualAddress,
                            pBuildPagingBuffer->TransferVirtual.SourceVirtualAddress,
                            (ULONG)pBuildPagingBuffer->TransferVirtual.TransferSizeInBytes, 0))
                Status = STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
            break;

        case DXGK_OPERATION_VIRTUAL_FILL:
            Record = TRACE5(BuildPagingBuffer, pBuildPagingBuffer->Operation, pBuildPagingBuffer->FillVirtual.FillSizeInBytes,
                            pBuildPagingBuffer->FillVirtual.FillPattern, pBuildPagingBuffer->FillVirtual.DestinationVirtualAddress,
                            pBuildPagingBuffer->FillVirtual.AllocationOffsetInBytes);
            ASSERT(pBuildPagingBuffer->FillVirtual.FillSizeInBytes <= TESTGPU_VRAM_SIZE);
            if (!EmitPaging(&Cursor, TESTGPU_CMD_FILL, pBuildPagingBuffer->FillVirtual.DestinationVirtualAddress, 0,
                            (ULONG)pBuildPagingBuffer->FillVirtual.FillSizeInBytes, pBuildPagingBuffer->FillVirtual.FillPattern))
                Status = STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
            break;

        case DXGK_OPERATION_UPDATE_PAGE_TABLE:
            Record = TRACE7(BuildPagingBuffer, pBuildPagingBuffer->Operation,
                            pBuildPagingBuffer->UpdatePageTable.PageTableLevel | pBuildPagingBuffer->UpdatePageTable.UpdateMode << 8 |
                            *(const UINT *)&pBuildPagingBuffer->UpdatePageTable.Flags << 16,
                            pBuildPagingBuffer->UpdatePageTable.StartIndex, pBuildPagingBuffer->UpdatePageTable.NumPageTableEntries,
                            pBuildPagingBuffer->UpdatePageTable.PageTableAddress.GpuVirtual,
                            pBuildPagingBuffer->UpdatePageTable.FirstPteVirtualAddress,
                            pBuildPagingBuffer->UpdatePageTable.pPageTableEntries[0].PageAddress << PAGE_SHIFT |
                            (pBuildPagingBuffer->UpdatePageTable.pPageTableEntries[0].Flags & (PAGE_SIZE - 1)));
            if (!GpuUpdatePageTable(pBuildPagingBuffer, &Cursor.Command, Cursor.Room))
                Status = STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
            break;

        case DXGK_OPERATION_COPY_PAGE_TABLE_ENTRIES:
            Record = TRACE2(BuildPagingBuffer, pBuildPagingBuffer->Operation, pBuildPagingBuffer->CopyPageTableEntries.NumRanges);
            for (Index = pBuildPagingBuffer->MultipassOffset; Index < pBuildPagingBuffer->CopyPageTableEntries.NumRanges; Index++)
            {
                const DXGK_BUILDPAGINGBUFFER_COPY_RANGE *Range = &pBuildPagingBuffer->CopyPageTableEntries.pRanges[Index];

                if (!EmitPaging(&Cursor, TESTGPU_CMD_COPY, Range->DstPageTableAddress + Range->DstStartPteIndex * sizeof(ULONG64),
                                Range->SrcPageTableAddress + Range->SrcStartPteIndex * sizeof(ULONG64),
                                Range->NumPageTableEntries * sizeof(ULONG64), 0))
                {
                    pBuildPagingBuffer->MultipassOffset = Index;
                    Status = STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
                    break;
                }
            }
            break;

        case DXGK_OPERATION_FLUSH_TLB:
            Record = TRACE6(BuildPagingBuffer, pBuildPagingBuffer->Operation, pBuildPagingBuffer->FlushTlb.RootPageTableAddress.SegmentId,
                            pBuildPagingBuffer->FlushTlb.RootPageTableAddress.SegmentOffset, pBuildPagingBuffer->FlushTlb.hProcess,
                            pBuildPagingBuffer->FlushTlb.StartVirtualAddress, pBuildPagingBuffer->FlushTlb.EndVirtualAddress);
            if (!EmitPaging(&Cursor, TESTGPU_CMD_FLUSH, 0,
                            GpuPhysicalAddress(pBuildPagingBuffer->FlushTlb.RootPageTableAddress.SegmentId,
                                               pBuildPagingBuffer->FlushTlb.RootPageTableAddress.SegmentOffset) | TESTGPU_ROOT_ENABLE, 0, 0))
                Status = STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
            break;

        case DXGK_OPERATION_NOTIFY_RESIDENCY:
            Record = TRACE4(BuildPagingBuffer, pBuildPagingBuffer->Operation, pBuildPagingBuffer->NotifyResidency.Resident,
                            pBuildPagingBuffer->NotifyResidency.PhysicalAddress.SegmentId,
                            pBuildPagingBuffer->NotifyResidency.PhysicalAddress.SegmentOffset);
            break;

        case DXGK_OPERATION_MAP_APERTURE_SEGMENT2:
            Record = TRACE7(BuildPagingBuffer, pBuildPagingBuffer->Operation, pBuildPagingBuffer->MapApertureSegment2.SegmentId,
                            pBuildPagingBuffer->MapApertureSegment2.OffsetInPages, pBuildPagingBuffer->MapApertureSegment2.NumberOfPages,
                            pBuildPagingBuffer->MapApertureSegment2.Adl.Flags.Value,
                            pBuildPagingBuffer->MapApertureSegment2.Adl.Flags.Contiguous ? pBuildPagingBuffer->MapApertureSegment2.Adl.BasePageNumber :
                            pBuildPagingBuffer->MapApertureSegment2.Adl.Pages[pBuildPagingBuffer->MapApertureSegment2.AdlOffset],
                            pBuildPagingBuffer->MapApertureSegment2.AdlOffset);
            for (Index = 0; Index < pBuildPagingBuffer->MapApertureSegment2.NumberOfPages; Index++)
            {
                const DXGK_ADL *Adl = &pBuildPagingBuffer->MapApertureSegment2.Adl;
                ULONG Page = pBuildPagingBuffer->MapApertureSegment2.AdlOffset + Index;

                ASSERT(Page < Adl->PageCount);
                GpuSetAperture((PWDDMGPU_DEVICE)hAdapter, pBuildPagingBuffer->MapApertureSegment2.OffsetInPages + Index,
                               (ULONG64)(Adl->Flags.Contiguous ? Adl->BasePageNumber + Page : Adl->Pages[Page]) << PAGE_SHIFT);
            }
            break;

        case DXGK_OPERATION_MAP_APERTURE_SEGMENT:
            Record = TRACE4(BuildPagingBuffer, pBuildPagingBuffer->Operation, pBuildPagingBuffer->MapApertureSegment.SegmentId,
                            pBuildPagingBuffer->MapApertureSegment.OffsetInPages, pBuildPagingBuffer->MapApertureSegment.NumberOfPages);
            for (Index = 0; Index < pBuildPagingBuffer->MapApertureSegment.NumberOfPages; Index++)
            {
                GpuSetAperture((PWDDMGPU_DEVICE)hAdapter, pBuildPagingBuffer->MapApertureSegment.OffsetInPages + Index,
                               (ULONG64)MmGetMdlPfnArray(pBuildPagingBuffer->MapApertureSegment.pMdl)
                                   [pBuildPagingBuffer->MapApertureSegment.MdlOffset + Index] << PAGE_SHIFT);
            }
            break;

        case DXGK_OPERATION_UNMAP_APERTURE_SEGMENT:
            Record = TRACE4(BuildPagingBuffer, pBuildPagingBuffer->Operation, pBuildPagingBuffer->UnmapApertureSegment.SegmentId,
                            pBuildPagingBuffer->UnmapApertureSegment.OffsetInPages, pBuildPagingBuffer->UnmapApertureSegment.NumberOfPages);
            for (Index = 0; Index < pBuildPagingBuffer->UnmapApertureSegment.NumberOfPages; Index++)
                GpuSetAperture((PWDDMGPU_DEVICE)hAdapter, pBuildPagingBuffer->UnmapApertureSegment.OffsetInPages + Index, 0);
            break;

        default:
            Record = TRACE1(BuildPagingBuffer, pBuildPagingBuffer->Operation);
            Status = STATUS_NOT_SUPPORTED;
            break;
    }
    if (Status != STATUS_NOT_SUPPORTED)
        pBuildPagingBuffer->pDmaBuffer = Cursor.Command;
    return TraceDone(Record, Status);
}

NTSTATUS APIENTRY GpuQueryCurrentFence(IN_CONST_HANDLE hAdapter, INOUT_PDXGKARG_QUERYCURRENTFENCE pCurrentFence)
{
    PTESTGPU_TRACE_RECORD Record = TRACE2(QueryCurrentFence, pCurrentFence->NodeOrdinal, pCurrentFence->EngineOrdinal);

    if (pCurrentFence->NodeOrdinal >= TESTGPU_ENGINES)
        return TraceDone(Record, STATUS_INVALID_PARAMETER);
    pCurrentFence->CurrentFence =
        GpuRead((PWDDMGPU_DEVICE)hAdapter, TESTGPU_ENGINE(pCurrentFence->NodeOrdinal, TESTGPU_ENGINE_COMPLETED));
    return TraceDone(Record, STATUS_SUCCESS);
}

static VOID RecoverEngine(PWDDMGPU_DEVICE Device, ULONG Node)
{
    GpuWrite(Device, TESTGPU_ENGINE(Node, TESTGPU_ENGINE_RESET), 1);
    GpuWrite(Device, TESTGPU_REG_IRQ_STATUS, TESTGPU_IRQ_ENGINE(Node) | TESTGPU_IRQ_FAULT(Node));
    Device->Engines[Node].Completed = GpuRead(Device, TESTGPU_ENGINE(Node, TESTGPU_ENGINE_COMPLETED));
    Device->Engines[Node].Preempted = GpuRead(Device, TESTGPU_ENGINE(Node, TESTGPU_ENGINE_PREEMPTED));
}

NTSTATUS APIENTRY GpuResetFromTimeout(IN_CONST_HANDLE hAdapter)
{
    PTESTGPU_TRACE_RECORD Record = TRACE0(ResetFromTimeout);
    ULONG Node;

    for (Node = 0; Node < TESTGPU_ENGINES; Node++)
        RecoverEngine((PWDDMGPU_DEVICE)hAdapter, Node);
    return TraceDone(Record, STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuRestartFromTimeout(IN_CONST_HANDLE hAdapter)
{
    UNREFERENCED_PARAMETER(hAdapter);
    return TraceDone(TRACE0(RestartFromTimeout), STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuQueryEngineStatus(IN_CONST_HANDLE hAdapter, INOUT_PDXGKARG_QUERYENGINESTATUS pQueryEngineStatus)
{
    PTESTGPU_TRACE_RECORD Record = TRACE2(QueryEngineStatus, pQueryEngineStatus->NodeOrdinal, pQueryEngineStatus->EngineOrdinal);

    if (pQueryEngineStatus->NodeOrdinal >= TESTGPU_ENGINES)
        return TraceDone(Record, STATUS_INVALID_PARAMETER);
    pQueryEngineStatus->EngineStatus.Value = 0;
    pQueryEngineStatus->EngineStatus.Responsive =
        GpuRead((PWDDMGPU_DEVICE)hAdapter, TESTGPU_ENGINE(pQueryEngineStatus->NodeOrdinal, TESTGPU_ENGINE_STATE)) < TESTGPU_STATE_HUNG;
    return TraceDone(Record, STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuResetEngine(IN_CONST_HANDLE hAdapter, INOUT_PDXGKARG_RESETENGINE pResetEngine)
{
    PWDDMGPU_DEVICE Device = (PWDDMGPU_DEVICE)hAdapter;
    PTESTGPU_TRACE_RECORD Record = TRACE2(ResetEngine, pResetEngine->NodeOrdinal, pResetEngine->EngineOrdinal);

    if (pResetEngine->NodeOrdinal >= TESTGPU_ENGINES)
        return TraceDone(Record, STATUS_INVALID_PARAMETER);
    RecoverEngine(Device, pResetEngine->NodeOrdinal);
    pResetEngine->LastAbortedFenceId = Device->Engines[pResetEngine->NodeOrdinal].Submitted;
    return TraceDone(Record, STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuQueryDependentEngineGroup(IN_CONST_HANDLE hAdapter,
                                               INOUT_DXGKARG_QUERYDEPENDENTENGINEGROUP pQueryDependentEngineGroup)
{
    PTESTGPU_TRACE_RECORD Record =
        TRACE2(QueryDependentEngineGroup, pQueryDependentEngineGroup->NodeOrdinal, pQueryDependentEngineGroup->EngineOrdinal);

    UNREFERENCED_PARAMETER(hAdapter);

    if (pQueryDependentEngineGroup->NodeOrdinal >= TESTGPU_ENGINES)
        return TraceDone(Record, STATUS_INVALID_PARAMETER);
    pQueryDependentEngineGroup->DependentNodeOrdinalMask = 1ull << pQueryDependentEngineGroup->NodeOrdinal;
    return TraceDone(Record, STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuCollectDbgInfo(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_COLLECTDBGINFO pCollectDbgInfo)
{
    UNREFERENCED_PARAMETER(hAdapter);
    return TraceDone(TRACE1(CollectDbgInfo, pCollectDbgInfo->Reason), STATUS_SUCCESS);
}
