/*
 * PROJECT:     LiberNT WDDM tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tests what the test GPU finds in its memory segment: placement, contents, paging and eviction
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "gpu.h"

#define SIZE    0x10000
#define LARGE   0x3000000

static ULONG Wrong(const ULONG *Data, ULONG Size, ULONG Value)
{
    ULONG Index, Count = 0;

    for (Index = 0; Index < Size / sizeof(ULONG); Index++)
        Count += Data[Index] != Value;
    return Count;
}

static void PrintWrong(const ULONG *Data, ULONG Size, ULONG Value)
{
    ULONG Index, Printed = 0;

    for (Index = 0; Index < Size / sizeof(ULONG) && Printed < 64; Index++)
    {
        if (Data[Index] == Value)
            continue;
        trace("offset %#lx: %08lx\n", Index * (ULONG)sizeof(ULONG), Data[Index]);
        Printed++;
    }
}

static void CheckMemory(CLIENT *Client, D3DKMT_HANDLE Allocation, ULONG Size, ULONG Value, const char *What)
{
    const ULONG *Data = LockMemory(Client, Allocation);
    ULONG Count;

    if (!Data)
        return;
    Count = Wrong(Data, Size, Value);
    ok(Count == 0, "%s: %lu of %lu values are not %08lx\n", What, Count, Size / 4, Value);
    if (Count)
        PrintWrong(Data, Size, Value);
    UnlockMemory(Client, Allocation);
}

static void CheckEngine(const GPU *Gpu, ULONG Node)
{
    ULONG State = GpuRead(Gpu, TESTGPU_ENGINE(Node, TESTGPU_ENGINE_STATE));

    ok(State == TESTGPU_STATE_IDLE, "Engine %lu is in state %lu, fault address %08lx:%08lx\n", Node, State,
       GpuRead(Gpu, TESTGPU_ENGINE(Node, TESTGPU_ENGINE_FAULT_HIGH)), GpuRead(Gpu, TESTGPU_ENGINE(Node, TESTGPU_ENGINE_FAULT_LOW)));
}

static void CheckAddress(ULONG64 Address, ULONG64 Size, const TESTGPU_TRACE_RECORD *Record, const char *What)
{
    ok(Address >= TESTGPU_SEGMENT_BASE && Address + Size <= TESTGPU_SEGMENT_BASE + (ULONG64)TESTGPU_VRAM_SIZE,
       "Call %I64d: the %s address %I64x is outside the segment at %I64x\n", Record->Number, What, Address,
       (ULONG64)TESTGPU_SEGMENT_BASE);
}

static void CheckPaging(const GPU *Gpu, LONG64 First)
{
    CALLS Calls = GpuCalls(Gpu, First);
    ULONG Index;

    for (Index = 0; Index < Calls.Count; Index++)
    {
        const TESTGPU_TRACE_RECORD *Record = &Calls.Records[Index];

        if (Record->Ddi != TestGpuBuildPagingBuffer)
            continue;
        if (Record->Arguments[0] == 0 && Record->Arguments[3])
            CheckAddress(Record->Arguments[3], Record->Arguments[2], Record, "transfer source");
        if (Record->Arguments[0] == 0 && Record->Arguments[4])
            CheckAddress(Record->Arguments[4], Record->Arguments[2], Record, "transfer destination");
        if (Record->Arguments[0] == 1)
            CheckAddress(Record->Arguments[4], Record->Arguments[1], Record, "fill");
    }
    CheckCalls(&Calls);
    FreeCalls(&Calls);
}

static void test_contents(const GPU *Gpu)
{
    D3DKMT_HANDLE Source, Target;
    LONG64 First = GpuMark(Gpu);
    CLIENT Client;
    NTSTATUS Status;
    ULONG *Data, Index;

    if (!CreateClient(&Client, Gpu, 0))
        return;
    Source = CreateMemory(&Client, SIZE);
    Target = CreateMemory(&Client, SIZE);
    Status = MakeResident(&Client, Source);
    ok(Status == STATUS_SUCCESS, "D3DKMTMakeResident failed: %08lx\n", Status);
    Status = MakeResident(&Client, Target);
    ok(Status == STATUS_SUCCESS, "D3DKMTMakeResident failed: %08lx\n", Status);
    CheckMemory(&Client, Source, SIZE, 0, "new allocation");

    Data = LockMemory(&Client, Source);
    if (Data)
    {
        for (Index = 0; Index < SIZE / 4; Index++)
            Data[Index] = 0xC0DE0001;
        UnlockMemory(&Client, Source);
    }
    QueueCopy(&Client, Target, 0, Source, 0, SIZE);
    Status = Submit(&Client);
    ok(Status == STATUS_SUCCESS, "D3DKMTRender failed: %08lx\n", Status);
    Status = WaitForIdle(&Client);
    ok(Status == STATUS_SUCCESS, "D3DKMTWaitForIdle failed: %08lx\n", Status);
    CheckEngine(Gpu, 0);
    CheckEngine(Gpu, 1);
    CheckMemory(&Client, Target, SIZE, 0xC0DE0001, "copy of what the CPU wrote");

    QueueFill(&Client, Target, 0, SIZE, 0xC0DE0002);
    QueueCopy(&Client, Source, 0, Target, 0, SIZE);
    Status = Submit(&Client);
    ok(Status == STATUS_SUCCESS, "D3DKMTRender failed: %08lx\n", Status);
    CheckMemory(&Client, Source, SIZE, 0xC0DE0002, "lock right after the submission");

    Status = DestroyMemory(&Client, Source);
    ok(Status == STATUS_SUCCESS, "D3DKMTDestroyAllocation failed: %08lx\n", Status);
    Status = DestroyMemory(&Client, Target);
    ok(Status == STATUS_SUCCESS, "D3DKMTDestroyAllocation failed: %08lx\n", Status);
    Source = CreateMemory(&Client, 2 * SIZE);
    CheckMemory(&Client, Source, 2 * SIZE, 0, "allocation in reused memory");
    DestroyMemory(&Client, Source);
    CheckPaging(Gpu, First);
    DestroyClient(&Client);
}

static void Fill(CLIENT *Client, D3DKMT_HANDLE Memory, ULONG Size, ULONG Value)
{
    NTSTATUS Status;

    QueueFill(Client, Memory, 0, Size, Value);
    Status = Submit(Client);
    ok(Status == STATUS_SUCCESS, "Filling with %08lx failed: %08lx\n", Value, Status);
}

static void test_eviction(const GPU *Gpu)
{
    D3DKMT_HANDLE Memory[4], Sample;
    LONG64 First = GpuMark(Gpu);
    CLIENT Client;
    NTSTATUS Status;
    ULONG Index, *Data;

    if (!CreateClient(&Client, Gpu, 0))
        return;
    Sample = CreateMemory(&Client, SIZE);
    Status = MakeResident(&Client, Sample);
    ok(Status == STATUS_SUCCESS, "D3DKMTMakeResident failed: %08lx\n", Status);
    for (Index = 0; Index < ARRAYSIZE(Memory); Index++)
    {
        Memory[Index] = CreateMemory(&Client, LARGE);
        Status = MakeResident(&Client, Memory[Index]);
        ok(Status == STATUS_SUCCESS, "Making allocation %lu resident failed: %08lx\n", Index, Status);
        Fill(&Client, Memory[Index], LARGE, 0xE0000000 + Index);
        Status = WaitForIdle(&Client);
        ok(Status == STATUS_SUCCESS, "D3DKMTWaitForIdle failed: %08lx\n", Status);
        Status = Evict(&Client, Memory[Index]);
        ok(Status == STATUS_SUCCESS, "D3DKMTEvict failed: %08lx\n", Status);
    }
    for (Index = 0; Index < ARRAYSIZE(Memory); Index++)
    {
        Status = MakeResident(&Client, Memory[Index]);
        ok(Status == STATUS_SUCCESS, "Making allocation %lu resident again failed: %08lx\n", Index, Status);
        QueueCopy(&Client, Sample, 0, Memory[Index], 0, SIZE / 2);
        QueueCopy(&Client, Sample, SIZE / 2, Memory[Index], LARGE - SIZE / 2, SIZE / 2);
        Status = Submit(&Client);
        ok(Status == STATUS_SUCCESS, "Copying from allocation %lu failed: %08lx\n", Index, Status);
        Data = LockMemory(&Client, Sample);
        if (Data)
        {
            ok(Wrong(Data, SIZE, 0xE0000000 + Index) == 0, "Allocation %lu came back with %08lx and %08lx\n", Index, Data[0], Data[SIZE / 4 - 1]);
            UnlockMemory(&Client, Sample);
        }
        Status = Evict(&Client, Memory[Index]);
        ok(Status == STATUS_SUCCESS, "D3DKMTEvict failed: %08lx\n", Status);
    }
    for (Index = 0; Index < ARRAYSIZE(Memory); Index++)
        CheckMemory(&Client, Memory[Index], LARGE, 0xE0000000 + Index, "evicted allocation");
    CheckEngine(Gpu, 0);
    CheckEngine(Gpu, 1);
    CheckPaging(Gpu, First);
    for (Index = 0; Index < ARRAYSIZE(Memory); Index++)
        DestroyMemory(&Client, Memory[Index]);
    DestroyMemory(&Client, Sample);
    DestroyClient(&Client);
}

/* Each device alone fits into the segment, both together do not: the kernel has to swap them */
static void test_two_devices(const GPU *Gpu)
{
    D3DKMT_HANDLE Memory[2][2];
    LONG64 First = GpuMark(Gpu);
    CLIENT Clients[2];
    ULONG Client, Index, Round;
    NTSTATUS Status;

    if (!CreateClient(&Clients[0], Gpu, 0))
        return;
    if (!CreateClient(&Clients[1], Gpu, 0))
    {
        DestroyClient(&Clients[0]);
        return;
    }
    for (Client = 0; Client < 2; Client++)
    {
        for (Index = 0; Index < 2; Index++)
        {
            Memory[Client][Index] = CreateMemory(&Clients[Client], LARGE);
            Status = MakeResident(&Clients[Client], Memory[Client][Index]);
            ok(Status == STATUS_SUCCESS, "Device %lu: making allocation %lu resident failed: %08lx\n", Client, Index, Status);
        }
    }
    for (Round = 0; Round < 3; Round++)
    {
        for (Client = 0; Client < 2; Client++)
        {
            if (Round == 0)
                Fill(&Clients[Client], Memory[Client][0], LARGE, 0xD0000000 + Client);
            else
            {
                QueueCopy(&Clients[Client], Memory[Client][Round & 1], 0, Memory[Client][!(Round & 1)], 0, LARGE);
                Status = Submit(&Clients[Client]);
                ok(Status == STATUS_SUCCESS, "Device %lu, round %lu: copying failed: %08lx\n", Client, Round, Status);
            }
            Status = WaitForIdle(&Clients[Client]);
            ok(Status == STATUS_SUCCESS, "D3DKMTWaitForIdle failed: %08lx\n", Status);
        }
    }
    for (Client = 0; Client < 2; Client++)
    {
        ok(DeviceState(&Clients[Client]) == D3DKMT_DEVICEEXECUTION_ACTIVE, "Device %lu is in state %d\n", Client, DeviceState(&Clients[Client]));
        for (Index = 0; Index < 2; Index++)
            CheckMemory(&Clients[Client], Memory[Client][Index], LARGE, 0xD0000000 + Client, Client ? "second device" : "first device");
    }
    CheckEngine(Gpu, 0);
    CheckEngine(Gpu, 1);
    CheckPaging(Gpu, First);
    for (Client = 0; Client < 2; Client++)
    {
        for (Index = 0; Index < 2; Index++)
            DestroyMemory(&Clients[Client], Memory[Client][Index]);
        DestroyClient(&Clients[Client]);
    }
}

