/*
 * PROJECT:     LiberNT WDDM tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tests how command buffers reach the test GPU's engines and what happens when an engine is held, faults or hangs
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "gpu.h"

#define SIZE    0x1000
#define ROUNDS  40
#define QUEUED  6
#define SUBMIT_PAGING   0x00000001

static D3DKMT_HANDLE ResidentMemory(CLIENT *Client)
{
    D3DKMT_HANDLE Memory = CreateMemory(Client, SIZE);
    NTSTATUS Status = MakeResident(Client, Memory);

    ok(Status == STATUS_SUCCESS, "D3DKMTMakeResident failed: %08lx\n", Status);
    return Memory;
}

static void SubmitFill(CLIENT *Client, D3DKMT_HANDLE Memory, ULONG Value)
{
    NTSTATUS Status;

    QueueFill(Client, Memory, 0, SIZE, Value);
    Status = Submit(Client);
    ok(Status == STATUS_SUCCESS, "D3DKMTRender failed: %08lx\n", Status);
}

static void Idle(CLIENT *Client)
{
    NTSTATUS Status = WaitForIdle(Client);

    ok(Status == STATUS_SUCCESS, "D3DKMTWaitForIdle failed: %08lx\n", Status);
}

static void CheckValue(CLIENT *Client, D3DKMT_HANDLE Memory, ULONG Value)
{
    const ULONG *Data = LockMemory(Client, Memory);

    if (!Data)
        return;
    ok(Data[0] == Value && Data[SIZE / 4 - 1] == Value, "The memory holds %08lx and %08lx, not %08lx\n", Data[0], Data[SIZE / 4 - 1], Value);
    UnlockMemory(Client, Memory);
}

/* A buffer gets its addresses and its fence right before the GPU gets the buffer, however long it was queued */
static void CheckPatches(const CALLS *Calls)
{
    ULONG Index, Next;

    for (Index = 0; Index < Calls->Count; Index++)
    {
        const TESTGPU_TRACE_RECORD *Patch = &Calls->Records[Index];
        const TESTGPU_TRACE_RECORD *Submission = NULL;

        if (Patch->Ddi != TestGpuPatch || (Patch->Arguments[1] & SUBMIT_PAGING))
            continue;
        for (Next = Index + 1; Next < Calls->Count && !Submission; Next++)
        {
            if (Calls->Records[Next].Thread == Patch->Thread &&
                (Calls->Records[Next].Ddi == TestGpuPatch || Calls->Records[Next].Ddi == TestGpuSubmitCommand))
                Submission = &Calls->Records[Next];
        }
        ok(Submission && Submission->Ddi == TestGpuSubmitCommand && Submission->Arguments[1] == Patch->Arguments[0],
           "Call %I64d patched fence %I64u, then the thread called %s with fence %I64u\n", Patch->Number, Patch->Arguments[0],
           Submission ? DdiName(Submission->Ddi) : "nothing",
           Submission ? Submission->Arguments[Submission->Ddi == TestGpuPatch ? 0 : 1] : 0);
    }
}

/* The fences of a node only grow, and every submission completes */
static void test_order(const GPU *Gpu, ULONG Node)
{
    ULONG Index, Fence = 0, Submitted = 0, Completed = 0;
    LONG64 First = GpuMark(Gpu);
    D3DKMT_HANDLE Memory;
    CLIENT Client;
    CALLS Calls;

    if (!CreateClient(&Client, Gpu, Node))
        return;
    Memory = ResidentMemory(&Client);
    Idle(&Client);
    First = GpuMark(Gpu);
    for (Index = 0; Index < ROUNDS; Index++)
        SubmitFill(&Client, Memory, 0x0D000000 + Index);
    Idle(&Client);
    Calls = GpuCalls(Gpu, First);
    ok(CountCalls(&Calls, TestGpuRender) == ROUNDS, "%lu renders\n", CountCalls(&Calls, TestGpuRender));
    for (Index = 0; Index < Calls.Count; Index++)
    {
        const TESTGPU_TRACE_RECORD *Record = &Calls.Records[Index];

        if (Record->Ddi == TestGpuSubmitCommand && Record->Arguments[0] == Node && !(Record->Arguments[2] & SUBMIT_PAGING))
        {
            ok((LONG)((ULONG)Record->Arguments[1] - Fence) > 0, "Fence %I64u was submitted after %lu\n", Record->Arguments[1], Fence);
            Fence = (ULONG)Record->Arguments[1];
            Submitted++;
        }
        if (Record->Ddi == TestGpuNotifyCompleted && Record->Arguments[0] == Node)
            Completed = (ULONG)Record->Arguments[1];
    }
    ok(Submitted == ROUNDS, "%lu submissions reached the engine\n", Submitted);
    if (Submitted != ROUNDS)
        PrintCalls(&Calls);
    ok(Completed == Fence, "The device was idle at fence %lu of %lu\n", Completed, Fence);
    CheckCalls(&Calls);
    FreeCalls(&Calls);
    CheckValue(&Client, Memory, 0x0D000000 + ROUNDS - 1);
    DestroyMemory(&Client, Memory);
    DestroyClient(&Client);
}

