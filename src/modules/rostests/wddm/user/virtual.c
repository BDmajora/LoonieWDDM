/*
 * PROJECT:     LiberNT WDDM tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tests GPU virtual addresses: mappings, protections, faults and submissions by address
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "gpu.h"

#define PAGE        0x1000
#define SIZE        0x10000
#define PAGES       (SIZE / PAGE)
#define LARGE       0x3000000
/* DXGK_SUBMITCOMMANDFLAGS::Resubmission */
#define SUBMIT_AGAIN 0x80
#define COMMANDS    (PAGE / sizeof(TESTGPU_COMMAND))

typedef struct _VIRTUAL_CLIENT
{
    CLIENT Client;
    D3DKMT_HANDLE CommandMemory;
    D3DGPU_VIRTUAL_ADDRESS CommandAddress;
    TESTGPU_COMMAND *Commands;
    ULONG Count;
    /* With hardware scheduling the client has a hardware queue, and Fence is the progress fence of it */
    D3DKMT_HANDLE HwQueue;
    D3DKMT_HANDLE Fence;
    const volatile UINT64 *FenceValue;
    D3DGPU_VIRTUAL_ADDRESS FenceAddress;
    UINT64 Submitted;
} VIRTUAL_CLIENT;

static NTSTATUS WaitForFence(CLIENT *Client, D3DKMT_HANDLE Fence, UINT64 Value)
{
    D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU Wait = {0};

    Wait.hDevice = Client->Device;
    Wait.ObjectCount = 1;
    Wait.ObjectHandleArray = &Fence;
    Wait.FenceValueArray = &Value;
    return D3DKMTWaitForSynchronizationObjectFromCpu(&Wait);
}

static NTSTATUS Map(CLIENT *Client, D3DKMT_HANDLE Memory, UINT64 Offset, UINT64 Pages, UINT64 Protection, D3DGPU_VIRTUAL_ADDRESS *Address)
{
    D3DDDI_MAPGPUVIRTUALADDRESS Args = {0};
    NTSTATUS Status;

    Args.hPagingQueue = Client->PagingQueue;
    Args.BaseAddress = *Address;
    Args.hAllocation = Memory;
    Args.OffsetInPages = Offset;
    Args.SizeInPages = Pages;
    Args.Protection.Value = Protection;
    Status = D3DKMTMapGpuVirtualAddress(&Args);
    if (!NT_SUCCESS(Status))
        return Status;
    ok(*Address == 0 || *Address == Args.VirtualAddress, "Mapped at %I64x, not at %I64x\n", Args.VirtualAddress, *Address);
    ok((Args.VirtualAddress & (PAGE - 1)) == 0, "Mapped at %I64x\n", Args.VirtualAddress);
    ok(Args.VirtualAddress != 0, "Mapped at 0\n");
    *Address = Args.VirtualAddress;
    return Status == STATUS_PENDING ? WaitForFence(Client, Client->PagingFence, Args.PagingFenceValue) : Status;
}

static D3DGPU_VIRTUAL_ADDRESS MapWritable(CLIENT *Client, D3DKMT_HANDLE Memory, UINT64 Offset, UINT64 Pages)
{
    D3DDDIGPUVIRTUALADDRESS_PROTECTION_TYPE Protection = {0};
    D3DGPU_VIRTUAL_ADDRESS Address = 0;
    NTSTATUS Status;

    Protection.Write = 1;
    Status = Map(Client, Memory, Offset, Pages, Protection.Value, &Address);
    ok(Status == STATUS_SUCCESS, "D3DKMTMapGpuVirtualAddress failed: %08lx\n", Status);
    return Address;
}

static NTSTATUS FreeRange(CLIENT *Client, D3DGPU_VIRTUAL_ADDRESS Address, UINT64 Size)
{
    D3DKMT_FREEGPUVIRTUALADDRESS Args = {0};

    Args.hAdapter = Client->Gpu->Adapter;
    Args.BaseAddress = Address;
    Args.Size = Size;
    return D3DKMTFreeGpuVirtualAddress(&Args);
}

static void *Lock2(CLIENT *Client, D3DKMT_HANDLE Memory)
{
    D3DKMT_LOCK2 Args = {0};
    NTSTATUS Status;

    Args.hDevice = Client->Device;
    Args.hAllocation = Memory;
    Status = D3DKMTLock2(&Args);
    ok(Status == STATUS_SUCCESS, "D3DKMTLock2 failed: %08lx\n", Status);
    return Status == STATUS_SUCCESS ? Args.pData : NULL;
}

static void Unlock2(CLIENT *Client, D3DKMT_HANDLE Memory)
{
    D3DKMT_UNLOCK2 Args = {Client->Device, Memory};
    NTSTATUS Status = D3DKMTUnlock2(&Args);

    ok(Status == STATUS_SUCCESS, "D3DKMTUnlock2 failed: %08lx\n", Status);
}

static D3DKMT_HANDLE ResidentMemory(CLIENT *Client, ULONG Size)
{
    D3DKMT_HANDLE Memory = CreateMemory(Client, Size);
    NTSTATUS Status = MakeResident(Client, Memory);

    ok(Status == STATUS_SUCCESS, "D3DKMTMakeResident failed: %08lx\n", Status);
    return Memory;
}

static NTSTATUS CreateHwQueue(VIRTUAL_CLIENT *Space)
{
    D3DKMT_CREATEHWQUEUE Queue = {0};
    NTSTATUS Status;

    Queue.hHwContext = Space->Client.Context;
    Status = D3DKMTCreateHwQueue(&Queue);
    ok(Status == STATUS_SUCCESS, "D3DKMTCreateHwQueue failed: %08lx\n", Status);
    if (Status != STATUS_SUCCESS)
        return Status;
    Space->HwQueue = Queue.hHwQueue;
    Space->Fence = Queue.hHwQueueProgressFence;
    Space->FenceValue = Queue.HwQueueProgressFenceCPUVirtualAddress;
    Space->FenceAddress = Queue.HwQueueProgressFenceGPUVirtualAddress;
    return Status;
}

static void DestroySpace(VIRTUAL_CLIENT *Space)
{
    D3DKMT_DESTROYSYNCHRONIZATIONOBJECT Fence = {Space->Fence};
    D3DKMT_DESTROYHWQUEUE Queue = {Space->HwQueue};
    NTSTATUS Status;

    if (Space->Commands)
        Unlock2(&Space->Client, Space->CommandMemory);
    if (Space->CommandMemory)
    {
        Status = DestroyMemory(&Space->Client, Space->CommandMemory);
        ok(Status == STATUS_SUCCESS, "D3DKMTDestroyAllocation failed: %08lx\n", Status);
    }
    if (Space->HwQueue)
    {
        Status = D3DKMTDestroyHwQueue(&Queue);
        ok(Status == STATUS_SUCCESS, "D3DKMTDestroyHwQueue failed: %08lx\n", Status);
    }
    else if (Space->Fence)
    {
        Status = D3DKMTDestroySynchronizationObject(&Fence);
        ok(Status == STATUS_SUCCESS, "D3DKMTDestroySynchronizationObject failed: %08lx\n", Status);
    }
    DestroyClient(&Space->Client);
}

