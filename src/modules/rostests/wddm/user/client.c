/*
 * PROJECT:     LiberNT WDDM tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     A rendering client of the test GPU: device, context, allocations and command submission
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "gpu.h"

BOOL SchedulesInHardware(const GPU *Gpu)
{
    D3DKMT_WDDM_2_7_CAPS Caps = {0};
    D3DKMT_QUERYADAPTERINFO Query = {Gpu->Adapter, KMTQAITYPE_WDDM_2_7_CAPS, &Caps, sizeof(Caps)};

    return NT_SUCCESS(D3DKMTQueryAdapterInfo(&Query)) && Caps.HwSchEnabled;
}

#define HW_PAGE 0x1000
#define HW_SLOTS 16
#define HW_COMMANDS (HW_PAGE / sizeof(TESTGPU_COMMAND) - 1)
#define HW_ALLOCATIONS 64

typedef struct _HW_CLIENT
{
    struct
    {
        D3DKMT_HANDLE Allocation;
        ULONG Size;
        D3DGPU_VIRTUAL_ADDRESS Address;
    } Memory[HW_ALLOCATIONS];
    /* One page of commands for each submission that can be in flight */
    D3DKMT_HANDLE CommandMemory;
    D3DGPU_VIRTUAL_ADDRESS CommandAddress;
    BYTE *CommandPages;
    D3DKMT_HANDLE Fence;
    const volatile UINT64 *FenceValue;
    D3DGPU_VIRTUAL_ADDRESS FenceAddress;
    UINT64 Submitted;
    TESTGPU_USER_COMMAND Commands[HW_COMMANDS];
    D3DDDI_ALLOCATIONLIST Allocations[HW_ALLOCATIONS];
} HW_CLIENT;

static NTSTATUS WaitForValue(CLIENT *Client, D3DKMT_HANDLE Fence, UINT64 Value)
{
    D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU Wait = {0};

    Wait.hDevice = Client->Device;
    Wait.ObjectCount = 1;
    Wait.ObjectHandleArray = &Fence;
    Wait.FenceValueArray = &Value;
    return D3DKMTWaitForSynchronizationObjectFromCpu(&Wait);
}

static void NoteMemory(CLIENT *Client, D3DKMT_HANDLE Old, D3DKMT_HANDLE New, ULONG Size)
{
    ULONG Index;

    for (Index = 0; Client->Hardware && Index < HW_ALLOCATIONS; Index++)
    {
        if (Client->Hardware->Memory[Index].Allocation == Old)
        {
            Client->Hardware->Memory[Index].Allocation = New;
            Client->Hardware->Memory[Index].Size = Size;
            Client->Hardware->Memory[Index].Address = 0;
            return;
        }
    }
    ok(!Client->Hardware || Old != 0, "The client has more than %u allocations\n", HW_ALLOCATIONS);
}

static D3DGPU_VIRTUAL_ADDRESS AddressOf(CLIENT *Client, D3DKMT_HANDLE Allocation)
{
    D3DDDI_MAPGPUVIRTUALADDRESS Args = {0};
    NTSTATUS Status;
    ULONG Index;

    for (Index = 0; Index < HW_ALLOCATIONS && Client->Hardware->Memory[Index].Allocation != Allocation; Index++)
        ;
    if (Index == HW_ALLOCATIONS)
    {
        ok(FALSE, "Allocation %x is not of this client\n", Allocation);
        return 0;
    }
    if (Client->Hardware->Memory[Index].Address)
        return Client->Hardware->Memory[Index].Address;
    Args.hPagingQueue = Client->PagingQueue;
    Args.hAllocation = Allocation;
    Args.SizeInPages = (Client->Hardware->Memory[Index].Size + HW_PAGE - 1) / HW_PAGE;
    Args.Protection.Write = 1;
    Status = D3DKMTMapGpuVirtualAddress(&Args);
    if (Status == STATUS_PENDING)
        Status = WaitForValue(Client, Client->PagingFence, Args.PagingFenceValue);
    ok(Status == STATUS_SUCCESS, "D3DKMTMapGpuVirtualAddress failed: %08lx\n", Status);
    Client->Hardware->Memory[Index].Address = Args.VirtualAddress;
    return Args.VirtualAddress;
}