static void test_held_engine(const GPU *Gpu)
{
    D3DKMT_HANDLE HeldMemory, FreeMemory;
    CLIENT Held, Free;
    D3DKMT_LOCK Lock = {0};
    LONG64 First;
    NTSTATUS Status;
    ULONG Index;
    CALLS Calls;

    if (!CreateClient(&Held, Gpu, 0))
        return;
    if (!CreateClient(&Free, Gpu, 2))
    {
        DestroyClient(&Held);
        return;
    }
    HeldMemory = ResidentMemory(&Held);
    FreeMemory = ResidentMemory(&Free);
    First = GpuMark(Gpu);
    QueueGate(&Held);
    for (Index = 0; Index < QUEUED; Index++)
        SubmitFill(&Held, HeldMemory, 0x4E1D0001 + Index);
    WaitForCall(Gpu, &Calls, First, TestGpuSubmitCommand, 0);
    FreeCalls(&Calls);

    SubmitFill(&Free, FreeMemory, 0xF4EE0001);
    Idle(&Free);
    CheckValue(&Free, FreeMemory, 0xF4EE0001);
    ok(GpuRead(Gpu, TESTGPU_ENGINE(0, TESTGPU_ENGINE_STATE)) == TESTGPU_STATE_GATED, "Engine 0 is in state %lu\n",
       GpuRead(Gpu, TESTGPU_ENGINE(0, TESTGPU_ENGINE_STATE)));

    Lock.hDevice = Held.Device;
    Lock.hAllocation = HeldMemory;
    Lock.Flags.LockEntire = 1;
    Lock.Flags.DonotWait = 1;
    Status = D3DKMTLock(&Lock);
    ok(Status == STATUS_GRAPHICS_ALLOCATION_BUSY, "Locking memory the GPU is about to write returned %08lx\n", Status);
    if (Status == STATUS_SUCCESS)
        UnlockMemory(&Held, HeldMemory);

    GpuWrite(Gpu, TESTGPU_ENGINE(0, TESTGPU_ENGINE_OPEN_GATE), 1);
    CheckValue(&Held, HeldMemory, 0x4E1D0001 + QUEUED - 1);
    Calls = GpuCalls(Gpu, First);
    CheckCalls(&Calls);
    CheckPatches(&Calls);
    FreeCalls(&Calls);
    DestroyMemory(&Held, HeldMemory);
    DestroyMemory(&Free, FreeMemory);
    DestroyClient(&Held);
    DestroyClient(&Free);
}