static BOOL CreateSpace(VIRTUAL_CLIENT *Space, const GPU *Gpu, ULONG Node)
{
    D3DKMT_CREATESYNCHRONIZATIONOBJECT2 Fence = {0};
    D3DKMT_CREATECONTEXTVIRTUAL Context = {0};
    D3DKMT_CREATEPAGINGQUEUE Queue = {0};
    D3DKMT_CREATEDEVICE Device = {0};
    CLIENT *Client = &Space->Client;
    NTSTATUS Status;

    ZeroMemory(Space, sizeof(*Space));
    Client->Gpu = Gpu;
    Device.hAdapter = Gpu->Adapter;
    Status = D3DKMTCreateDevice(&Device);
    ok(Status == STATUS_SUCCESS, "D3DKMTCreateDevice failed: %08lx\n", Status);
    if (Status != STATUS_SUCCESS)
        return FALSE;
    Client->Device = Device.hDevice;
    Queue.hDevice = Device.hDevice;
    Queue.Priority = D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL;
    Status = D3DKMTCreatePagingQueue(&Queue);
    ok(Status == STATUS_SUCCESS, "D3DKMTCreatePagingQueue failed: %08lx\n", Status);
    if (Status != STATUS_SUCCESS)
        goto Failed;
    Client->PagingQueue = Queue.hPagingQueue;
    Client->PagingFence = Queue.hSyncObject;
    Context.hDevice = Device.hDevice;
    Context.NodeOrdinal = Node;
    Context.EngineAffinity = 1;
    Context.ClientHint = D3DKMT_CLIENTHINT_DX12;
    Context.Flags.HwQueueSupported = SchedulesInHardware(Gpu);
    Status = D3DKMTCreateContextVirtual(&Context);
    ok(Status == STATUS_SUCCESS, "D3DKMTCreateContextVirtual failed: %08lx\n", Status);
    if (Status != STATUS_SUCCESS)
        goto Failed;
    Client->Context = Context.hContext;
    if (Context.Flags.HwQueueSupported)
    {
        if (CreateHwQueue(Space) != STATUS_SUCCESS)
            goto Failed;
    }
    else
    {
        Fence.hDevice = Device.hDevice;
        Fence.Info.Type = D3DDDI_MONITORED_FENCE;
        Fence.Info.MonitoredFence.EngineAffinity = 1;
        Status = D3DKMTCreateSynchronizationObject2(&Fence);
        ok(Status == STATUS_SUCCESS, "D3DKMTCreateSynchronizationObject2 failed: %08lx\n", Status);
        if (Status != STATUS_SUCCESS)
            goto Failed;
        Space->Fence = Fence.hSyncObject;
        Space->FenceValue = Fence.Info.MonitoredFence.FenceValueCPUVirtualAddress;
        Space->FenceAddress = Fence.Info.MonitoredFence.FenceValueGPUVirtualAddress;
    }
    ok(Space->FenceValue != NULL && Space->FenceAddress != 0, "The fence is mapped at %p and %I64x\n", Space->FenceValue, Space->FenceAddress);
    Space->CommandMemory = ResidentMemory(Client, PAGE);
    Space->CommandAddress = MapWritable(Client, Space->CommandMemory, 0, 1);
    Space->Commands = Lock2(Client, Space->CommandMemory);
    if (Space->CommandAddress != 0 && Space->Commands)
        return TRUE;

Failed:
    DestroySpace(Space);
    return FALSE;
}

static void Add(VIRTUAL_CLIENT *Space, ULONG Operation, UINT64 Target, UINT64 Source, ULONG Length, ULONG Value)
{
    TESTGPU_COMMAND *Command = &Space->Commands[Space->Count];

    ok(Space->Count < COMMANDS, "The command buffer is full\n");
    if (Space->Count == COMMANDS)
        return;
    ZeroMemory(Command, sizeof(*Command));
    Command->Operation = Operation;
    Command->Target = Target;
    Command->Source = Source;
    Command->Length = Length;
    Command->Value = Value;
    Space->Count++;
}

static NTSTATUS Signal(VIRTUAL_CLIENT *Space)
{
    D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU Args = {0};
    UINT64 Value = ++Space->Submitted;

    Args.hContext = Space->Client.Context;
    Args.ObjectCount = 1;
    Args.ObjectHandleArray = &Space->Fence;
    Args.MonitoredFenceValueArray = &Value;
    return D3DKMTSignalSynchronizationObjectFromGpu(&Args);
}

static NTSTATUS QueueToHardware(VIRTUAL_CLIENT *Space)
{
    D3DKMT_SUBMITCOMMANDTOHWQUEUE Args = {0};
    NTSTATUS Status;

    Add(Space, TESTGPU_CMD_WRITE, Space->FenceAddress, 0, sizeof(ULONG), (ULONG)++Space->Submitted);
    MemoryBarrier();
    Args.hHwQueue = Space->HwQueue;
    Args.HwQueueProgressFenceId = Space->Submitted;
    Args.CommandBuffer = Space->CommandAddress;
    Args.CommandLength = Space->Count * sizeof(*Space->Commands);
    Status = D3DKMTSubmitCommandToHwQueue(&Args);
    Space->Count = 0;
    ok(Status == STATUS_SUCCESS, "D3DKMTSubmitCommandToHwQueue failed: %08lx\n", Status);
    return Status;
}

/* Runs the commands added since the last call and signals the fence after them */
static NTSTATUS Queue(VIRTUAL_CLIENT *Space)
{
    D3DKMT_SUBMITCOMMAND Args = {0};
    NTSTATUS Status;

    if (Space->HwQueue)
        return QueueToHardware(Space);
    MemoryBarrier();
    Args.Commands = Space->CommandAddress;
    Args.CommandLength = Space->Count * sizeof(*Space->Commands);
    Args.BroadcastContextCount = 1;
    Args.BroadcastContext[0] = Space->Client.Context;
    Status = D3DKMTSubmitCommand(&Args);
    Space->Count = 0;
    ok(Status == STATUS_SUCCESS, "D3DKMTSubmitCommand failed: %08lx\n", Status);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = Signal(Space);
    ok(Status == STATUS_SUCCESS, "D3DKMTSignalSynchronizationObjectFromGpu failed: %08lx\n", Status);
    return Status;
}

static NTSTATUS Run(VIRTUAL_CLIENT *Space)
{
    NTSTATUS Status = Queue(Space);

    return NT_SUCCESS(Status) ? WaitForFence(&Space->Client, Space->Fence, Space->Submitted) : Status;
}

static void RunGood(VIRTUAL_CLIENT *Space, const char *What)
{
    NTSTATUS Status = Run(Space);

    ok(Status == STATUS_SUCCESS, "%s: waiting for the commands failed: %08lx\n", What, Status);
    ok(DeviceState(&Space->Client) == D3DKMT_DEVICEEXECUTION_ACTIVE, "%s: the device is in state %d\n", What, DeviceState(&Space->Client));
}

static void CheckWords(VIRTUAL_CLIENT *Space, D3DKMT_HANDLE Memory, ULONG Page, ULONG First, ULONG Last, const char *What)
{
    const ULONG *Data = Lock2(&Space->Client, Memory);

    if (!Data)
        return;
    Data += Page * (PAGE / 4);
    ok(Data[0] == First && Data[PAGE / 4 - 1] == Last, "%s: page %lu has %08lx and %08lx, not %08lx and %08lx\n", What, Page,
       Data[0], Data[PAGE / 4 - 1], First, Last);
    Unlock2(&Space->Client, Memory);
}

static void Release(VIRTUAL_CLIENT *Space, D3DKMT_HANDLE Memory)
{
    NTSTATUS Status = DestroyMemory(&Space->Client, Memory);

    ok(Status == STATUS_SUCCESS, "D3DKMTDestroyAllocation failed: %08lx\n", Status);
}

static void test_mappings(const GPU *Gpu, ULONG Node)
{
    D3DGPU_VIRTUAL_ADDRESS Whole, Part, Target, Fixed;
    D3DKMT_HANDLE Memory, Other;
    D3DDDIGPUVIRTUALADDRESS_PROTECTION_TYPE Protection = {0};
    ULONG Index;
    NTSTATUS Status;
    VIRTUAL_CLIENT Space;
    CALLS Calls;
    LONG64 First = GpuMark(Gpu);

    if (!CreateSpace(&Space, Gpu, Node))
        return;
    Memory = ResidentMemory(&Space.Client, SIZE);
    Other = ResidentMemory(&Space.Client, SIZE);
    Whole = MapWritable(&Space.Client, Memory, 0, PAGES);
    Target = MapWritable(&Space.Client, Other, 0, PAGES);
    for (Index = 0; Index < PAGES; Index++)
        Add(&Space, TESTGPU_CMD_FILL, Whole + Index * PAGE, 0, PAGE, 0x11000000 + Index);
    Add(&Space, TESTGPU_CMD_COPY, Target, Whole, SIZE, 0);
    RunGood(&Space, "a filled mapping");
    for (Index = 0; Index < PAGES; Index++)
    {
        CheckWords(&Space, Memory, Index, 0x11000000 + Index, 0x11000000 + Index, "filled");
        CheckWords(&Space, Other, Index, 0x11000000 + Index, 0x11000000 + Index, "copied");
    }

    Part = MapWritable(&Space.Client, Memory, 5, 2);
    ok(Part + 2 * PAGE <= Whole || Part >= Whole + SIZE, "The second mapping %I64x overlaps the first %I64x\n", Part, Whole);
    Add(&Space, TESTGPU_CMD_FILL, Part + PAGE - 4, 0, 8, 0x22000000);
    RunGood(&Space, "a second mapping of a part");
    CheckWords(&Space, Memory, 5, 0x11000005, 0x22000000, "through the second mapping");
    CheckWords(&Space, Memory, 6, 0x22000000, 0x11000006, "through the second mapping");

    /* The page tables change under addresses that the GPU has just used */
    Status = FreeRange(&Space.Client, Part, 2 * PAGE);
    ok(Status == STATUS_SUCCESS, "D3DKMTFreeGpuVirtualAddress failed: %08lx\n", Status);
    Fixed = Part;
    Protection.Write = 1;
    Status = Map(&Space.Client, Other, 9, 2, Protection.Value, &Fixed);
    ok(Status == STATUS_SUCCESS, "Mapping at a chosen address failed: %08lx\n", Status);
    Add(&Space, TESTGPU_CMD_FILL, Fixed, 0, 4, 0x33000000);
    RunGood(&Space, "an address mapped again");
    CheckWords(&Space, Other, 9, 0x33000000, 0x11000009, "at the address mapped again");
    CheckWords(&Space, Memory, 5, 0x11000005, 0x22000000, "after its mapping was freed");

    Status = FreeRange(&Space.Client, Whole, SIZE);
    ok(Status == STATUS_SUCCESS, "D3DKMTFreeGpuVirtualAddress failed: %08lx\n", Status);
    Release(&Space, Memory);
    Release(&Space, Other);
    DestroySpace(&Space);
    Calls = GpuCalls(Gpu, First);
    printf("calls of the mappings on engine %lu:\n", Node);
    PrintCalls(&Calls);
    CheckCalls(&Calls);
    FreeCalls(&Calls);
}

