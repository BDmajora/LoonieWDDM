/*
 * PROJECT:     LiberNT WDDM tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Records every call into the test GPU's miniport, at any IRQL and without a lock
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "wddmgpu.h"

static PTESTGPU_TRACE TraceMemory;
static PUCHAR volatile TraceRegisters;
static BOOLEAN TraceToHost;

NTSTATUS TraceCreate(VOID)
{
    PHYSICAL_ADDRESS Highest;

    ASSERT(TraceMemory == NULL);
    Highest.QuadPart = MAXLONGLONG;
    TraceMemory = MmAllocateContiguousMemory(sizeof(*TraceMemory), Highest);
    if (!TraceMemory)
        return STATUS_INSUFFICIENT_RESOURCES;
    ASSERT(BYTE_OFFSET(TraceMemory) == 0);
    RtlZeroMemory(TraceMemory, sizeof(*TraceMemory));
    return STATUS_SUCCESS;
}

VOID TraceDelete(VOID)
{
    MmFreeContiguousMemory(TraceMemory);
    TraceMemory = NULL;
}

PMDL TraceDescribe(VOID)
{
    PMDL Mdl = IoAllocateMdl(TraceMemory, sizeof(*TraceMemory), FALSE, FALSE, NULL);

    if (Mdl)
        MmBuildMdlForNonPagedPool(Mdl);
    return Mdl;
}

VOID TraceAttach(PUCHAR Registers)
{
    TraceToHost = Registers && READ_REGISTER_ULONG((PULONG)(Registers + TESTGPU_REG_LOG)) != 0;
    InterlockedExchangePointer((PVOID volatile *)&TraceRegisters, Registers);
}

PTESTGPU_TRACE_RECORD TraceCall(TESTGPU_DDI Ddi, ULONG64 A0, ULONG64 A1, ULONG64 A2, ULONG64 A3, ULONG64 A4, ULONG64 A5,
                                ULONG64 A6)
{
    PUCHAR Registers = ReadPointerAcquire((PVOID volatile *)&TraceRegisters);
    LONG64 Number = InterlockedIncrement64(&TraceMemory->Count);
    PTESTGPU_TRACE_RECORD Record = &TraceMemory->Ring[(Number - 1) & (WDDMGPU_TRACE_SIZE - 1)];

    ASSERT(Ddi > TestGpuNone);
    ASSERT(Ddi < TestGpuDdiCount);
    ASSERT(Number > 0);
    InterlockedExchange64(&Record->Number, 0);
    Record->Thread = A(PsGetCurrentThreadId());
    Record->Ddi = Ddi;
    Record->Status = TESTGPU_TRACE_PENDING;
    Record->Irql = KeGetCurrentIrql();
    Record->DeviceSequence = Registers ? READ_REGISTER_ULONG((PULONG)(Registers + TESTGPU_REG_SEQUENCE)) : 0;
    Record->Arguments[0] = A0;
    Record->Arguments[1] = A1;
    Record->Arguments[2] = A2;
    Record->Arguments[3] = A3;
    Record->Arguments[4] = A4;
    Record->Arguments[5] = A5;
    Record->Arguments[6] = A6;
    InterlockedExchange64(&Record->Number, Number);
    if (Registers && TraceToHost)
    {
        ULONG Count = 1, Index;

        if (DriverOptions & TESTGPU_OPTION_GPU_MMU)
        {
            for (Count = RTL_NUMBER_OF(Record->Arguments); Count > 1 && Record->Arguments[Count - 1] == 0; Count--)
                ;
        }
        for (Index = 0; Index < Count; Index++)
        {
            WRITE_REGISTER_ULONG((PULONG)(Registers + TESTGPU_REG_LOG_ARGUMENT), (ULONG)Record->Arguments[Index]);
            if (Count > 1)
                WRITE_REGISTER_ULONG((PULONG)(Registers + TESTGPU_REG_LOG_ARGUMENT), (ULONG)(Record->Arguments[Index] >> 32));
        }
        WRITE_REGISTER_ULONG((PULONG)(Registers + TESTGPU_REG_LOG), TESTGPU_LOG(Ddi, Record->Irql));
    }
    return Record;
}

NTSTATUS TraceDone(PTESTGPU_TRACE_RECORD Record, NTSTATUS Status)
{
    PUCHAR Registers = ReadPointerAcquire((PVOID volatile *)&TraceRegisters);

    if (Registers && TraceToHost && !NT_SUCCESS(Status))
        WRITE_REGISTER_ULONG((PULONG)(Registers + TESTGPU_REG_LOG_STATUS), Status);
    InterlockedExchange((volatile LONG *)&Record->Status, Status);
    return Status;
}

VOID TraceRead(PTESTGPU_ESCAPE Escape, ULONG Capacity)
{
    LONG64 Last = InterlockedCompareExchange64(&TraceMemory->Count, 0, 0);
    LONG64 Number = max(Escape->First, 1);
    ULONG Count = 0;

    if (Last > WDDMGPU_TRACE_SIZE)
        Number = max(Number, Last - WDDMGPU_TRACE_SIZE + 1);
    Escape->First = Number;
    for (; Number <= Last && Count < Capacity; Number++)
    {
        PTESTGPU_TRACE_RECORD Record = &TraceMemory->Ring[(Number - 1) & (WDDMGPU_TRACE_SIZE - 1)];

        if (ReadAcquire64(&Record->Number) != Number)
            break;
        Escape->Records[Count] = *Record;
        KeMemoryBarrier();
        if (ReadAcquire64(&Record->Number) != Number)
            break;
        Count++;
    }
    Escape->Last = Last;
    Escape->Count = Count;
}