/* The low-priority job never finishes by itself, so the high-priority one completes only if it is preempted */
static void test_preemption(const GPU *Gpu)
{
    D3DKMT_SETCONTEXTSCHEDULINGPRIORITY Priority = {0};
    D3DKMT_HANDLE LowMemory, HighMemory;
    CLIENT Low, High;
    LONG64 First;
    NTSTATUS Status;
    ULONG Index;
    CALLS Calls;

    if (!CreateClient(&Low, Gpu, 0))
        return;
    if (!CreateClient(&High, Gpu, 0))
    {
        DestroyClient(&Low);
        return;
    }
    Priority.hContext = High.Context;
    Priority.Priority = 5;
    Status = D3DKMTSetContextSchedulingPriority(&Priority);
    ok(Status == STATUS_SUCCESS, "D3DKMTSetContextSchedulingPriority failed: %08lx\n", Status);
    LowMemory = ResidentMemory(&Low);
    HighMemory = ResidentMemory(&High);
    First = GpuMark(Gpu);
    QueueGate(&Low);
    for (Index = 0; Index < QUEUED; Index++)
        SubmitFill(&Low, LowMemory, 0x10300001 + Index);
    WaitForCall(Gpu, &Calls, First, TestGpuSubmitCommand, 0);
    FreeCalls(&Calls);
    SubmitFill(&High, HighMemory, 0x41640001);
    Idle(&High);
    CheckValue(&High, HighMemory, 0x41640001);
    GpuWrite(Gpu, TESTGPU_ENGINE(0, TESTGPU_ENGINE_OPEN_GATE), 1);
    Idle(&Low);
    CheckValue(&Low, LowMemory, 0x10300001 + QUEUED - 1);
    Calls = GpuCalls(Gpu, First);
    ok(CountCalls(&Calls, TestGpuPreemptCommand) >= 1, "No preemption was requested\n");
    ok(CountCalls(&Calls, TestGpuResetFromTimeout) == 0 && CountCalls(&Calls, TestGpuResetEngine) == 0, "The engine was reset\n");
    CheckCalls(&Calls);
    CheckPatches(&Calls);
    PrintCalls(&Calls);
    FreeCalls(&Calls);
    DestroyMemory(&Low, LowMemory);
    DestroyMemory(&High, HighMemory);
    DestroyClient(&Low);
    DestroyClient(&High);
}

/* One job that takes longer than the timeout, with nothing else to run. It yields when asked, but only a GPU with
 * engine resets is asked to; there it is submitted again until it is done. Windows 11 still resets the engine at
 * some of these preemptions, at the 7th to the 35th in eight runs */
static void test_slow(const GPU *Gpu)
{
    const TESTGPU_TRACE_RECORD *Record;
    BOOL Yields;
    D3DKMT_HANDLE Memory;
    CLIENT Client;
    LONG64 First;
    NTSTATUS Status;
    ULONG Submissions = 0, Index;
    CALLS Calls;

    if (!CreateClient(&Client, Gpu, 0))
        return;
    Memory = ResidentMemory(&Client);
    First = GpuMark(Gpu);
    QueueGate(&Client);
    SubmitFill(&Client, Memory, 0x51030001);
    for (;;)
    {
        Calls = GpuCalls(Gpu, First);
        Yields = FindCall(&Calls, TestGpuPreemptCommand, 0) != NULL;
        Record = FindCall(&Calls, TestGpuResetEngine, 0);
        if (!Record)
            Record = FindCall(&Calls, TestGpuRestartFromTimeout, 0);
        for (Submissions = 0, Index = 0; Index < Calls.Count; Index++)
            if (Calls.Records[Index].Ddi == TestGpuSubmitCommand && !(Calls.Records[Index].Arguments[2] & SUBMIT_PAGING))
                Submissions++;
        if ((Record && Record->Status != TESTGPU_TRACE_PENDING) || Submissions > 1)
            break;
        FreeCalls(&Calls);
        SwitchToThread();
    }
    trace("A GPU that %s\n", Yields ? "yields" : "is reset");
    ok(CountCalls(&Calls, TestGpuResetEngine) == 0, "The engine was reset\n");
    ok(CountCalls(&Calls, TestGpuResetFromTimeout) == !Yields, "The GPU was reset %lu times\n",
       CountCalls(&Calls, TestGpuResetFromTimeout));
    ok(CountCalls(&Calls, TestGpuPreemptCommand) == Yields, "%lu preemptions were requested\n",
       CountCalls(&Calls, TestGpuPreemptCommand));
    ok(Submissions == 1u + Yields, "The slow job was submitted %lu times\n", Submissions);
    CheckCalls(&Calls);
    CheckPatches(&Calls);
    PrintCalls(&Calls);
    FreeCalls(&Calls);
    if (Yields)
    {
        GpuWrite(Gpu, TESTGPU_ENGINE(0, TESTGPU_ENGINE_OPEN_GATE), 1);
        Status = WaitForIdle(&Client);
        ok(Status == STATUS_SUCCESS, "Waiting for idle returned %08lx\n", Status);
        ok(DeviceState(&Client) == D3DKMT_DEVICEEXECUTION_ACTIVE, "The slow device is in state %d\n", DeviceState(&Client));
        CheckValue(&Client, Memory, 0x51030001);
    }
    else
    {
        trace("Waiting for idle returned %08lx\n", WaitForIdle(&Client));
        ok(DeviceState(&Client) == D3DKMT_DEVICEEXECUTION_HUNG, "The slow device is in state %d\n", DeviceState(&Client));
    }
    DestroyMemory(&Client, Memory);
    DestroyClient(&Client);
}