/* The GPU reads and writes the fence itself */
static void test_fence(const GPU *Gpu)
{
    D3DKMT_SUBMITCOMMAND Empty = {0};
    VIRTUAL_CLIENT Space;
    NTSTATUS Status;
    LONG64 First;
    CALLS Calls;

    if (!CreateSpace(&Space, Gpu, 0))
        return;
    ok(*Space.FenceValue == 0, "The fence starts at %I64u\n", *Space.FenceValue);
    First = GpuMark(Gpu);
    RunGood(&Space, "an empty buffer");
    Empty.BroadcastContextCount = 1;
    Empty.BroadcastContext[0] = Space.Client.Context;
    Status = D3DKMTSubmitCommand(&Empty);
    ok(Status == STATUS_SUCCESS, "An empty buffer without an address returned %08lx\n", Status);
    Calls = GpuCalls(Gpu, First);
    ok(CountCalls(&Calls, TestGpuSubmitCommandVirtual) == 0, "The driver got %lu submissions for empty buffers\n",
       CountCalls(&Calls, TestGpuSubmitCommandVirtual));
    FreeCalls(&Calls);
    ok(*Space.FenceValue == 1, "The fence is at %I64u after the signal\n", *Space.FenceValue);
    Add(&Space, TESTGPU_CMD_WRITE, Space.FenceAddress, 0, 4, 7);
    Space.Submitted = 7;
    RunGood(&Space, "a fence written by the GPU");
    ok(*Space.FenceValue == 8, "The fence is at %I64u\n", *Space.FenceValue);
    Status = WaitForFence(&Space.Client, Space.Fence, 7);
    ok(Status == STATUS_SUCCESS, "Waiting for a value in the past failed: %08lx\n", Status);
    DestroySpace(&Space);
}

/* The contents follow the allocation when it leaves the video memory, and its addresses stay */
static void test_eviction(const GPU *Gpu)
{
    D3DGPU_VIRTUAL_ADDRESS Address;
    D3DKMT_HANDLE Memory;
    NTSTATUS Status;
    ULONG Round;
    VIRTUAL_CLIENT Space;

    if (!CreateSpace(&Space, Gpu, 0))
        return;
    Memory = ResidentMemory(&Space.Client, SIZE);
    Address = MapWritable(&Space.Client, Memory, 0, PAGES);
    Add(&Space, TESTGPU_CMD_FILL, Address, 0, SIZE, 0x44000000);
    RunGood(&Space, "before the eviction");
    for (Round = 1; Round < 4; Round++)
    {
        Status = Evict(&Space.Client, Memory);
        ok(Status == STATUS_SUCCESS, "D3DKMTEvict failed: %08lx\n", Status);
        Status = MakeResident(&Space.Client, Memory);
        ok(Status == STATUS_SUCCESS, "D3DKMTMakeResident failed: %08lx\n", Status);
        Add(&Space, TESTGPU_CMD_FILL, Address + Round * PAGE, 0, 4, 0x44000000 + Round);
        RunGood(&Space, "after the eviction");
        CheckWords(&Space, Memory, 0, 0x44000000, 0x44000000, "after the eviction");
        CheckWords(&Space, Memory, Round, 0x44000000 + Round, 0x44000000, "after the eviction");
    }
    Release(&Space, Memory);
    DestroySpace(&Space);
}

/* Two devices of a process share the addresses of the process, whichever maps them */
static void test_two_devices(const GPU *Gpu)
{
    D3DGPU_VIRTUAL_ADDRESS First, Second;
    D3DKMT_HANDLE Memory, Other;
    VIRTUAL_CLIENT Spaces[2];

    if (!CreateSpace(&Spaces[0], Gpu, 0))
        return;
    if (!CreateSpace(&Spaces[1], Gpu, 2))
    {
        DestroySpace(&Spaces[0]);
        return;
    }
    Memory = ResidentMemory(&Spaces[0].Client, SIZE);
    Other = ResidentMemory(&Spaces[1].Client, SIZE);
    First = MapWritable(&Spaces[0].Client, Memory, 0, PAGES);
    Second = MapWritable(&Spaces[1].Client, Other, 0, PAGES);
    ok(First + SIZE <= Second || Second + SIZE <= First, "Both devices got %I64x and %I64x\n", First, Second);
    Add(&Spaces[0], TESTGPU_CMD_FILL, First, 0, SIZE, 0x55000000);
    RunGood(&Spaces[0], "the first device");
    Add(&Spaces[1], TESTGPU_CMD_COPY, Second, First, SIZE, 0);
    RunGood(&Spaces[1], "the second device");
    CheckWords(&Spaces[1], Other, PAGES - 1, 0x55000000, 0x55000000, "copied from the other device");
    Release(&Spaces[1], Other);
    Release(&Spaces[0], Memory);
    DestroySpace(&Spaces[1]);
    DestroySpace(&Spaces[0]);
}

static void CheckAll(VIRTUAL_CLIENT *Space, D3DKMT_HANDLE Memory, ULONG Value, const char *What)
{
    const ULONG *Data = Lock2(&Space->Client, Memory);
    ULONG Index, Bad = 0;

    if (!Data)
        return;
    for (Index = 0; Index < LARGE / sizeof(*Data); Index++)
        Bad += Data[Index] != Value;
    ok(Bad == 0, "%s: %lu values are not %08lx\n", What, Bad, Value);
    Unlock2(&Space->Client, Memory);
}

/* Each device alone fits into the video memory, both together do not, and their work is queued at the same time */
static void test_swapped_devices(const GPU *Gpu, ULONG SecondNode)
{
    D3DGPU_VIRTUAL_ADDRESS Address[2][2];
    D3DKMT_HANDLE Memory[2][2];
    VIRTUAL_CLIENT Spaces[2];
    ULONG Device, Index, Round;
    NTSTATUS Status;

    if (!CreateSpace(&Spaces[0], Gpu, 0))
        return;
    if (!CreateSpace(&Spaces[1], Gpu, SecondNode))
    {
        DestroySpace(&Spaces[0]);
        return;
    }
    for (Device = 0; Device < 2; Device++)
    {
        for (Index = 0; Index < 2; Index++)
        {
            Memory[Device][Index] = ResidentMemory(&Spaces[Device].Client, LARGE);
            Address[Device][Index] = MapWritable(&Spaces[Device].Client, Memory[Device][Index], 0, LARGE / PAGE);
        }
    }
    for (Round = 0; Round < 6; Round++)
    {
        for (Device = 0; Device < 2; Device++)
        {
            if (Round == 0)
                Add(&Spaces[Device], TESTGPU_CMD_FILL, Address[Device][0], 0, LARGE, 0x66000000 + Device);
            else
                Add(&Spaces[Device], TESTGPU_CMD_COPY, Address[Device][Round & 1], Address[Device][!(Round & 1)], LARGE, 0);
            Queue(&Spaces[Device]);
        }
        for (Device = 0; Device < 2; Device++)
        {
            Status = WaitForFence(&Spaces[Device].Client, Spaces[Device].Fence, Spaces[Device].Submitted);
            ok(Status == STATUS_SUCCESS, "Round %lu, device %lu: waiting failed: %08lx\n", Round, Device, Status);
            ok(DeviceState(&Spaces[Device].Client) == D3DKMT_DEVICEEXECUTION_ACTIVE, "Round %lu: device %lu is in state %d\n",
               Round, Device, DeviceState(&Spaces[Device].Client));
        }
    }
    for (Device = 0; Device < 2; Device++)
    {
        for (Index = 0; Index < 2; Index++)
            CheckAll(&Spaces[Device], Memory[Device][Index], 0x66000000 + Device, Device ? "the second device" : "the first device");
    }
    for (Device = 2; Device-- > 0;)
    {
        for (Index = 0; Index < 2; Index++)
            Release(&Spaces[Device], Memory[Device][Index]);
        DestroySpace(&Spaces[Device]);
    }
}