static BOOL CreateHwClient(CLIENT *Client, ULONG Node)
{
    D3DKMT_CREATECONTEXTVIRTUAL Context = {0};
    D3DKMT_CREATEHWQUEUE Queue = {0};
    D3DKMT_LOCK2 Lock = {0};
    HW_CLIENT *Hardware;
    NTSTATUS Status;

    Context.hDevice = Client->Device;
    Context.NodeOrdinal = Node;
    Context.EngineAffinity = 1;
    Context.ClientHint = D3DKMT_CLIENTHINT_DX11;
    Context.Flags.HwQueueSupported = 1;
    Status = D3DKMTCreateContextVirtual(&Context);
    ok(Status == STATUS_SUCCESS, "D3DKMTCreateContextVirtual failed: %08lx\n", Status);
    if (Status != STATUS_SUCCESS)
        return FALSE;
    Client->Context = Queue.hHwContext = Context.hContext;
    Status = D3DKMTCreateHwQueue(&Queue);
    ok(Status == STATUS_SUCCESS, "D3DKMTCreateHwQueue failed: %08lx\n", Status);
    if (Status != STATUS_SUCCESS)
        return FALSE;
    Hardware = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*Hardware));
    if (!Hardware)
        return FALSE;
    Client->HwQueue = Queue.hHwQueue;
    Client->Hardware = Hardware;
    Client->Commands = Hardware->Commands;
    Client->CommandSize = sizeof(Hardware->Commands);
    Client->Allocations = Hardware->Allocations;
    Client->AllocationSize = HW_ALLOCATIONS;
    Hardware->Fence = Queue.hHwQueueProgressFence;
    Hardware->FenceValue = Queue.HwQueueProgressFenceCPUVirtualAddress;
    Hardware->FenceAddress = Queue.HwQueueProgressFenceGPUVirtualAddress;
    Hardware->CommandMemory = CreateMemory(Client, HW_SLOTS * HW_PAGE);
    Status = MakeResident(Client, Hardware->CommandMemory);
    ok(Status == STATUS_SUCCESS, "D3DKMTMakeResident failed: %08lx\n", Status);
    Hardware->CommandAddress = AddressOf(Client, Hardware->CommandMemory);
    Lock.hDevice = Client->Device;
    Lock.hAllocation = Hardware->CommandMemory;
    Status = D3DKMTLock2(&Lock);
    ok(Status == STATUS_SUCCESS, "D3DKMTLock2 failed: %08lx\n", Status);
    Hardware->CommandPages = Lock.pData;
    return Hardware->CommandAddress && Status == STATUS_SUCCESS;
}

static NTSTATUS SubmitToQueue(CLIENT *Client)
{
    HW_CLIENT *Hardware = Client->Hardware;
    D3DKMT_SUBMITCOMMANDTOHWQUEUE Args = {0};
    UINT64 Value = ++Hardware->Submitted;
    ULONG Slot = Value % HW_SLOTS, Index;
    TESTGPU_COMMAND *Commands = (TESTGPU_COMMAND *)(Hardware->CommandPages + Slot * HW_PAGE);
    NTSTATUS Status = STATUS_SUCCESS;

    if (Value > HW_SLOTS)
        Status = WaitForValue(Client, Hardware->Fence, Value - HW_SLOTS);
    for (Index = 0; Index < Client->CommandCount; Index++)
    {
        const TESTGPU_USER_COMMAND *Source = &Client->Commands[Index];

        Commands[Index] = Source->Command;
        if (Source->TargetIndex != TESTGPU_NO_ALLOCATION)
            Commands[Index].Target += AddressOf(Client, Client->Allocations[Source->TargetIndex].hAllocation);
        if (Source->SourceIndex != TESTGPU_NO_ALLOCATION)
            Commands[Index].Source += AddressOf(Client, Client->Allocations[Source->SourceIndex].hAllocation);
    }
    ZeroMemory(&Commands[Index], sizeof(*Commands));
    Commands[Index].Operation = TESTGPU_CMD_WRITE;
    Commands[Index].Target = Hardware->FenceAddress;
    Commands[Index].Length = sizeof(ULONG);
    Commands[Index].Value = (ULONG)Value;
    MemoryBarrier();
    ZeroMemory(Hardware->Allocations, sizeof(Hardware->Allocations));
    Args.hHwQueue = Client->HwQueue;
    Args.HwQueueProgressFenceId = Value;
    Args.CommandBuffer = Hardware->CommandAddress + Slot * HW_PAGE;
    Args.CommandLength = (Client->CommandCount + 1) * sizeof(*Commands);
    Client->CommandCount = Client->AllocationCount = 0;
    return Status == STATUS_SUCCESS ? D3DKMTSubmitCommandToHwQueue(&Args) : Status;
}