static void test_recovery(const GPU *Gpu, BOOL Hang)
{
    D3DKMT_DEVICEEXECUTION_STATE Expected = Hang ? D3DKMT_DEVICEEXECUTION_HUNG : D3DKMT_DEVICEEXECUTION_ERROR_DMAFAULT;
    D3DKMT_HANDLE GuiltyMemory, OtherMemory;
    CLIENT Guilty, Other, New;
    const TESTGPU_TRACE_RECORD *Report;
    ULONG Resets, Full;
    LONG64 First;
    NTSTATUS Status;
    CALLS Calls;

    if (!CreateClient(&Guilty, Gpu, 0))
        return;
    if (!CreateClient(&Other, Gpu, 2))
    {
        DestroyClient(&Guilty);
        return;
    }
    GuiltyMemory = ResidentMemory(&Guilty);
    OtherMemory = ResidentMemory(&Other);
    SubmitFill(&Other, OtherMemory, 0x07E40001);
    Idle(&Other);
    First = GpuMark(Gpu);
    if (Hang)
        GpuWrite(Gpu, TESTGPU_ENGINE(0, TESTGPU_ENGINE_HANG), 1);
    else
        QueueRaw(&Guilty, TESTGPU_CMD_FILL, 0x7000000000, 4, 0);
    SubmitFill(&Guilty, GuiltyMemory, 0x64170001);
    Status = WaitForIdle(&Guilty);
    trace("%s: waiting for idle returned %08lx\n", Hang ? "hang" : "fault", Status);
    Calls = GpuCalls(Gpu, First);
    Full = CountCalls(&Calls, TestGpuResetFromTimeout);
    Resets = Full + CountCalls(&Calls, TestGpuResetEngine);
    ok(Resets == (ULONG)Hang, "%s: the GPU was reset %lu times\n", Hang ? "hang" : "fault", Resets);
    if (Full)
    {
        FreeCalls(&Calls);
        WaitForCall(Gpu, &Calls, First, TestGpuRestartFromTimeout, Full - 1);
    }
    ok(CountCalls(&Calls, TestGpuRestartFromTimeout) == Full, "%s: %lu resets and %lu restarts\n", Hang ? "hang" : "fault", Full,
       CountCalls(&Calls, TestGpuRestartFromTimeout));
    ok(CountCalls(&Calls, TestGpuCollectDbgInfo) == Resets, "%s: %lu debug reports for %lu resets\n", Hang ? "hang" : "fault",
       CountCalls(&Calls, TestGpuCollectDbgInfo), Resets);
    Report = FindCall(&Calls, TestGpuCollectDbgInfo, 0);
    if (Report)
    {
        const TESTGPU_TRACE_RECORD *Reset = FindCall(&Calls, Full ? TestGpuResetFromTimeout : TestGpuResetEngine, 0);

        ok(Report->Arguments[0] == (Full ? 0x117 : 0x141), "%s: the debug report has reason %I64x\n", Hang ? "hang" : "fault",
           Report->Arguments[0]);
        ok(Reset && Report->Number < Reset->Number, "%s: the debug report comes after the reset\n", Hang ? "hang" : "fault");
    }
    CheckCalls(&Calls);
    PrintCalls(&Calls);
    FreeCalls(&Calls);
    ok(DeviceState(&Guilty) == Expected, "%s: the guilty device is in state %d\n", Hang ? "hang" : "fault", DeviceState(&Guilty));
    trace("%s: the other device is in state %d\n", Hang ? "hang" : "fault", DeviceState(&Other));
    QueueFill(&Guilty, GuiltyMemory, 0, SIZE, 0);
    Status = Submit(&Guilty);
    trace("%s: rendering on the lost device returned %08lx\n", Hang ? "hang" : "fault", Status);
    if (!Full)
        CheckValue(&Other, OtherMemory, 0x07E40001);
    if (CreateClient(&New, Gpu, 0))
    {
        D3DKMT_HANDLE Memory = ResidentMemory(&New);

        SubmitFill(&New, Memory, 0x4E300001);
        Idle(&New);
        CheckValue(&New, Memory, 0x4E300001);
        DestroyMemory(&New, Memory);
        DestroyClient(&New);
    }
    DestroyMemory(&Guilty, GuiltyMemory);
    DestroyMemory(&Other, OtherMemory);
    DestroyClient(&Guilty);
    DestroyClient(&Other);
}