/* The first job of the low priority never finishes by itself, so the other context's completes only if it is preempted */
static void test_preempted_space(const GPU *Gpu)
{
    enum { Jobs = 4 };
    D3DKMT_SETCONTEXTSCHEDULINGPRIORITY Priority = {0};
    D3DGPU_VIRTUAL_ADDRESS Address[2];
    D3DKMT_HANDLE Memory[2];
    VIRTUAL_CLIENT Spaces[2];
    ULONG Index, Preemptions, Resets, Submissions = 0, Again = 0;
    NTSTATUS Status;
    LONG64 First;
    CALLS Calls;

    if (!CreateSpace(&Spaces[0], Gpu, 0))
        return;
    if (!CreateSpace(&Spaces[1], Gpu, 0))
    {
        DestroySpace(&Spaces[0]);
        return;
    }
    Priority.hContext = Spaces[1].Client.Context;
    Priority.Priority = 5;
    Status = D3DKMTSetContextSchedulingPriority(&Priority);
    ok(Status == STATUS_SUCCESS, "D3DKMTSetContextSchedulingPriority failed: %08lx\n", Status);
    for (Index = 0; Index < 2; Index++)
    {
        Memory[Index] = ResidentMemory(&Spaces[Index].Client, SIZE);
        Address[Index] = MapWritable(&Spaces[Index].Client, Memory[Index], 0, PAGES);
    }
    First = GpuMark(Gpu);
    for (Index = 0; Index < Jobs; Index++)
    {
        D3DGPU_VIRTUAL_ADDRESS Start = Spaces[0].CommandAddress;
        TESTGPU_COMMAND *Commands = Spaces[0].Commands;

        Spaces[0].CommandAddress += Index * 2 * sizeof(TESTGPU_COMMAND);
        Spaces[0].Commands += Index * 2;
        if (Index == 0)
            Add(&Spaces[0], TESTGPU_CMD_GATE, 0, 0, 0, 0);
        Add(&Spaces[0], TESTGPU_CMD_FILL, Address[0] + Index * PAGE, 0, PAGE, 0x70300001 + Index);
        Queue(&Spaces[0]);
        Spaces[0].CommandAddress = Start;
        Spaces[0].Commands = Commands;
    }
    WaitForCall(Gpu, &Calls, First, TestGpuSubmitCommandVirtual, 0);
    FreeCalls(&Calls);
    Add(&Spaces[1], TESTGPU_CMD_FILL, Address[1], 0, PAGE, 0x71640001);
    RunGood(&Spaces[1], "the high priority");
    CheckWords(&Spaces[1], Memory[1], 0, 0x71640001, 0x71640001, "the high priority");
    Calls = GpuCalls(Gpu, First);
    Preemptions = CountCalls(&Calls, TestGpuPreemptCommand);
    ok(*Spaces[0].FenceValue == 0, "The low priority finished %I64u jobs first\n", *Spaces[0].FenceValue);
    FreeCalls(&Calls);
    GpuWrite(Gpu, TESTGPU_ENGINE(0, TESTGPU_ENGINE_OPEN_GATE), 1);
    Status = WaitForFence(&Spaces[0].Client, Spaces[0].Fence, Spaces[0].Submitted);
    ok(Status == STATUS_SUCCESS, "Waiting for the low priority failed: %08lx\n", Status);
    for (Index = 0; Index < Jobs; Index++)
        CheckWords(&Spaces[0], Memory[0], Index, 0x70300001 + Index, 0x70300001 + Index, "the low priority");
    ok(DeviceState(&Spaces[0].Client) == D3DKMT_DEVICEEXECUTION_ACTIVE, "The device is in state %d\n", DeviceState(&Spaces[0].Client));
    Calls = GpuCalls(Gpu, First);
    Resets = CountCalls(&Calls, TestGpuResetFromTimeout) + CountCalls(&Calls, TestGpuResetEngine);
    for (Index = 0; Index < Calls.Count; Index++)
    {
        if (Calls.Records[Index].Ddi != TestGpuSubmitCommandVirtual || Calls.Records[Index].Arguments[0] != 0)
            continue;
        Submissions++;
        Again += Calls.Records[Index].Arguments[2] == SUBMIT_AGAIN;
    }
    ok(Preemptions == 1, "%lu preemptions were requested\n", Preemptions);
    ok(Resets == 0, "The engine was reset\n");
    ok(Again >= 1, "No job was submitted again\n");
    ok(Submissions == Jobs + 1 + Again, "%lu submissions, %lu of them again\n", Submissions, Again);
    CheckCalls(&Calls);
    PrintCalls(&Calls);
    FreeCalls(&Calls);
    for (Index = 2; Index-- > 0;)
    {
        Release(&Spaces[Index], Memory[Index]);
        DestroySpace(&Spaces[Index]);
    }
}

static BOOL OpenSpaces(GPU *Gpu)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    if (!GpuOpen(Gpu))
    {
        skip("The test GPU has no adapter\n");
        return FALSE;
    }
    if (Gpu->DriverVersion >= KMT_DRIVERVERSION_WDDM_2_0)
        return TRUE;
    skip("The driver has no page tables\n");
    GpuClose(Gpu);
    return FALSE;
}

START_TEST(virtual)
{
    GPU Gpu;
    ULONG Node;

    if (!OpenSpaces(&Gpu))
        return;
    for (Node = 0; Node < TESTGPU_ENGINES; Node++)
        test_mappings(&Gpu, Node);
    if (!SchedulesInHardware(&Gpu))
        test_fence(&Gpu);
    test_eviction(&Gpu);
    test_two_devices(&Gpu);
    test_swapped_devices(&Gpu, 0);
    test_swapped_devices(&Gpu, 2);
    GpuClose(&Gpu);
}

START_TEST(yields)
{
    GPU Gpu;

    if (!OpenSpaces(&Gpu))
        return;
    test_preempted_space(&Gpu);
    GpuClose(&Gpu);
}

typedef enum _ACCESS_CASE
{
    AccessUnmapped,
    AccessFreed,
    AccessReadOnly,
    AccessBeyond
} ACCESS_CASE;

static void CheckFault(const VIRTUAL_CLIENT *Space, D3DGPU_VIRTUAL_ADDRESS Address, UINT Flags, const char *What)
{
    D3DKMT_GETDEVICESTATE State = {0};
    D3DKMT_SUBMITCOMMANDTOHWQUEUE Hardware = {0};
    D3DKMT_SUBMITCOMMAND Software = {0};
    NTSTATUS Status;

    State.hDevice = Space->Client.Device;
    State.StateType = D3DKMT_DEVICESTATE_PAGE_FAULT;
    Status = D3DKMTGetDeviceState(&State);
    ok(Status == STATUS_SUCCESS, "%s: asking for the fault: %08lx\n", What, Status);
    ok(State.PageFaultState.FaultedVirtualAddress == Address, "%s: the fault is at %I64x, not %I64x\n", What,
       State.PageFaultState.FaultedVirtualAddress, Address);
    ok(State.PageFaultState.PageFaultFlags == Flags, "%s: the fault has flags %x\n", What, State.PageFaultState.PageFaultFlags);
    Hardware.hHwQueue = Space->HwQueue;
    Hardware.HwQueueProgressFenceId = Space->Submitted + 1;
    Hardware.CommandBuffer = Software.Commands = Space->CommandAddress;
    Hardware.CommandLength = Software.CommandLength = sizeof(*Space->Commands);
    Software.BroadcastContextCount = 1;
    Software.BroadcastContext[0] = Space->Client.Context;
    Status = Space->HwQueue ? D3DKMTSubmitCommandToHwQueue(&Hardware) : D3DKMTSubmitCommand(&Software);
    ok(Status == STATUS_GRAPHICS_GPU_EXCEPTION_ON_DEVICE, "%s: submitting again: %08lx\n", What, Status);
    Hardware.CommandLength = Software.CommandLength = 0;
    Status = Space->HwQueue ? D3DKMTSubmitCommandToHwQueue(&Hardware) : D3DKMTSubmitCommand(&Software);
    ok(Status == (Space->HwQueue ? STATUS_GRAPHICS_GPU_EXCEPTION_ON_DEVICE : STATUS_SUCCESS), "%s: submitting nothing: %08lx\n", What, Status);
}