BOOL CreateClient(CLIENT *Client, const GPU *Gpu, ULONG Node)
{
    D3DKMT_CREATEDEVICE Device = {0};
    D3DKMT_CREATEPAGINGQUEUE Queue = {0};
    D3DKMT_CREATECONTEXT Context = {0};
    NTSTATUS Status;

    ZeroMemory(Client, sizeof(*Client));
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
    ok(Status == (Gpu->DriverVersion < KMT_DRIVERVERSION_WDDM_2_0 ? STATUS_NOT_IMPLEMENTED : STATUS_SUCCESS),
       "D3DKMTCreatePagingQueue returned %08lx for a driver of version %d\n", Status, Gpu->DriverVersion);
    if (Status != STATUS_SUCCESS)
        Queue.hPagingQueue = Queue.hSyncObject = 0;
    Client->PagingQueue = Queue.hPagingQueue;
    Client->PagingFence = Queue.hSyncObject;
    if (SchedulesInHardware(Gpu))
    {
        if (CreateHwClient(Client, Node))
            return TRUE;
        DestroyClient(Client);
        return FALSE;
    }
    Context.hDevice = Device.hDevice;
    Context.NodeOrdinal = Node;
    Context.EngineAffinity = 1;
    Context.ClientHint = D3DKMT_CLIENTHINT_DX9;
    Status = D3DKMTCreateContext(&Context);
    ok(Status == STATUS_SUCCESS, "D3DKMTCreateContext failed: %08lx\n", Status);
    if (Status != STATUS_SUCCESS)
    {
        DestroyClient(Client);
        return FALSE;
    }
    Client->Context = Context.hContext;
    Client->Commands = Context.pCommandBuffer;
    Client->CommandSize = Context.CommandBufferSize;
    Client->Allocations = Context.pAllocationList;
    Client->AllocationSize = Context.AllocationListSize;
    Client->Patches = Context.pPatchLocationList;
    Client->PatchSize = Context.PatchLocationListSize;
    return TRUE;
}

void DestroyClient(CLIENT *Client)
{
    D3DKMT_DESTROYCONTEXT Context = {Client->Context};
    D3DDDI_DESTROYPAGINGQUEUE Queue = {Client->PagingQueue};
    D3DKMT_DESTROYDEVICE Device = {Client->Device};
    NTSTATUS Status;

    if (Client->Hardware)
    {
        if (Client->Hardware->CommandMemory)
            DestroyMemory(Client, Client->Hardware->CommandMemory);
        HeapFree(GetProcessHeap(), 0, Client->Hardware);
        Client->Hardware = NULL;
    }
    if (Client->Context)
    {
        Status = D3DKMTDestroyContext(&Context);
        ok(Status == STATUS_SUCCESS, "D3DKMTDestroyContext failed: %08lx\n", Status);
    }
    if (Client->PagingQueue)
    {
        Status = D3DKMTDestroyPagingQueue(&Queue);
        ok(Status == STATUS_SUCCESS, "D3DKMTDestroyPagingQueue failed: %08lx\n", Status);
    }
    Status = D3DKMTDestroyDevice(&Device);
    ok(Status == STATUS_SUCCESS, "D3DKMTDestroyDevice failed: %08lx\n", Status);
    Client->Context = Client->PagingQueue = Client->Device = 0;
}

static D3DKMT_HANDLE CreateAllocation(CLIENT *Client, TESTGPU_ALLOCATION_DATA *Data, D3DDDI_VIDEO_PRESENT_SOURCE_ID Source)
{
    D3DDDI_ALLOCATIONINFO2 Info = {0};
    D3DKMT_CREATEALLOCATION Args = {0};
    NTSTATUS Status;

    Info.pPrivateDriverData = Data;
    Info.PrivateDriverDataSize = sizeof(*Data);
    Info.VidPnSourceId = Source;
    Info.Flags.Primary = (Data->Flags & TESTGPU_ALLOCATION_PRIMARY) != 0;
    Args.hDevice = Client->Device;
    Args.NumAllocations = 1;
    Args.pAllocationInfo2 = &Info;
    Args.Flags.CreateResource = Info.Flags.Primary;
    Status = D3DKMTCreateAllocation2(&Args);
    ok(Status == STATUS_SUCCESS, "D3DKMTCreateAllocation2 of %lu bytes with flags %lx failed: %08lx\n", Data->Size, Data->Flags, Status);
    if (Status != STATUS_SUCCESS)
        return 0;
    NoteMemory(Client, 0, Info.hAllocation, Data->Size);
    return Info.hAllocation;
}