/* The kernel sees no allocation list of work that names virtual addresses, so what a lock waits for has to be asked */
static void test_locks_of_queued_work(const GPU *Gpu)
{
    D3DKMT_HANDLE Used, Idle;
    D3DKMT_LOCK Args = {0};
    CLIENT Client;
    LONG64 First;
    NTSTATUS Status;
    CALLS Calls;

    if (!CreateClient(&Client, Gpu, 0))
        return;
    Used = CreateMemory(&Client, SIZE);
    MakeResident(&Client, Used);
    Idle = CreateMemory(&Client, SIZE);
    MakeResident(&Client, Idle);
    CheckMemory(&Client, Used, SIZE, 0, "new allocation");
    First = GpuMark(Gpu);
    QueueGate(&Client);
    QueueFill(&Client, Used, 0, SIZE, 0xC0DE0003);
    Status = Submit(&Client);
    ok(Status == STATUS_SUCCESS, "Submitting the gate failed: %08lx\n", Status);
    WaitForCall(Gpu, &Calls, First, TestGpuSubmitCommandToHwQueue, 0);
    FreeCalls(&Calls);
    Args.hDevice = Client.Device;
    Args.Flags.LockEntire = 1;
    Args.Flags.DonotWait = 1;
    Args.hAllocation = Used;
    Status = D3DKMTLock(&Args);
    ok(Status == STATUS_GRAPHICS_ALLOCATION_BUSY, "Locking what the held work uses: %08lx\n", Status);
    if (Status == STATUS_SUCCESS)
        UnlockMemory(&Client, Used);
    Args.hAllocation = Idle;
    Status = D3DKMTLock(&Args);
    ok(Status == STATUS_GRAPHICS_ALLOCATION_BUSY, "Locking what the held work does not use: %08lx\n", Status);
    if (Status == STATUS_SUCCESS)
        UnlockMemory(&Client, Idle);
    GpuWrite(Gpu, TESTGPU_ENGINE(0, TESTGPU_ENGINE_OPEN_GATE), 1);
    Status = WaitForIdle(&Client);
    ok(Status == STATUS_SUCCESS, "D3DKMTWaitForIdle failed: %08lx\n", Status);
    CheckMemory(&Client, Used, SIZE, 0xC0DE0003, "after the held work");
    DestroyMemory(&Client, Used);
    DestroyMemory(&Client, Idle);
    DestroyClient(&Client);
}

START_TEST(memory)
{
    GPU Gpu;

    if (!GpuOpen(&Gpu))
    {
        skip("The test GPU has no adapter\n");
        return;
    }
    test_contents(&Gpu);
    test_eviction(&Gpu);
    test_two_devices(&Gpu);
    if (SchedulesInHardware(&Gpu))
        test_locks_of_queued_work(&Gpu);
    GpuClose(&Gpu);
}