/* A device whose commands use an address they may not is lost, the others go on */
static void test_page_fault(const GPU *Gpu, ACCESS_CASE Case, const char *What)
{
    D3DDDIGPUVIRTUALADDRESS_PROTECTION_TYPE Protection = {0};
    D3DGPU_VIRTUAL_ADDRESS Address = 0, Target;
    VIRTUAL_CLIENT Victim, Witness;
    D3DKMT_HANDLE Memory, Other;
    NTSTATUS Status;
    LONG64 First;
    CALLS Calls;

    if (!CreateSpace(&Witness, Gpu, 0))
        return;
    if (!CreateSpace(&Victim, Gpu, 0))
    {
        DestroySpace(&Witness);
        return;
    }
    Memory = ResidentMemory(&Victim.Client, SIZE);
    Protection.Write = Case != AccessReadOnly;
    Status = Map(&Victim.Client, Memory, 0, PAGES, Protection.Value, &Address);
    ok(Status == STATUS_SUCCESS, "%s: mapping failed: %08lx\n", What, Status);
    Target = Address;
    if (Case == AccessUnmapped)
        Target = 0x4000000000;
    if (Case == AccessBeyond)
        Target = Address + 0x4000000;
    if (Case == AccessFreed)
    {
        Add(&Victim, TESTGPU_CMD_FILL, Address, 0, SIZE, 0x66000000);
        RunGood(&Victim, "before the range is freed");
        Status = FreeRange(&Victim.Client, Address, SIZE);
        ok(Status == STATUS_SUCCESS, "D3DKMTFreeGpuVirtualAddress failed: %08lx\n", Status);
    }
    First = GpuMark(Gpu);
    Add(&Victim, TESTGPU_CMD_FILL, Target, 0, 4, 0x66000001);
    Status = Run(&Victim);
    ok(Status == STATUS_SUCCESS, "%s: the wait returned %08lx\n", What, Status);
    ok(*Victim.FenceValue == ~0ull, "%s: the fence of the lost device is at %I64x\n", What, *Victim.FenceValue);
    ok(DeviceState(&Victim.Client) == D3DKMT_DEVICEEXECUTION_ERROR_DMAPAGEFAULT, "%s: the device is in state %d\n", What, DeviceState(&Victim.Client));
    CheckFault(&Victim, Target, Case == AccessReadOnly ? DXGK_PAGE_FAULT_WRITE : 0, What);
    Calls = GpuCalls(Gpu, First);
    ok(CountCalls(&Calls, TestGpuNotifyPageFaulted) == 1, "%s: %lu page faults\n", What, CountCalls(&Calls, TestGpuNotifyPageFaulted));
    if (CountCalls(&Calls, TestGpuNotifyPageFaulted) != 1)
        PrintCalls(&Calls);
    FreeCalls(&Calls);

    Other = ResidentMemory(&Witness.Client, SIZE);
    Address = MapWritable(&Witness.Client, Other, 0, PAGES);
    Add(&Witness, TESTGPU_CMD_FILL, Address, 0, SIZE, 0x66000002);
    RunGood(&Witness, "the other device after the fault");
    CheckWords(&Witness, Other, 0, 0x66000002, 0x66000002, "the other device after the fault");
    Release(&Witness, Other);
    DestroyMemory(&Victim.Client, Memory);
    DestroySpace(&Victim);
    DestroySpace(&Witness);
}

START_TEST(pagefault)
{
    GPU Gpu;

    if (!OpenSpaces(&Gpu))
        return;
    test_page_fault(&Gpu, AccessUnmapped, "an address nothing was mapped at");
    test_page_fault(&Gpu, AccessBeyond, "an address behind a mapping");
    test_page_fault(&Gpu, AccessFreed, "an address that was freed");
    test_page_fault(&Gpu, AccessReadOnly, "a write to a read-only mapping");
    GpuClose(&Gpu);
}

static NTSTATUS SignalFromQueue(D3DKMT_HANDLE Queue, D3DKMT_HANDLE Fence, UINT64 Value)
{
    D3DKMT_SUBMITSIGNALSYNCOBJECTSTOHWQUEUE Args = {0};

    Args.BroadcastHwQueueCount = 1;
    Args.BroadcastHwQueueArray = &Queue;
    Args.ObjectCount = 1;
    Args.ObjectHandleArray = &Fence;
    Args.FenceValueArray = &Value;
    return D3DKMTSubmitSignalSyncObjectsToHwQueue(&Args);
}

static NTSTATUS WaitInQueue(D3DKMT_HANDLE Queue, D3DKMT_HANDLE Fence, UINT64 Value)
{
    D3DKMT_SUBMITWAITFORSYNCOBJECTSTOHWQUEUE Args = {0};

    Args.hHwQueue = Queue;
    Args.ObjectCount = 1;
    Args.ObjectHandleArray = &Fence;
    Args.FenceValueArray = &Value;
    return D3DKMTSubmitWaitForSyncObjectsToHwQueue(&Args);
}

static NTSTATUS SignalFromCpu(CLIENT *Client, D3DKMT_HANDLE Fence, UINT64 Value)
{
    D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMCPU Args = {0};

    Args.hDevice = Client->Device;
    Args.ObjectCount = 1;
    Args.ObjectHandleArray = &Fence;
    Args.FenceValueArray = &Value;
    return D3DKMTSignalSynchronizationObjectFromCpu(&Args);
}

static D3DKMT_HANDLE CreateFence(CLIENT *Client, volatile UINT64 **Value)
{
    D3DKMT_CREATESYNCHRONIZATIONOBJECT2 Args = {0};
    NTSTATUS Status;

    Args.hDevice = Client->Device;
    Args.Info.Type = D3DDDI_MONITORED_FENCE;
    Args.Info.MonitoredFence.EngineAffinity = 1;
    Status = D3DKMTCreateSynchronizationObject2(&Args);
    ok(Status == STATUS_SUCCESS, "D3DKMTCreateSynchronizationObject2 failed: %08lx\n", Status);
    *Value = Args.Info.MonitoredFence.FenceValueCPUVirtualAddress;
    return Args.hSyncObject;
}

static NTSTATUS DestroyFence(D3DKMT_HANDLE Fence)
{
    D3DKMT_DESTROYSYNCHRONIZATIONOBJECT Args = {Fence};

    return D3DKMTDestroySynchronizationObject(&Args);
}

static NTSTATUS DestroyHwQueue(D3DKMT_HANDLE Queue)
{
    D3DKMT_DESTROYHWQUEUE Args = {Queue};

    return D3DKMTDestroyHwQueue(&Args);
}

/* The Nth submission to one of the hardware queues that belong to applications */
static const TESTGPU_TRACE_RECORD *UserSubmission(const CALLS *Calls, ULONG Nth)
{
    ULONG Index;

    for (Index = 0; Index < Calls->Count; Index++)
    {
        const TESTGPU_TRACE_RECORD *Record = &Calls->Records[Index];

        if (Record->Ddi == TestGpuSubmitCommandToHwQueue && !(Record->Arguments[3] & 1) && Nth-- == 0)
            return Record;
    }
    return NULL;
}

static void CheckBand(const TESTGPU_TRACE_RECORD *Record, ULONG64 Context, ULONG Band, const char *What)
{
    ok(Record != NULL, "%s: the driver was not told\n", What);
    if (!Record)
        return;
    ok(Record->Irql == 0, "%s: the driver was told at IRQL %lu\n", What, Record->Irql);
    ok(Record->Arguments[0] == Context, "%s: context %I64x, not %I64x\n", What, Record->Arguments[0], Context);
    ok(Record->Arguments[1] == Band, "%s: band %I64u, not %lu\n", What, Record->Arguments[1], Band);
    ok(Record->Arguments[2] == 0 && Record->Arguments[3] == 0, "%s: levels %I64d and %I64d\n", What, Record->Arguments[2],
       Record->Arguments[3]);
    ok(Record->Arguments[4] == 20000 && Record->Arguments[5] == 10000 && Record->Arguments[6] == 0,
       "%s: quantum %I64u and grace periods %I64u and %I64u\n", What, Record->Arguments[4], Record->Arguments[5],
       Record->Arguments[6]);
}