D3DKMT_HANDLE CreateMemory(CLIENT *Client, ULONG Size)
{
    TESTGPU_ALLOCATION_DATA Data = {TESTGPU_ALLOCATION_MAGIC, TESTGPU_ALLOCATION_CPU_VISIBLE, Size / 4, 1, Size, D3DDDIFMT_A8R8G8B8, Size, 0};

    return CreateAllocation(Client, &Data, 0);
}

D3DKMT_HANDLE CreatePrimaryAt(CLIENT *Client, ULONG Source, ULONG Width, ULONG Height, ULONG Refresh)
{
    TESTGPU_ALLOCATION_DATA Data = {TESTGPU_ALLOCATION_MAGIC, TESTGPU_ALLOCATION_PRIMARY | TESTGPU_ALLOCATION_CPU_VISIBLE, Width, Height,
                                    Width * 4, D3DDDIFMT_A8R8G8B8, Width * Height * 4, Source, Refresh};

    return CreateAllocation(Client, &Data, Source);
}

D3DKMT_HANDLE CreatePrimary(CLIENT *Client, ULONG Source, ULONG Width, ULONG Height)
{
    return CreatePrimaryAt(Client, Source, Width, Height, 0);
}

NTSTATUS MakeResident(CLIENT *Client, D3DKMT_HANDLE Allocation)
{
    D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU Wait = {0};
    D3DDDI_MAKERESIDENT Args = {0};
    NTSTATUS Status;

    if (!Client->PagingQueue)
        return STATUS_SUCCESS;
    Args.hPagingQueue = Client->PagingQueue;
    Args.NumAllocations = 1;
    Args.AllocationList = &Allocation;
    Status = D3DKMTMakeResident(&Args);
    if (Status != STATUS_PENDING)
        return Status;
    Wait.hDevice = Client->Device;
    Wait.ObjectCount = 1;
    Wait.ObjectHandleArray = &Client->PagingFence;
    Wait.FenceValueArray = &Args.PagingFenceValue;
    return D3DKMTWaitForSynchronizationObjectFromCpu(&Wait);
}

NTSTATUS Evict(CLIENT *Client, D3DKMT_HANDLE Allocation)
{
    D3DKMT_EVICT Args = {0};

    if (!Client->PagingQueue)
        return STATUS_SUCCESS;
    Args.hDevice = Client->Device;
    Args.NumAllocations = 1;
    Args.AllocationList = &Allocation;
    return D3DKMTEvict(&Args);
}

NTSTATUS DestroyMemory(CLIENT *Client, D3DKMT_HANDLE Allocation)
{
    D3DKMT_DESTROYALLOCATION Args = {0};

    Args.hDevice = Client->Device;
    Args.phAllocationList = &Allocation;
    Args.AllocationCount = 1;
    NoteMemory(Client, Allocation, 0, 0);
    return D3DKMTDestroyAllocation(&Args);
}

void *LockMemory(CLIENT *Client, D3DKMT_HANDLE Allocation)
{
    D3DKMT_LOCK Args = {0};
    NTSTATUS Status;

    Args.hDevice = Client->Device;
    Args.hAllocation = Allocation;
    Args.Flags.LockEntire = 1;
    Status = D3DKMTLock(&Args);
    ok(Status == STATUS_SUCCESS, "D3DKMTLock failed: %08lx\n", Status);
    ok(Status != STATUS_SUCCESS || Args.hAllocation == Allocation, "The lock renamed the allocation\n");
    return Status == STATUS_SUCCESS ? Args.pData : NULL;
}

void UnlockMemory(CLIENT *Client, D3DKMT_HANDLE Allocation)
{
    D3DKMT_UNLOCK Args = {Client->Device, 1, &Allocation};
    NTSTATUS Status = D3DKMTUnlock(&Args);

    ok(Status == STATUS_SUCCESS, "D3DKMTUnlock failed: %08lx\n", Status);
}

static ULONG AddAllocation(CLIENT *Client, D3DKMT_HANDLE Allocation, BOOL Write)
{
    ULONG Index;

    for (Index = 0; Index < Client->AllocationCount; Index++)
    {
        if (Client->Allocations[Index].hAllocation == Allocation)
            break;
    }
    if (Index == Client->AllocationCount)
    {
        if (Index == Client->AllocationSize)
        {
            ok(FALSE, "The allocation list has only %u entries\n", Client->AllocationSize);
            return TESTGPU_NO_ALLOCATION;
        }
        Client->Allocations[Index].hAllocation = Allocation;
        Client->Allocations[Index].Value = 0;
        Client->AllocationCount++;
    }
    if (Write)
        Client->Allocations[Index].WriteOperation = 1;
    return Index;
}

