/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     A page fault of a hardware queue ends the device of that queue
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#define __MINGW_ATTRIB_UNUSED __attribute__((unused))
#include "drivers/directx/dxgkrnl/vidsch.c"
#include "drivers/directx/dxgkrnl/hwqueue_core.c"
#include <hostrt.h>

#define NODE 1
#define FENCE 40
#define ADDRESS 0x4000000000ull

DPT_BANK g_DxgPresentTrace;
volatile LONG64 DxgkDiagGlobalSequence;
static DXGKRNL_ADAPTER Adapter;
static DXGKRNL_MINIPORT_CONTEXT Miniport;
static DXGKRNL_DEVICE Devices[2];
static DXGKRNL_CONTEXT Parents[2], Queues[2];
static VIDSCH_CONTEXT Scheduler;
static VIDSCH_ENGINE Engines[NODE + 1];
static VIDSCH_DMA_PACKET Packets[3];
static D3DKMT_DEVICEPAGEFAULT_STATE States[2];
static UINT64 Reached[2];
static ULONG PageFaults[2], Completed, Terminated, Recoveries;

VOID DxgkGpuVaDumpRecentEvents(VOID) { }
VOID DxgkDumpRecentKmtIoctls(VOID) { }
VOID NTAPI DxgkRetireCompletedDmaBuffers(PDXGKRNL_ADAPTER CallAdapter) { }
VOID DxgkpRequestAdapterTimeoutRecovery(PDXGKRNL_ADAPTER CallAdapter) { Recoveries++; }
NTSTATUS NTAPI DxgkNotifySubmissionFenceWatermark(PDXGKRNL_ADAPTER CallAdapter, ULONG NodeOrdinal, ULONG FenceId, DXGMMS2_FENCE_SNAPSHOT_V1 *Snapshot) { return STATUS_SUCCESS; }
BOOLEAN NTAPI DxgkIsSubmittedFenceIdentity(PDXGKRNL_ADAPTER CallAdapter, ULONG NodeOrdinal, ULONG FenceId) { return TRUE; }
BOOLEAN DxgkDeviceSetPageFaultExecutionState(PDXGKRNL_DEVICE Failed) { return ++PageFaults[Failed - Devices] == 1; }
VOID DxgkDeviceSetPageFaultState(PDXGKRNL_DEVICE Failed, CONST D3DKMT_DEVICEPAGEFAULT_STATE *State) { States[Failed - Devices] = *State; }
UINT64 DxgkSyncHwQueueFenceValue(PDXGKRNL_CONTEXT Queue) { return Reached[Queue - Queues]; }

VOID NTAPI
DxgkNotifySubmissionFenceTermination(PDXGKRNL_ADAPTER CallAdapter, ULONG NodeOrdinal, ULONG FenceId)
{
    HOST_CHECK(NodeOrdinal == NODE);
    Terminated = FenceId;
}

static ULONG NTAPI
ReadEngineState(DXGMMS2_SCHEDULER_HANDLE Handle, ULONG EngineOrdinal)
{
    return VidSchEngineRunning;
}

