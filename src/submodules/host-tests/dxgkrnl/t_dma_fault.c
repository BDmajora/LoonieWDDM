/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     A DMA fault ends the faulted buffer and its device without a reset of the GPU
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#define __MINGW_ATTRIB_UNUSED __attribute__((unused))
#include "drivers/directx/dxgkrnl/vidsch.c"
#include <hostrt.h>

#define NODE 1
#define FENCE 40

DPT_BANK g_DxgPresentTrace;
static DXGKRNL_ADAPTER Adapter;
static DXGKRNL_MINIPORT_CONTEXT Miniport;
static DXGKRNL_DEVICE Device;
static VIDSCH_CONTEXT Scheduler;
static VIDSCH_ENGINE Engines[NODE + 1];
static VIDSCH_DMA_PACKET Packet;
static ULONG Completed, Terminated, DmaFaults, PageFaults, Recoveries;

VOID NTAPI DxgkRetireCompletedDmaBuffers(PDXGKRNL_ADAPTER CallAdapter) { }
VOID DxgkpRequestAdapterTimeoutRecovery(PDXGKRNL_ADAPTER CallAdapter) { Recoveries++; }
BOOLEAN NTAPI DxgkIsSubmittedFenceIdentity(PDXGKRNL_ADAPTER CallAdapter, ULONG NodeOrdinal, ULONG FenceId) { return NodeOrdinal == NODE && FenceId == FENCE; }
BOOLEAN DxgkDeviceSetDmaFaultExecutionState(PDXGKRNL_DEVICE Failed) { HOST_CHECK(Failed == &Device); DmaFaults++; return TRUE; }
BOOLEAN DxgkDeviceSetPageFaultExecutionState(PDXGKRNL_DEVICE Failed) { PageFaults++; return TRUE; }

VOID NTAPI
DxgkNotifySubmissionFenceTermination(PDXGKRNL_ADAPTER CallAdapter, ULONG NodeOrdinal, ULONG FenceId)
{
    HOST_CHECK(NodeOrdinal == NODE);
    Terminated = FenceId;
}

static BOOLEAN NTAPI
OldestDispatched(DXGMMS2_SCHEDULER_HANDLE Handle, ULONG EngineOrdinal, PULONG FenceId, PULONGLONG PacketCookie)
{
    *FenceId = EngineOrdinal == NODE ? FENCE : 0;
    *PacketCookie = EngineOrdinal == NODE ? (ULONGLONG)(ULONG_PTR)&Packet : 0;
    return EngineOrdinal == NODE;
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
Test(ULONG InterfaceVersion, ULONG Node, ULONG Fence, BOOLEAN Expected)
{
    DXGKARGCB_NOTIFY_INTERRUPT_DATA Data;
    KIRQL OldIrql;

    Miniport.InitData.s.Version = InterfaceVersion;
    Completed = Terminated = DmaFaults = PageFaults = Recoveries = 0;
    RtlZeroMemory(&Packet, sizeof(Packet));
    Packet.ReferenceCount = 1;
    Packet.OwnerEngine = &Engines[NODE];
    Packet.Device = &Device;
    Packet.NodeOrdinal = NODE;
    Packet.SubmissionFenceId = FENCE;
    InitializeListHead(&Engines[NODE].ActivePacketList);
    InsertTailList(&Engines[NODE].ActivePacketList, &Packet.ActiveEngineEntry);

    RtlZeroMemory(&Data, sizeof(Data));
    Data.InterruptType = DXGK_INTERRUPT_DMA_FAULTED;
    Data.DmaFaulted.FaultedFenceId = Fence;
    Data.DmaFaulted.Status = STATUS_UNSUCCESSFUL;
    Data.DmaFaulted.NodeOrdinal = Node;
    VidSchNotifyInterrupt(&Adapter, &Data);
    KeRaiseIrql(DISPATCH_LEVEL, &OldIrql);
    VidSchNotifyDpc(&Adapter);
    KeLowerIrql(OldIrql);

    HOST_CHECK_MSG(Packet.Faulted == Expected, "interface %x, node %u, fence %u: the buffer's fault state is %d", InterfaceVersion, Node, Fence, (int)Packet.Faulted);
    HOST_CHECK_MSG(DmaFaults == Expected && PageFaults == 0, "%u DMA faults, %u page faults", DmaFaults, PageFaults);
    HOST_CHECK_MSG(Completed == (Expected ? FENCE : 0) && Terminated == Completed, "fence %u leaves the queue, %u releases its memory", Completed, Terminated);
    HOST_CHECK_MSG(Recoveries == 0, "the adapter is reset");
    HOST_CHECK(Packet.ReferenceCount == 1);
    HOST_CHECK(Engines[NODE].PageFaultInterruptState == 0);
}

int
main(void)
{
    ULONG Node;

    Adapter.MiniportContext = &Miniport;
    Adapter.VidSchContext = &Scheduler;
    Adapter.NodeCount = RTL_NUMBER_OF(Engines);
    Adapter.TdrCompletionNotificationsEnabled = 1;
    Adapter.NodeLastSubmittedFenceId[NODE] = FENCE;
    Adapter.NodeLastCompletedFenceId[NODE] = FENCE - 1;
    Adapter.Mms2SchedulerValid = 1;
    Adapter.Mms2SchedulerInterface.ReadEngineState = ReadEngineState;
    Adapter.Mms2SchedulerInterface.QueryEngineStatus = QueryEngine;
    Adapter.Mms2SchedulerInterface.NotifyCompletion = NotifyCompletion;
    Adapter.Mms2SchedulerInterface.DrainRetirements = DrainRetirements;
    Adapter.Mms2SchedulerInterface.ClaimNextPacket = ClaimNextPacket;
    Adapter.Mms2SchedulerInterface.GetOldestDispatchedOnEngine = OldestDispatched;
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

    Test(0x300E, NODE, FENCE, TRUE);
    Test(0x5023, NODE, FENCE, TRUE);
    Test(0x5023, NODE, FENCE - 1, FALSE);
    Test(0x5023, NODE, FENCE + 1, FALSE);
    Test(0x5023, NODE, 0, FALSE);
    Test(0x5023, NODE + 1, FENCE, FALSE);
    return HOST_CHECK_DONE();
}