static TESTGPU_USER_COMMAND *NextCommand(CLIENT *Client, ULONG Operation)
{
    TESTGPU_USER_COMMAND *Command = &Client->Commands[Client->CommandCount];

    if ((Client->CommandCount + 1) * sizeof(*Command) > Client->CommandSize)
    {
        ok(FALSE, "The command buffer has only %u bytes\n", Client->CommandSize);
        return NULL;
    }
    Client->CommandCount++;
    ZeroMemory(Command, sizeof(*Command));
    Command->Command.Operation = Operation;
    Command->TargetIndex = Command->SourceIndex = TESTGPU_NO_ALLOCATION;
    return Command;
}

void QueueFill(CLIENT *Client, D3DKMT_HANDLE Target, ULONG Offset, ULONG Length, ULONG Value)
{
    TESTGPU_USER_COMMAND *Command = NextCommand(Client, TESTGPU_CMD_FILL);

    if (!Command)
        return;
    Command->TargetIndex = AddAllocation(Client, Target, TRUE);
    Command->Command.Target = Offset;
    Command->Command.Length = Length;
    Command->Command.Value = Value;
}

void QueueCopy(CLIENT *Client, D3DKMT_HANDLE Target, ULONG TargetOffset, D3DKMT_HANDLE Source, ULONG SourceOffset, ULONG Length)
{
    TESTGPU_USER_COMMAND *Command = NextCommand(Client, TESTGPU_CMD_COPY);

    if (!Command)
        return;
    Command->TargetIndex = AddAllocation(Client, Target, TRUE);
    Command->SourceIndex = AddAllocation(Client, Source, FALSE);
    Command->Command.Target = TargetOffset;
    Command->Command.Source = SourceOffset;
    Command->Command.Length = Length;
}

void QueueGate(CLIENT *Client)
{
    NextCommand(Client, TESTGPU_CMD_GATE);
}

void QueueRaw(CLIENT *Client, ULONG Operation, ULONG64 Target, ULONG Length, ULONG Value)
{
    TESTGPU_USER_COMMAND *Command = NextCommand(Client, Operation);

    if (!Command)
        return;
    Command->Command.Target = Target;
    Command->Command.Length = Length;
    Command->Command.Value = Value;
}

NTSTATUS Submit(CLIENT *Client)
{
    D3DKMT_RENDER Args = {0};
    NTSTATUS Status;

    if (Client->Hardware)
        return SubmitToQueue(Client);
    Args.hContext = Client->Context;
    Args.CommandLength = Client->CommandCount * sizeof(*Client->Commands);
    Args.AllocationCount = Client->AllocationCount;
    Args.NewCommandBufferSize = Client->CommandSize;
    Args.NewAllocationListSize = Client->AllocationSize;
    Args.NewPatchLocationListSize = Client->PatchSize;
    Status = D3DKMTRender(&Args);
    Client->CommandCount = Client->AllocationCount = 0;
    if (NT_SUCCESS(Status))
    {
        Client->Commands = Args.pNewCommandBuffer;
        Client->CommandSize = Args.NewCommandBufferSize;
        Client->Allocations = Args.pNewAllocationList;
        Client->AllocationSize = Args.NewAllocationListSize;
        Client->Patches = Args.pNewPatchLocationList;
        Client->PatchSize = Args.NewPatchLocationListSize;
    }
    return Status;
}

NTSTATUS WaitForIdle(CLIENT *Client)
{
    D3DKMT_WAITFORIDLE Args = {Client->Device};

    return D3DKMTWaitForIdle(&Args);
}

D3DKMT_DEVICEEXECUTION_STATE DeviceState(CLIENT *Client)
{
    D3DKMT_GETDEVICESTATE Args = {0};
    NTSTATUS Status;

    Args.hDevice = Client->Device;
    Args.StateType = D3DKMT_DEVICESTATE_EXECUTION;
    Status = D3DKMTGetDeviceState(&Args);
    ok(Status == STATUS_SUCCESS, "D3DKMTGetDeviceState failed: %08lx\n", Status);
    return Args.ExecutionState;
}