#define ENGINE_TEST(Name, Calls) \
START_TEST(Name) \
{ \
    GPU Gpu; \
\
    if (!GpuOpen(&Gpu)) \
    { \
        skip("The test GPU has no adapter\n"); \
        return; \
    } \
    Calls; \
    GpuClose(&Gpu); \
}

/* Windows 11 stops with bug check 0x116 at the third GPU reset in a row: run these one per boot */
ENGINE_TEST(engine, test_order(&Gpu, 0); test_order(&Gpu, 1); test_order(&Gpu, 2); test_held_engine(&Gpu))
ENGINE_TEST(preemption, test_preemption(&Gpu))
ENGINE_TEST(slow, test_slow(&Gpu))
ENGINE_TEST(fault, test_recovery(&Gpu, FALSE))
ENGINE_TEST(hang, test_recovery(&Gpu, TRUE))

static NTSTATUS SignalSync(const CLIENT *Client, D3DKMT_HANDLE Sync, UINT64 Value)
{
    D3DKMT_SIGNALSYNCHRONIZATIONOBJECT2 Signal = {0};

    Signal.hContext = Client->Context;
    Signal.ObjectCount = 1;
    Signal.ObjectHandleArray[0] = Sync;
    Signal.Fence.FenceValue = Value;
    return D3DKMTSignalSynchronizationObject2(&Signal);
}

static NTSTATUS WaitSync(const CLIENT *Client, D3DKMT_HANDLE Sync, UINT64 Value)
{
    D3DKMT_WAITFORSYNCHRONIZATIONOBJECT2 Wait = {0};

    Wait.hContext = Client->Context;
    Wait.ObjectCount = 1;
    Wait.ObjectHandleArray[0] = Sync;
    Wait.Fence.FenceValue = Value;
    return D3DKMTWaitForSynchronizationObject2(&Wait);
}

static NTSTATUS DestroySync(D3DKMT_HANDLE Sync)
{
    D3DKMT_DESTROYSYNCHRONIZATIONOBJECT Destroy = {0};

    Destroy.hSyncObject = Sync;
    return D3DKMTDestroySynchronizationObject(&Destroy);
}