/* Memory is mapped through a queue of the graphics kernel, whose fence the driver writes at the end of the commands */
static void test_paging_queue(const CALLS *Calls)
{
    const TESTGPU_TRACE_RECORD *Signal = FindCall(Calls, TestGpuSignalMonitoredFence, 0);
    const TESTGPU_TRACE_RECORD *Submission = FindCall(Calls, TestGpuSubmitCommandToHwQueue, 0);

    ok(Signal != NULL && Submission != NULL, "Nothing was mapped\n");
    if (!Signal || !Submission)
        return;
    ok(Signal->Number < Submission->Number, "The paging fence is signalled after its submission\n");
    ok(Signal->Irql == 0 && Submission->Irql == 2, "Signalled at IRQL %lu, submitted at %lu\n", Signal->Irql, Submission->Irql);
    ok(Signal->Arguments[1] == 0, "Signalled as type %I64u\n", Signal->Arguments[1]);
    ok(Signal->Arguments[4] != 0, "Signalled address 0\n");
    ok(Signal->Arguments[5] == Submission->Arguments[2], "Signalled %I64x, submitted %I64x\n", Signal->Arguments[5],
       Submission->Arguments[2]);
    ok(Signal->Arguments[6] == Submission->Arguments[0], "Signalled for queue %I64x, submitted to %I64x\n", Signal->Arguments[6],
       Submission->Arguments[0]);
    ok(Submission->Arguments[1] == 1, "Submitted to engine %I64u\n", Submission->Arguments[1]);
    ok(Submission->Arguments[3] == 1, "Submitted with flags %I64x\n", Submission->Arguments[3]);
}

/* A context without hardware queues does not exist next to hardware scheduling */
static void test_old_contexts(const GPU *Gpu, D3DKMT_HANDLE Device)
{
    D3DKMT_CREATECONTEXTVIRTUAL Virtual = {0};
    D3DKMT_CREATECONTEXT Legacy = {0};
    LONG64 First = GpuMark(Gpu);
    NTSTATUS Status;
    CALLS Calls;

    Virtual.hDevice = Legacy.hDevice = Device;
    Virtual.EngineAffinity = Legacy.EngineAffinity = 1;
    Status = D3DKMTCreateContextVirtual(&Virtual);
    ok(Status == STATUS_UNSUCCESSFUL, "D3DKMTCreateContextVirtual without hardware queues: %08lx\n", Status);
    Status = D3DKMTCreateContext(&Legacy);
    ok(Status == STATUS_UNSUCCESSFUL, "D3DKMTCreateContext: %08lx\n", Status);
    Calls = GpuCalls(Gpu, First);
    ok(CountCalls(&Calls, TestGpuCreateContext) == 0, "The driver was asked for a context\n");
    FreeCalls(&Calls);
}

/* Returns the driver's handles of the space's context and queue */
static void test_new_queue(const GPU *Gpu, VIRTUAL_CLIENT *Space, LONG64 First, ULONG64 *Context, ULONG64 *Queue)
{
    const TESTGPU_TRACE_RECORD *Created, *Band, *HwQueue, *Submission, *Root;
    CALLS Calls = GpuCalls(Gpu, First);

    test_paging_queue(&Calls);
    Created = FindCall(&Calls, TestGpuCreateContext, 0);
    Band = FindCall(&Calls, TestGpuSetContextSchedulingProperties, 0);
    HwQueue = FindCall(&Calls, TestGpuCreateHwQueue, 0);
    ok(Created && Created->Arguments[2] == 0x14, "The context has flags %I64x\n", Created ? Created->Arguments[2] : 0);
    *Context = HwQueue ? HwQueue->Arguments[0] : 0;
    ok(HwQueue != NULL, "The driver was not asked for a queue\n");
    CheckBand(Band, *Context, 1, "new context");
    ok(CountCalls(&Calls, TestGpuSetContextSchedulingProperties) == 1, "The band was set %lu times\n",
       CountCalls(&Calls, TestGpuSetContextSchedulingProperties));
    if (Created && Band && HwQueue)
    {
        ok(Created->Number < Band->Number && Band->Number < HwQueue->Number, "The calls came in the order %I64d %I64d %I64d\n",
           Created->Number, Band->Number, HwQueue->Number);
        ok(HwQueue->Irql == 0, "The queue was created at IRQL %lu\n", HwQueue->Irql);
        ok(HwQueue->Arguments[2] == 0 && HwQueue->Arguments[3] == 0, "The queue has flags %I64x and %I64u bytes of private data\n",
           HwQueue->Arguments[2], HwQueue->Arguments[3]);
        ok(HwQueue->Arguments[4] == Space->Fence, "The driver got fence %I64x, not %x\n", HwQueue->Arguments[4], Space->Fence);
        ok(HwQueue->Arguments[5] != 0, "The driver got no address for the CPU\n");
        ok(HwQueue->Arguments[6] == Space->FenceAddress, "The driver got address %I64x, not %I64x\n", HwQueue->Arguments[6],
           Space->FenceAddress);
    }
    ok(FindCall(&Calls, TestGpuSetRootPageTable, 0) == NULL, "The page table was set before the first submission\n");
    FreeCalls(&Calls);
    ok(*Space->FenceValue == 0, "The queue starts at %I64u\n", *Space->FenceValue);

    First = GpuMark(Gpu);
    RunGood(Space, "first submission");
    Calls = GpuCalls(Gpu, First);
    Submission = UserSubmission(&Calls, 0);
    Root = FindCall(&Calls, TestGpuSetRootPageTable, 0);
    *Queue = Submission ? Submission->Arguments[0] : 0;
    ok(Submission != NULL, "Nothing was submitted\n");
    ok(Root && Root->Arguments[0] == *Context, "The page table was set for %I64x\n", Root ? Root->Arguments[0] : 0);
    if (Submission && Root)
    {
        ok(Root->Number < Submission->Number, "The page table was set after the submission\n");
        ok(Submission->Irql == 2, "Submitted at IRQL %lu\n", Submission->Irql);
        ok(Submission->Thread != GetCurrentThreadId(), "Submitted by the application's thread\n");
        ok(Submission->Arguments[2] == 1, "Submitted with progress %I64u\n", Submission->Arguments[2]);
        ok(Submission->Arguments[3] == 0, "Submitted with flags %I64x\n", Submission->Arguments[3]);
        ok(Submission->Arguments[5] == Space->CommandAddress, "Submitted address %I64x\n", Submission->Arguments[5]);
    }
    ok(CountCalls(&Calls, TestGpuSubmitCommand) + CountCalls(&Calls, TestGpuSubmitCommandVirtual) == 0,
       "The driver got a submission without a queue\n");
    FreeCalls(&Calls);

    First = GpuMark(Gpu);
    RunGood(Space, "second submission");
    Calls = GpuCalls(Gpu, First);
    ok(FindCall(&Calls, TestGpuSetRootPageTable, 0) == NULL, "The page table was set again\n");
    FreeCalls(&Calls);
}

static void test_queue_priority(const GPU *Gpu, VIRTUAL_CLIENT *Space, ULONG64 Context)
{
    D3DKMT_SETCONTEXTSCHEDULINGPRIORITY Priority = {Space->Client.Context};
    NTSTATUS Status;
    LONG64 First;
    CALLS Calls;

    for (Priority.Priority = -8; Priority.Priority <= 33; Priority.Priority++)
    {
        BOOL Good = Priority.Priority >= -7 && Priority.Priority <= 7;

        winetest_push_context("priority %d", Priority.Priority);
        First = GpuMark(Gpu);
        Status = D3DKMTSetContextSchedulingPriority(&Priority);
        ok(Status == (Good ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER), "Status %08lx\n", Status);
        Calls = GpuCalls(Gpu, First);
        ok(CountCalls(&Calls, TestGpuSetContextSchedulingProperties) == (Good ? 1 : 0), "The driver was told %lu times\n",
           CountCalls(&Calls, TestGpuSetContextSchedulingProperties));
        if (Good)
            CheckBand(FindCall(&Calls, TestGpuSetContextSchedulingProperties, 0), Context, Priority.Priority == -7 ? 0 : 1, "band");
        FreeCalls(&Calls);
        winetest_pop_context();
    }
}