static NTSTATUS NTAPI
QueryEngine(DXGMMS2_SCHEDULER_HANDLE Handle, ULONG EngineOrdinal, DXGMMS2_SCHEDULER_ENGINE_STATUS_V1 *Status)
{
    Status->State = VidSchEngineRunning;
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI
NotifyCompletion(DXGMMS2_SCHEDULER_HANDLE Handle, ULONG EngineOrdinal, ULONG FenceId)
{
    if (FenceId != 0)
        Completed = FenceId;
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI
FinishPacket(DXGMMS2_SCHEDULER_HANDLE Handle, ULONG EngineOrdinal, ULONGLONG Cookie)
{
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI
DrainRetirements(DXGMMS2_SCHEDULER_HANDLE Handle, DXGMMS2_SCHEDULER_RETIREMENT_V1 *Records, ULONG Capacity, PULONG Count)
{
    *Count = 0;
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI
ClaimNextPacket(DXGMMS2_SCHEDULER_HANDLE Handle, ULONG EngineOrdinal, DXGMMS2_SCHEDULER_CLAIM_V1 *Claim)
{
    return STATUS_NO_MORE_ENTRIES;
}

static VOID
Queue(ULONG Index, ULONG Fence, PDXGKRNL_CONTEXT Owner)
{
    PVIDSCH_DMA_PACKET Packet = &Packets[Index];

    Packet->ReferenceCount = 1;
    Packet->OwnerEngine = &Engines[NODE];
    Packet->Context = Owner;
    Packet->NodeOrdinal = NODE;
    Packet->SubmissionFenceId = FENCE + Index;
    Packet->HwQueueFenceId = Fence;
    InsertTailList(&Engines[NODE].ActivePacketList, &Packet->ActiveEngineEntry);
}

static VOID
Setup(VOID)
{
    ULONG Index;

    RtlZeroMemory(Packets, sizeof(Packets));
    RtlZeroMemory(PageFaults, sizeof(PageFaults));
    RtlZeroMemory(States, sizeof(States));
    Completed = Terminated = Recoveries = 0;
    InitializeListHead(&Engines[NODE].ActivePacketList);
    Engines[NODE].FaultDumpQueued = 1;
    for (Index = 0; Index < 2; Index++)
        Reached[Index] = 4;
    Queue(0, 5, &Queues[0]);
    Queue(1, 5, &Queues[1]);
    Queue(2, 6, &Queues[0]);
}

static VOID
Interrupt(ULONG Node, HANDLE Object, UINT64 Fence, ULONG Flags)
{
    DXGKARGCB_NOTIFY_INTERRUPT_DATA Data;

    RtlZeroMemory(&Data, sizeof(Data));
    Data.InterruptType = DXGK_INTERRUPT_HWQUEUE_PAGE_FAULTED;
    Data.HwQueuePageFaulted.FaultedFenceId = Fence;
    Data.HwQueuePageFaulted.FaultedVirtualAddress = ADDRESS;
    Data.HwQueuePageFaulted.FaultedHwQueue = Object;
    Data.HwQueuePageFaulted.NodeOrdinal = Node;
    Data.HwQueuePageFaulted.FaultedBindTableEntry = 9;
    Data.HwQueuePageFaulted.PageFaultFlags = Flags;
    VidSchNotifyInterrupt(&Adapter, &Data);
}

static VOID
Dpc(VOID)
{
    KIRQL OldIrql;

    KeRaiseIrql(DISPATCH_LEVEL, &OldIrql);
    VidSchNotifyDpc(&Adapter);
    KeLowerIrql(OldIrql);
}

/* Faulted has a bit for every packet that is to be found */
static VOID
Check(const char *What, ULONG Faulted)
{
    ULONG Index, Expected[2] = { (Faulted & 5) != 0, (Faulted & 2) != 0 };

    for (Index = 0; Index < RTL_NUMBER_OF(Packets); Index++)
    {
        HOST_CHECK_MSG(Packets[Index].Faulted == (LONG)(Faulted >> Index & 1), "%s: the fault state of packet %u is %d", What, Index, (int)Packets[Index].Faulted);
        HOST_CHECK_MSG(Packets[Index].ReferenceCount == 1, "%s: packet %u has %d references", What, Index, (int)Packets[Index].ReferenceCount);
    }
    for (Index = 0; Index < 2; Index++)
    {
        HOST_CHECK_MSG(PageFaults[Index] == Expected[Index], "%s: device %u fails %u times", What, Index, PageFaults[Index]);
        if (Expected[Index])
        {
            HOST_CHECK_MSG(States[Index].FaultedVirtualAddress == ADDRESS && States[Index].FaultedBindTableEntry == 9, "%s: device %u has another fault", What, Index);
        }
    }
    HOST_CHECK_MSG(Completed == 0 && Terminated == 0, "%s: a fence of the engine moves to %u, %u", What, Completed, Terminated);
    HOST_CHECK_MSG(Recoveries == 0, "%s: the adapter is reset", What);
}

static VOID
Test(const char *What, ULONG Node, HANDLE Object, UINT64 Fence, ULONG Flags, ULONG Faulted)
{
    Setup();
    Interrupt(Node, Object, Fence, Flags);
    Dpc();
    Check(What, Faulted);
}

int
main(void)
{
    static ULONG DriverContexts[2], DriverQueues[2];
    ULONG Node;

    Miniport.InitData.s.Version = 0xE003;
    Adapter.MiniportContext = &Miniport;
    Adapter.VidSchContext = &Scheduler;
    Adapter.NodeCount = RTL_NUMBER_OF(Engines);
    Adapter.TdrCompletionNotificationsEnabled = 1;
    Adapter.NodeLastSubmittedFenceId[NODE] = FENCE + 2;
    Adapter.NodeLastCompletedFenceId[NODE] = FENCE - 1;
    Adapter.Mms2SchedulerValid = 1;
    Adapter.Mms2SchedulerInterface.ReadEngineState = ReadEngineState;
    Adapter.Mms2SchedulerInterface.QueryEngineStatus = QueryEngine;
    Adapter.Mms2SchedulerInterface.NotifyCompletion = NotifyCompletion;
    Adapter.Mms2SchedulerInterface.DrainRetirements = DrainRetirements;
    Adapter.Mms2SchedulerInterface.ClaimNextPacket = ClaimNextPacket;
    Adapter.Mms2SchedulerInterface.FinishPacket = FinishPacket;
    KeInitializeEvent(&Adapter.FenceProgressEvent, NotificationEvent, FALSE);
    for (Node = 0; Node < RTL_NUMBER_OF(Engines); Node++)
    {
        Engines[Node].Adapter = &Adapter;
        Engines[Node].Scheduler = &Scheduler;
        Engines[Node].SchedulerOrdinal = Node;
        KeInitializeSpinLock(&Engines[Node].QueueLock);
        InitializeListHead(&Engines[Node].ActivePacketList);
        KeInitializeEvent(&Engines[Node].CompletionEvent, NotificationEvent, FALSE);
    }
    Scheduler.Engines = Engines;
    Scheduler.EngineCount = RTL_NUMBER_OF(Engines);
    Scheduler.Initialized = TRUE;
    Scheduler.LifecycleState = VidSchSchedulerRunning;

    Engines[NODE].HardwareQueues = TRUE;
    for (Node = 0; Node < 2; Node++)
    {
        Parents[Node].Device = Queues[Node].Device = &Devices[Node];
        Parents[Node].hMiniportContext = &DriverContexts[Node];
        Queues[Node].HwQueueParent = &Parents[Node];
        Queues[Node].hMiniportHwQueue = &DriverQueues[Node];
    }

    Test("the first packet", NODE, &Queues[0], 5, DXGK_PAGE_FAULT_WRITE, 1);
    Test("the same fence of another queue", NODE, &Queues[1], 5, 0, 2);
    Test("a later packet", NODE, &Queues[0], 6, 0, 4);
    Test("the context", NODE, &Parents[0], 6, DXGK_PAGE_FAULT_HW_CONTEXT_VALID, 4);
    Test("the context as a queue", NODE, &Parents[0], 6, 0, 0);
    Test("a fence nobody waits for", NODE, &Queues[0], 7, 0, 0);
    Test("a finished fence", NODE, &Queues[0], 4, 0, 0);
    Test("the handle of the driver", NODE, &DriverQueues[0], 5, 0, 0);
    Test("the context handle of the driver", NODE, &DriverContexts[0], 5, DXGK_PAGE_FAULT_HW_CONTEXT_VALID, 0);
    Test("an unknown queue", NODE, &Adapter, 5, 0, 0);
    Test("an engine without queues", 0, &Queues[0], 5, 0, 0);
    Test("an engine that does not exist", NODE + 1, &Queues[0], 5, 0, 0);

    Setup();
    Interrupt(NODE, &Queues[0], 5, 0);
    Interrupt(NODE, &Queues[1], 5, 0);
    Dpc();
    Check("two faults before the DPC", 3);

    Setup();
    Reached[0] = 5;
    Interrupt(NODE, &Queues[0], 5, 0);
    Dpc();
    Check("a packet that finished", 0);
    return HOST_CHECK_DONE();
}