/* One device creates the object, another one of the process uses it, and the work of the two is ordered by it */
static void test_other_device(const GPU *Gpu, D3DDDI_SYNCHRONIZATIONOBJECT_TYPE Type, BOOL Shared)
{
    D3DKMT_CREATESYNCHRONIZATIONOBJECT2 Create = {0};
    D3DKMT_OPENSYNCHRONIZATIONOBJECT Open = {0};
    D3DKMT_LOCK Lock = {0};
    D3DKMT_HANDLE Handle, Memory;
    CLIENT Maker, User;
    NTSTATUS Status;

    if (!CreateClient(&Maker, Gpu, 0))
        return;
    if (!CreateClient(&User, Gpu, 1))
    {
        DestroyClient(&Maker);
        return;
    }
    Memory = ResidentMemory(&User);
    Create.hDevice = Maker.Device;
    Create.Info.Type = Type;
    Create.Info.Flags.Shared = Shared;
    if (Type == D3DDDI_SEMAPHORE)
        Create.Info.Semaphore.MaxCount = 4;
    if (Type == D3DDDI_SYNCHRONIZATION_MUTEX)
        Create.Info.SynchronizationMutex.InitialState = TRUE;
    Status = D3DKMTCreateSynchronizationObject2(&Create);
    ok(Status == STATUS_SUCCESS, "Creating an object of type %d (shared %d) failed: %08lx\n", Type, Shared, Status);
    Handle = Create.hSyncObject;
    if (Shared)
    {
        Open.hSharedHandle = Create.Info.SharedHandle;
        Status = D3DKMTOpenSynchronizationObject(&Open);
        ok(Status == STATUS_SUCCESS, "Opening type %d failed: %08lx\n", Type, Status);
        Handle = Open.hSyncObject;
    }
    if (Type == D3DDDI_SYNCHRONIZATION_MUTEX)
    {
        Status = WaitSync(&Maker, Create.hSyncObject, 0);
        ok(Status == STATUS_SUCCESS, "Type %d (shared %d): the maker's wait returned %08lx\n", Type, Shared, Status);
    }

    /* A wait is only taken after the signal it waits for was queued */
    Status = WaitSync(&User, Handle, 1);
    ok(Status == (Type == D3DDDI_FENCE ? STATUS_INVALID_PARAMETER : STATUS_UNSUCCESSFUL),
       "Type %d (shared %d): waiting before the signal returned %08lx\n", Type, Shared, Status);
    SubmitFill(&User, Memory, 0x57A17001);
    Idle(&User);
    CheckValue(&User, Memory, 0x57A17001);
    QueueGate(&Maker);
    Status = Submit(&Maker);
    ok(Status == STATUS_SUCCESS, "D3DKMTRender failed: %08lx\n", Status);
    Status = SignalSync(&Maker, Create.hSyncObject, 1);
    ok(Status == STATUS_SUCCESS, "Type %d (shared %d): the maker's signal returned %08lx\n", Type, Shared, Status);
    Status = WaitSync(&User, Handle, 1);
    ok(Status == STATUS_SUCCESS, "Type %d (shared %d): waiting on another device returned %08lx\n", Type, Shared, Status);
    SubmitFill(&User, Memory, 0x57A17002);
    Lock.hDevice = User.Device;
    Lock.hAllocation = Memory;
    Lock.Flags.LockEntire = 1;
    Lock.Flags.DonotWait = 1;
    Status = D3DKMTLock(&Lock);
    ok(Status == STATUS_GRAPHICS_ALLOCATION_BUSY, "Type %d (shared %d): locking the memory of waiting work returned %08lx\n", Type, Shared,
       Status);
    if (Status == STATUS_SUCCESS)
        UnlockMemory(&User, Memory);
    GpuWrite(Gpu, TESTGPU_ENGINE(0, TESTGPU_ENGINE_OPEN_GATE), 1);
    Idle(&User);
    CheckValue(&User, Memory, 0x57A17002);

    Status = SignalSync(&User, Handle, 2);
    ok(Status == STATUS_SUCCESS, "Type %d (shared %d): signalling on another device returned %08lx\n", Type, Shared, Status);
    Status = WaitSync(&Maker, Create.hSyncObject, 2);
    ok(Status == STATUS_SUCCESS, "Type %d (shared %d): the maker's second wait returned %08lx\n", Type, Shared, Status);
    Idle(&Maker);
    DestroyClient(&Maker);

    /* The device is gone, its objects are not */
    Status = SignalSync(&User, Create.hSyncObject, 3);
    ok(Status == STATUS_SUCCESS, "Type %d (shared %d): signalling without the maker returned %08lx\n", Type, Shared, Status);
    Status = WaitSync(&User, Handle, 3);
    ok(Status == STATUS_SUCCESS, "Type %d (shared %d): waiting without the maker returned %08lx\n", Type, Shared, Status);
    SubmitFill(&User, Memory, 0x57A17003);
    Idle(&User);
    CheckValue(&User, Memory, 0x57A17003);
    DestroyMemory(&User, Memory);
    DestroyClient(&User);
    Status = DestroySync(Handle);
    ok(Status == STATUS_SUCCESS, "Type %d (shared %d): destroying the object returned %08lx\n", Type, Shared, Status);
    Status = DestroySync(Create.hSyncObject);
    ok(Status == (Shared ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER), "Type %d (shared %d): destroying the maker's handle returned %08lx\n",
       Type, Shared, Status);
}