static void test_queued_fences(const GPU *Gpu, VIRTUAL_CLIENT *Spaces, ULONG64 HwQueue)
{
    const TESTGPU_TRACE_RECORD *Submission;
    CLIENT *Client = &Spaces[0].Client;
    UINT64 Value = Spaces[0].Submitted;
    volatile UINT64 *Current;
    D3DKMT_HANDLE Fence;
    NTSTATUS Status;
    LONG64 First;
    CALLS Calls;

    Fence = CreateFence(Client, &Current);
    First = GpuMark(Gpu);
    Status = WaitInQueue(Spaces[0].HwQueue, Fence, 5);
    ok(Status == STATUS_SUCCESS, "D3DKMTSubmitWaitForSyncObjectsToHwQueue failed: %08lx\n", Status);
    Queue(&Spaces[0]);
    Status = SignalFromCpu(Client, Fence, 4);
    ok(Status == STATUS_SUCCESS, "Signalling 4 failed: %08lx\n", Status);
    RunGood(&Spaces[1], "other queue");
    Calls = GpuCalls(Gpu, First);
    Submission = UserSubmission(&Calls, 0);
    ok(Submission && Submission->Arguments[0] != HwQueue, "The submission did not wait\n");
    ok(UserSubmission(&Calls, 1) == NULL, "The waiting submission started\n");
    ok(*Spaces[0].FenceValue == Value, "The waiting queue reached %I64u\n", *Spaces[0].FenceValue);
    FreeCalls(&Calls);

    First = GpuMark(Gpu);
    Status = SignalFromCpu(Client, Fence, 5);
    ok(Status == STATUS_SUCCESS, "Signalling 5 failed: %08lx\n", Status);
    Status = SignalFromQueue(Spaces[0].HwQueue, Fence, 6);
    ok(Status == STATUS_SUCCESS, "D3DKMTSubmitSignalSyncObjectsToHwQueue failed: %08lx\n", Status);
    Status = WaitForFence(Client, Fence, 6);
    ok(Status == STATUS_SUCCESS, "Waiting for 6 failed: %08lx\n", Status);
    ok(*Current == 6, "The fence is at %I64u\n", *Current);
    ok(*Spaces[0].FenceValue == Value + 1, "The queue reached %I64u, not %I64u\n", *Spaces[0].FenceValue, Value + 1);
    Calls = GpuCalls(Gpu, First);
    Submission = UserSubmission(&Calls, 0);
    ok(Submission && Submission->Arguments[0] == HwQueue && Submission->Arguments[2] == Value + 1,
       "The released submission is missing\n");
    ok(UserSubmission(&Calls, 1) == NULL, "The signal is a submission\n");
    FreeCalls(&Calls);

    Status = WaitInQueue(Spaces[1].HwQueue, Fence, 1);
    ok(Status == STATUS_INVALID_PARAMETER, "Waiting for another device's fence: %08lx\n", Status);
    Status = DestroyFence(Fence);
    ok(Status == STATUS_SUCCESS, "D3DKMTDestroySynchronizationObject failed: %08lx\n", Status);
    Status = DestroyFence(Spaces[0].Fence);
    ok(Status == STATUS_ACCESS_DENIED, "Destroying the queue's fence: %08lx\n", Status);
}

static void test_bad_submissions(const GPU *Gpu, VIRTUAL_CLIENT *Space, ULONG64 Queue)
{
    const TESTGPU_TRACE_RECORD *Submission;
    D3DKMT_SUBMITCOMMANDTOHWQUEUE Args = {0};
    D3DKMT_SUBMITCOMMAND Old = {0};
    LONG64 First = GpuMark(Gpu);
    NTSTATUS Status;
    CALLS Calls;

    Status = D3DKMTSubmitCommandToHwQueue(&Args);
    ok(Status == STATUS_INVALID_PARAMETER, "No queue: %08lx\n", Status);
    Args.hHwQueue = Space->Client.Context;
    Status = D3DKMTSubmitCommandToHwQueue(&Args);
    ok(Status == STATUS_INVALID_PARAMETER, "A context for a queue: %08lx\n", Status);
    Old.Commands = Space->CommandAddress;
    Old.CommandLength = sizeof(TESTGPU_COMMAND);
    Old.BroadcastContextCount = 1;
    Old.BroadcastContext[0] = Space->Client.Context;
    Status = D3DKMTSubmitCommand(&Old);
    ok(Status == STATUS_INVALID_PARAMETER, "D3DKMTSubmitCommand: %08lx\n", Status);
    Calls = GpuCalls(Gpu, First);
    ok(UserSubmission(&Calls, 0) == NULL, "A bad submission was sent\n");
    FreeCalls(&Calls);

    /* Nothing in an empty submission signals the queue's fence, and an engine that does not reach its fence is reset */
    Status = SignalFromQueue(Space->HwQueue, Space->Fence, 100);
    ok(Status == STATUS_SUCCESS, "Signalling the queue's fence failed: %08lx\n", Status);
    Status = WaitForFence(&Space->Client, Space->Fence, 100);
    ok(Status == STATUS_SUCCESS, "Waiting for the queue's fence failed: %08lx\n", Status);
    ok(*Space->FenceValue == 100, "The queue's fence is at %I64u\n", *Space->FenceValue);
    First = GpuMark(Gpu);
    Args.hHwQueue = Space->HwQueue;
    Args.HwQueueProgressFenceId = Space->Submitted + 1;
    Status = D3DKMTSubmitCommandToHwQueue(&Args);
    ok(Status == STATUS_SUCCESS, "An empty submission failed: %08lx\n", Status);
    Submission = WaitForCall(Gpu, &Calls, First, TestGpuSubmitCommandToHwQueue, 0);
    ok(Submission->Arguments[0] == Queue && Submission->Arguments[2] == Space->Submitted + 1 && Submission->Arguments[4] == 0 &&
       Submission->Arguments[5] == 0, "The empty submission was sent as %I64x %I64u %I64u %I64x\n", Submission->Arguments[0],
       Submission->Arguments[2], Submission->Arguments[4], Submission->Arguments[5]);
    FreeCalls(&Calls);
}

static void test_queue_teardown(const GPU *Gpu, VIRTUAL_CLIENT *Space, ULONG64 Queue)
{
    const TESTGPU_TRACE_RECORD *Created, *HwQueue, *Context;
    D3DKMT_DESTROYCONTEXT Args = {Space->Client.Context};
    D3DKMT_CREATEHWQUEUE Second = {0};
    LONG64 First = GpuMark(Gpu);
    NTSTATUS Status;
    CALLS Calls;

    Status = D3DKMTCreateHwQueue(&Second);
    ok(Status == STATUS_INVALID_PARAMETER, "A queue without a context: %08lx\n", Status);
    Second.hHwContext = Space->Client.Context;
    Status = D3DKMTCreateHwQueue(&Second);
    ok(Status == STATUS_SUCCESS, "The second queue failed: %08lx\n", Status);
    ok(Second.hHwQueueProgressFence != Space->Fence, "Both queues have fence %x\n", Space->Fence);
    ok(Second.HwQueueProgressFenceGPUVirtualAddress != Space->FenceAddress, "Both fences are at %I64x\n", Space->FenceAddress);
    Status = DestroyHwQueue(Second.hHwQueue);
    ok(Status == STATUS_SUCCESS, "D3DKMTDestroyHwQueue failed: %08lx\n", Status);
    Status = DestroyHwQueue(Second.hHwQueue);
    ok(Status == STATUS_INVALID_PARAMETER, "Destroying the queue again: %08lx\n", Status);
    Calls = GpuCalls(Gpu, First);
    Created = FindCall(&Calls, TestGpuCreateHwQueue, 0);
    HwQueue = FindCall(&Calls, TestGpuDestroyHwQueue, 0);
    ok(Created && HwQueue && HwQueue->Arguments[0] != Queue, "The driver destroyed the wrong queue\n");
    FreeCalls(&Calls);

    First = GpuMark(Gpu);
    Status = D3DKMTDestroyContext(&Args);
    ok(Status == STATUS_SUCCESS, "D3DKMTDestroyContext failed: %08lx\n", Status);
    Calls = GpuCalls(Gpu, First);
    HwQueue = FindCall(&Calls, TestGpuDestroyHwQueue, 0);
    Context = FindCall(&Calls, TestGpuDestroyContext, 0);
    ok(HwQueue && HwQueue->Arguments[0] == Queue, "The context's queue was not destroyed\n");
    ok(HwQueue && Context && HwQueue->Number < Context->Number, "The context was destroyed before its queue\n");
    FreeCalls(&Calls);
    Status = DestroyHwQueue(Space->HwQueue);
    ok(Status == STATUS_INVALID_PARAMETER, "Destroying the context's queue: %08lx\n", Status);
    Space->Client.Context = 0;
    Space->HwQueue = 0;
    Space->Fence = 0;
}