/* Mutexes, semaphores and fences belong to the adapter, a monitored fence to its device */
START_TEST(syncs)
{
    static const struct
    {
        D3DDDI_SYNCHRONIZATIONOBJECT_TYPE Type;
        BOOL Outlives;
    } Cases[] =
    {
        {D3DDDI_SEMAPHORE, TRUE},
        {D3DDDI_FENCE, TRUE},
        {D3DDDI_MONITORED_FENCE, FALSE},
    };
    CLIENT Client;
    NTSTATUS Status;
    ULONG Index;
    GPU Gpu;

    if (!GpuOpen(&Gpu))
    {
        skip("The test GPU has no adapter\n");
        return;
    }
    if (!CreateClient(&Client, &Gpu, 0))
    {
        GpuClose(&Gpu);
        return;
    }
    for (Index = 0; Index < ARRAYSIZE(Cases); Index++)
    {
        D3DKMT_CREATESYNCHRONIZATIONOBJECT2 Create = {0};
        D3DKMT_SIGNALSYNCHRONIZATIONOBJECT2 Signal = {0};
        D3DKMT_WAITFORSYNCHRONIZATIONOBJECT2 Wait = {0};
        D3DKMT_DESTROYSYNCHRONIZATIONOBJECT Destroy = {0};
        D3DKMT_DESTROYDEVICE DestroyDevice = {0};
        D3DKMT_CREATEDEVICE Device = {{0}};
        NTSTATUS Expected = Cases[Index].Outlives ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;

        Device.hAdapter = Gpu.Adapter;
        Status = D3DKMTCreateDevice(&Device);
        ok(Status == STATUS_SUCCESS, "Creating a device failed: %08lx\n", Status);
        Create.hDevice = Device.hDevice;
        Create.Info.Type = Cases[Index].Type;
        if (Create.Info.Type == D3DDDI_SEMAPHORE)
            Create.Info.Semaphore.MaxCount = 4;
        Status = D3DKMTCreateSynchronizationObject2(&Create);
        DestroyDevice.hDevice = Device.hDevice;
        if (Create.Info.Type == D3DDDI_MONITORED_FENCE && !Client.PagingQueue)
        {
            D3DKMTDestroyDevice(&DestroyDevice);
            continue;
        }
        ok(Status == STATUS_SUCCESS, "Creating an object of type %d failed: %08lx\n", Create.Info.Type, Status);
        Status = D3DKMTDestroyDevice(&DestroyDevice);
        ok(Status == STATUS_SUCCESS, "Destroying the device of type %d failed: %08lx\n", Create.Info.Type, Status);

        Signal.hContext = Wait.hContext = Client.Context;
        Signal.ObjectCount = Wait.ObjectCount = 1;
        Signal.ObjectHandleArray[0] = Wait.ObjectHandleArray[0] = Create.hSyncObject;
        Signal.Fence.FenceValue = Wait.Fence.FenceValue = 1;
        Status = D3DKMTSignalSynchronizationObject2(&Signal);
        ok(Status == Expected, "Type %d: signalling returned %08lx\n", Create.Info.Type, Status);
        Status = D3DKMTWaitForSynchronizationObject2(&Wait);
        ok(Status == Expected, "Type %d: waiting returned %08lx\n", Create.Info.Type, Status);
        Destroy.hSyncObject = Create.hSyncObject;
        Status = D3DKMTDestroySynchronizationObject(&Destroy);
        ok(Status == Expected, "Type %d: destroying returned %08lx\n", Create.Info.Type, Status);
        Status = D3DKMTDestroySynchronizationObject(&Destroy);
        ok(Status == STATUS_INVALID_PARAMETER, "Type %d: destroying again returned %08lx\n", Create.Info.Type, Status);
    }
    Status = WaitForIdle(&Client);
    ok(Status == STATUS_SUCCESS, "The context does not become idle: %08lx\n", Status);
    DestroyClient(&Client);
    for (Index = 0; Index < 6; Index++)
    {
        static const D3DDDI_SYNCHRONIZATIONOBJECT_TYPE Types[] = {D3DDDI_SYNCHRONIZATION_MUTEX, D3DDDI_SEMAPHORE, D3DDDI_FENCE};

        test_other_device(&Gpu, Types[Index % 3], Index >= 3);
    }
    GpuClose(&Gpu);
}