START_TEST(hwqueue)
{
    ULONG64 Contexts[2], Queues[2];
    VIRTUAL_CLIENT Spaces[2];
    ULONG Index;
    LONG64 First;
    GPU Gpu;

    if (!OpenSpaces(&Gpu))
        return;
    if (!SchedulesInHardware(&Gpu))
    {
        skip("The engines are not scheduled in hardware\n");
        GpuClose(&Gpu);
        return;
    }
    for (Index = 0; Index < ARRAYSIZE(Spaces); Index++)
    {
        First = GpuMark(&Gpu);
        if (!CreateSpace(&Spaces[Index], &Gpu, 0))
            return;
        test_new_queue(&Gpu, &Spaces[Index], First, &Contexts[Index], &Queues[Index]);
    }
    test_old_contexts(&Gpu, Spaces[0].Client.Device);
    test_queue_priority(&Gpu, &Spaces[1], Contexts[1]);
    test_queued_fences(&Gpu, Spaces, Queues[0]);
    test_bad_submissions(&Gpu, &Spaces[0], Queues[0]);
    test_queue_teardown(&Gpu, &Spaces[0], Queues[0]);
    DestroySpace(&Spaces[0]);
    DestroySpace(&Spaces[1]);
    GpuClose(&Gpu);
}

/* Windows 11 knows the feature and that the driver has it, but does not enable it */
START_TEST(nativefence)
{
    NTSTATUS (APIENTRY *Create)(D3DKMT_CREATENATIVEFENCE *);
    D3DKMT_ISFEATUREENABLED Enabled = {0};
    D3DKMT_QUERYADAPTERINFO Query = {0};
    ULONG Caps = ~0u, Type;
    VIRTUAL_CLIENT Space;
    NTSTATUS Status;
    LONG64 First;
    CALLS Calls;
    GPU Gpu;

    if (!OpenSpaces(&Gpu))
        return;
    Query.hAdapter = Gpu.Adapter;
    Query.Type = KMTQAITYPE_WDDM_3_1_CAPS;
    Query.pPrivateDriverData = &Caps;
    Query.PrivateDriverDataSize = sizeof(Caps);
    Status = D3DKMTQueryAdapterInfo(&Query);
    ok(Status == STATUS_SUCCESS, "Asking for the WDDM 3.1 limits failed: %08lx\n", Status);
    ok(Caps == 0, "The WDDM 3.1 limits are %lx\n", Caps);
    Enabled.hAdapter = Gpu.Adapter;
    Enabled.FeatureId = DXGK_FEATURE_NATIVE_FENCE;
    Status = D3DKMTIsFeatureEnabled(&Enabled);
    ok(Status == STATUS_SUCCESS, "Asking for native fences failed: %08lx\n", Status);
    ok(Enabled.Result.Version == 0, "Native fences have version %u\n", Enabled.Result.Version);
    ok((Enabled.Result.Value & 0xf) == 0xe, "Native fences are in state %x\n", Enabled.Result.Value);

    Create = (void *)GetProcAddress(GetModuleHandleA("gdi32"), "D3DKMTCreateNativeFence");
    ok(Create != NULL, "There is no D3DKMTCreateNativeFence\n");
    if (Create && CreateSpace(&Space, &Gpu, 0))
    {
        First = GpuMark(&Gpu);
        for (Type = 0; Type < 3; Type++)
        {
            D3DKMT_CREATENATIVEFENCE Args = {0};

            Args.hDevice = Space.Client.Device;
            Args.PrivateDriverData[0] = 0x40;
            Args.Info.InitialFenceValue = 2;
            Args.Info.Type = Type;
            Status = Create(&Args);
            ok(Status == STATUS_INVALID_PARAMETER, "Creating a native fence of type %lu: %08lx\n", Type, Status);
            ok(Args.hSyncObject == 0, "Type %lu: the fence is %x\n", Type, Args.hSyncObject);
            ok(Args.PrivateDriverData[0] == 0x40, "Type %lu: the driver's data became %x\n", Type, Args.PrivateDriverData[0]);
        }
        Calls = GpuCalls(&Gpu, First);
        ok(CountCalls(&Calls, TestGpuCreateNativeFence) == 0, "The driver was asked for a native fence\n");
        FreeCalls(&Calls);
        DestroySpace(&Space);
    }
    GpuClose(&Gpu);
}

static ULONG OnlyCall(const CALLS *Calls, TESTGPU_DDI Ddi)
{
    ULONG Count = CountCalls(Calls, Ddi);

    ok(Count == 1, "There were %lu calls of %s\n", Count, DdiName(Ddi));
    return Count ? (ULONG)(FindCall(Calls, Ddi, 0) - Calls->Records) : Calls->Count;
}

START_TEST(hwhang)
{
    static const TESTGPU_DDI Unused[] = {TestGpuPreemptCommand, TestGpuResetEngine, TestGpuResetFromTimeout, TestGpuRestartFromTimeout};
    ULONG Collect, Reset, Invalidate, Resume, Index;
    D3DKMT_SUBMITCOMMANDTOHWQUEUE Again = {0};
    VIRTUAL_CLIENT Guilty, Other, New;
    LONG Faults = winetest_get_failures();
    D3DKMT_HANDLE Memory;
    LONG64 First;
    NTSTATUS Status;
    CALLS Calls;
    GPU Gpu;

    if (!OpenSpaces(&Gpu) || !CreateSpace(&Guilty, &Gpu, 0) || !CreateSpace(&Other, &Gpu, 0))
        return;
    Memory = ResidentMemory(&Other.Client, PAGE);
    First = GpuMark(&Gpu);
    GpuWrite(&Gpu, TESTGPU_ENGINE(0, TESTGPU_ENGINE_HANG), 1);
    QueueToHardware(&Guilty);
    Add(&Other, TESTGPU_CMD_FILL, MapWritable(&Other.Client, Memory, 0, 1), 0, PAGE, 0x77);
    RunGood(&Other, "Behind the hung work");
    Status = WaitForFence(&Guilty.Client, Guilty.Fence, Guilty.Submitted);
    ok(Status == STATUS_SUCCESS, "Waiting for the hung work failed: %08lx\n", Status);
    ok(*Guilty.FenceValue == ~(UINT64)0, "The fence of the hung queue is %I64x\n", *Guilty.FenceValue);
    ok(*Other.FenceValue == Other.Submitted, "The fence of the other queue is %I64x\n", *Other.FenceValue);
    ok(DeviceState(&Guilty.Client) == D3DKMT_DEVICEEXECUTION_HUNG, "The hung device is in state %d\n", DeviceState(&Guilty.Client));

    Calls = GpuCalls(&Gpu, First);
    Collect = OnlyCall(&Calls, TestGpuCollectDbgInfo);
    Reset = OnlyCall(&Calls, TestGpuResetHwEngine);
    Invalidate = OnlyCall(&Calls, TestGpuInvalidateHwContext);
    Resume = OnlyCall(&Calls, TestGpuResumeHwEngine);
    ok(Collect < Reset && Reset < Invalidate && Invalidate < Resume, "The order was %lu %lu %lu %lu\n", Collect, Reset, Invalidate, Resume);
    if (Collect < Calls.Count)
        ok(Calls.Records[Collect].Arguments[0] == 0x141, "The reason was %I64x\n", Calls.Records[Collect].Arguments[0]);
    if (Invalidate < Calls.Count)
        ok(Calls.Records[Invalidate].Status == STATUS_SUCCESS, "The context was refused: %08lx\n", Calls.Records[Invalidate].Status);
    for (Index = 0; Index < ARRAYSIZE(Unused); Index++)
        ok(CountCalls(&Calls, Unused[Index]) == 0, "%s was called\n", DdiName(Unused[Index]));
    if (winetest_get_failures() != Faults)
        PrintCalls(&Calls);
    FreeCalls(&Calls);

    Again.hHwQueue = Guilty.HwQueue;
    Again.HwQueueProgressFenceId = ++Guilty.Submitted;
    Status = D3DKMTSubmitCommandToHwQueue(&Again);
    ok(Status == STATUS_GRAPHICS_GPU_EXCEPTION_ON_DEVICE, "Submitting to the hung queue: %08lx\n", Status);
    RunGood(&Other, "After the reset");
    if (CreateSpace(&New, &Gpu, 0))
    {
        RunGood(&New, "In a new device");
        DestroySpace(&New);
    }
    DestroySpace(&Guilty);
    RunGood(&Other, "Without the hung device");
    DestroySpace(&Other);
    GpuClose(&Gpu);
}
