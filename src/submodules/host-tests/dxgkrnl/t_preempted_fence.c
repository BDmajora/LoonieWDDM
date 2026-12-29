/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     A preempted command buffer gives up its fence and is submitted again with a new one
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#define __MINGW_ATTRIB_UNUSED __attribute__((unused))
#include "drivers/directx/dxgkrnl/adapter.c"
#include "drivers/directx/dxgkrnl/vidsch.c"
#include "drivers/directx/dxgkrnl/tracked_work_core.c"
#include <hostrt.h>

DPT_BANK g_DxgPresentTrace;
static DXGKRNL_ADAPTER Adapter;
static DXGKRNL_MINIPORT_CONTEXT Miniport;
static VIDSCH_CONTEXT Scheduler;
static VIDSCH_ENGINE Engine;
static DXGKRNL_CONTEXT Context;
static VIDSCH_DMA_PACKET Packets[2];
static DXGKRNL_SUBMIT_DMA_BUFFER Buffers[2];
static PWORK_QUEUE_ITEM Queued[4];
static ULONG QueuedCount, State, RenewCount, TimersSet, Wakes;
static ULONGLONG Renewed[2];
static BOOLEAN Wants;
static PVIDSCH_DMA_PACKET Dropped;
static ULONG Aborts;

VOID NTAPI DxgkDeviceWorkCompleteWithStatus(PDXGKRNL_DEVICE_WORK Work, NTSTATUS Status) { HOST_CHECK(Work == NULL); }

VOID DxgkContextOrderAbortPacket(PVIDSCH_DMA_PACKET Packet, NTSTATUS Status)
{
    HOST_CHECK(Packet == Dropped && Status == STATUS_DEVICE_REMOVED);
    Aborts++;
}

VOID DxgkContextOrderScheduleReferenced(PDXGKRNL_CONTEXT Woken) { HOST_CHECK(Woken == &Context); Wakes++; }

VOID NTAPI ExQueueWorkItem(PWORK_QUEUE_ITEM Item, WORK_QUEUE_TYPE Type)
{
    if (Item == &Adapter.SubmitDmaRetireWorkItem)
        return;
    HOST_CHECK(QueuedCount < RTL_NUMBER_OF(Queued));
    Queued[QueuedCount++] = Item;
}

BOOLEAN NTAPI KeSetTimer(PKTIMER Timer, LARGE_INTEGER Due, PKDPC Dpc)
{
    HOST_CHECK(Timer == &Engine.PreemptTimer && Dpc == &Engine.PreemptDpc);
    TimersSet++;
    return FALSE;
}

static VOID
RunWork(VOID)
{
    ULONG Index;

    for (Index = 0; Index < QueuedCount; Index++)
        Queued[Index]->WorkerRoutine(Queued[Index]->Parameter);
    QueuedCount = 0;
}

static ULONG NTAPI ReadState(DXGMMS2_SCHEDULER_HANDLE Handle, ULONG Ordinal) { return State; }

static NTSTATUS NTAPI
SetState(DXGMMS2_SCHEDULER_HANDLE Handle, ULONG Ordinal, ULONG Expected, ULONG New, PULONG Previous)
{
    if (Previous != NULL)
        *Previous = State;
    if (Expected != DXGMMS2_ENGINE_STATE_ANY && State != Expected)
        return STATUS_INVALID_DEVICE_STATE;
    State = New;
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI
QueryEngine(DXGMMS2_SCHEDULER_HANDLE Handle, ULONG Ordinal, DXGMMS2_SCHEDULER_ENGINE_STATUS_V1 *Status)
{
    Status->State = State;
    Status->PendingPacketCount = 2;
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI NotifyCompletion(DXGMMS2_SCHEDULER_HANDLE Handle, ULONG Ordinal, ULONG FenceId) { return STATUS_SUCCESS; }
static NTSTATUS NTAPI ClaimNext(DXGMMS2_SCHEDULER_HANDLE Handle, ULONG Ordinal, DXGMMS2_SCHEDULER_CLAIM_V1 *Claim) { return STATUS_NO_MORE_ENTRIES; }
static BOOLEAN NTAPI WantsPreemption(DXGMMS2_SCHEDULER_HANDLE Handle, ULONG Ordinal) { return Wants; }

static NTSTATUS NTAPI
Drain(DXGMMS2_SCHEDULER_HANDLE Handle, DXGMMS2_SCHEDULER_RETIREMENT_V1 *Records, ULONG Capacity, PULONG Count)
{
    *Count = 0;
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI
ResetDispatched(DXGMMS2_SCHEDULER_HANDLE Handle, ULONG Ordinal, PULONGLONG Cookies, ULONG Capacity, PULONG Count)
{
    *Count = 0;
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI
Renew(DXGMMS2_SCHEDULER_HANDLE Handle, ULONG Ordinal, ULONGLONG Cookie, ULONG FenceId)
{
    HOST_CHECK_MSG(FenceId > Adapter.NodeLastSubmittedFenceId[0], "the new fence %u is not new", FenceId);
    if (Cookie == (ULONG_PTR)Dropped)
        return STATUS_NOT_FOUND;
    HOST_CHECK(RenewCount < RTL_NUMBER_OF(Renewed));
    ((PVIDSCH_DMA_PACKET)(ULONG_PTR)Cookie)->SubmissionFenceId = FenceId;
    Renewed[RenewCount++] = Cookie;
    return STATUS_SUCCESS;
}

static VOID
Setup(BOOLEAN Renewable)
{
    ULONG Index;

    RtlZeroMemory(&Adapter, sizeof(Adapter));
    RtlZeroMemory(&Scheduler, sizeof(Scheduler));
    RtlZeroMemory(&Engine, sizeof(Engine));
    RtlZeroMemory(Packets, sizeof(Packets));
    RtlZeroMemory(Buffers, sizeof(Buffers));
    QueuedCount = RenewCount = TimersSet = Wakes = 0;
    Wants = FALSE;
    Dropped = NULL;
    Aborts = 0;
    State = VidSchEnginePreempting;
    Miniport.InitData.s.Version = 0x5023;
    Miniport.InitData.s.DxgkDdiPreemptCommand = (PVOID)(ULONG_PTR)1;
    Adapter.MiniportContext = &Miniport;
    Adapter.VidSchContext = &Scheduler;
    Adapter.NodeCount = 1;
    Adapter.SchedulingCaps.PreemptionAware = 1;
    Adapter.SubmittedFenceIdentityEpoch = 1;
    Adapter.NextSubmissionFenceId = 3;
    Adapter.NodeLastSubmittedFenceId[0] = 3;
    InitializeListHead(&Adapter.SubmitDmaListHead);
    InitializeListHead(&Adapter.SubmitDmaRetireListHead);
    KeInitializeMutex(&Adapter.SubmissionOrderMutex, 0);
    KeInitializeEvent(&Adapter.FenceProgressEvent, NotificationEvent, FALSE);
    KeInitializeEvent(&Adapter.SubmitDmaRetireDrainedEvent, NotificationEvent, TRUE);
    Adapter.Mms2SchedulerValid = 1;
    Adapter.Mms2SchedulerInterface.ReadEngineState = ReadState;
    Adapter.Mms2SchedulerInterface.SetEngineState = SetState;
    Adapter.Mms2SchedulerInterface.QueryEngineStatus = QueryEngine;
    Adapter.Mms2SchedulerInterface.NotifyCompletion = NotifyCompletion;
    Adapter.Mms2SchedulerInterface.ClaimNextPacket = ClaimNext;
    Adapter.Mms2SchedulerInterface.DrainRetirements = Drain;
    Adapter.Mms2SchedulerInterface.ResetDispatched = ResetDispatched;
    Adapter.Mms2SchedulerInterface.RenewPacketFence = Renew;
    Adapter.Mms2SchedulerInterface.WantsPreemption = WantsPreemption;
    Scheduler.Engines = &Engine;
    Scheduler.EngineCount = 1;
    Scheduler.Initialized = TRUE;
    Scheduler.LifecycleState = VidSchSchedulerRunning;
    Engine.Adapter = &Adapter;
    Engine.Scheduler = &Scheduler;
    Engine.PendingPreemptionFenceId = 100;
    Engine.PreemptionDdiState = 2;
    Engine.PreemptionInterruptPending = 1;
    InitializeListHead(&Engine.ActivePacketList);
    InitializeListHead(&Engine.PreemptedPacketList);
    KeInitializeEvent(&Engine.CompletionEvent, NotificationEvent, FALSE);
    KeInitializeEvent(&Engine.PreemptionCompletedEvent, NotificationEvent, FALSE);
    KeInitializeEvent(&Engine.WorkersDrainedEvent, NotificationEvent, TRUE);
    ExInitializeWorkItem(&Engine.RenewWorkItem, VidSchpRenewWorker, &Engine);
    ExInitializeWorkItem(&Engine.PreemptWorkItem, VidSchpPreemptWorker, &Engine);
    KeInitializeTimer(&Engine.PreemptTimer);
    KeInitializeDpc(&Engine.PreemptDpc, VidSchpPreemptDpcRoutine, &Engine);
    for (Index = 0; Index < RTL_NUMBER_OF(Packets); Index++)
    {
        BOOLEAN RetiredNow;

        Packets[Index].ReferenceCount = 1;
        Packets[Index].OwnerEngine = &Engine;
        Packets[Index].Context = &Context;
        Packets[Index].ContextOrderOperation = &Context;
        Packets[Index].ContextOrderState = VIDSCH_CONTEXT_ORDER_SUBMITTED;
        Packets[Index].UnboundFence = Renewable;
        Packets[Index].Kicked = TRUE;
        Packets[Index].SubmissionFenceId = Index + 1;
        Packets[Index].TrackerReservation = &Buffers[Index];
        Packets[Index].TrackerOwnsDmaBuffer = TRUE;
        InsertTailList(&Engine.ActivePacketList, &Packets[Index].ActiveEngineEntry);
        Buffers[Index].Adapter = &Adapter;
        Buffers[Index].SubmissionFenceId = Index + 1;
        DxgkTrackedWorkCoreInitialize(&Buffers[Index].TrackedWork, NULL, NULL, FALSE);
        HOST_CHECK(DxgkTrackedWorkCoreCommit(&Buffers[Index].TrackedWork, FALSE, &RetiredNow) && !RetiredNow);
        InsertTailList(&Adapter.SubmitDmaListHead, &Buffers[Index].ListEntry);
        HOST_CHECK(DxgkpShadowReserveSubmissionFenceIdentity(&Adapter, 0, Index + 1));
        Buffers[Index].FenceIdentityOwned = TRUE;
        Buffers[Index].FenceIdentityEpoch = 1;
    }
}

static VOID
CompletePreemption(ULONG CompletedFence)
{
    KIRQL OldIrql;

    Adapter.NodeLastCompletedFenceId[0] = CompletedFence;
    Engine.LastCompletedFence = (LONG)CompletedFence;
    KeRaiseIrql(DISPATCH_LEVEL, &OldIrql);
    VidSchpProcessCompletion(&Engine);
    KeLowerIrql(OldIrql);
    HOST_CHECK(State == VidSchEngineIdle);
    HOST_CHECK(IsListEmpty(&Engine.ActivePacketList));
}

static DXGK_TRACKED_WORK_STATE
Work(ULONG Index)
{
    return DxgkTrackedWorkCoreGetState(&Buffers[Index].TrackedWork);
}

static VOID
Drop(ULONG Index)
{
    Dropped = &Packets[Index];
    /* Keeps the static packet from being freed */
    Dropped->ReferenceCount++;
    VidSchpFinalizeDequeuedPacket(Dropped, STATUS_DEVICE_REMOVED);
    HOST_CHECK(Aborts == 1);
}

int
main(void)
{
    ULONG Index;

    /* Both buffers were interrupted, and later work completes before they run again */
    Setup(TRUE);
    CompletePreemption(0);
    HOST_CHECK_MSG(QueuedCount == 1 && RenewCount == 0, "%u work items, %u fences renewed in the DPC", QueuedCount, RenewCount);
    Adapter.NodeLastCompletedFenceId[0] = 3;
    DxgkRetireCompletedDmaBuffers(&Adapter);
    HOST_CHECK_MSG(Work(0) == DxgkTrackedWorkCommitted && Work(1) == DxgkTrackedWorkCommitted, "a later fence retires preempted work: states %d and %d", (int)Work(0), (int)Work(1));
    HOST_CHECK(!DxgkpShadowIsSubmittedFenceIdentity(&Adapter, 0, 1));
    RunWork();
    HOST_CHECK_MSG(Wakes == 2, "the context was woken %u times", Wakes);
    HOST_CHECK(RenewCount == 2 && Renewed[0] == (ULONG_PTR)&Packets[0] && Renewed[1] == (ULONG_PTR)&Packets[1]);
    for (Index = 0; Index < RTL_NUMBER_OF(Packets); Index++)
    {
        HOST_CHECK(Packets[Index].ContextOrderResubmissionPending == 1);
        HOST_CHECK(!Packets[Index].Kicked);
        HOST_CHECK((Packets[Index].SubmitFlags & VIDSCH_SUBMITFLAG_RESUBMISSION) != 0);
        HOST_CHECK(Packets[Index].ReferenceCount == 1);
        HOST_CHECK(Packets[Index].FenceIdentityReserved);
        DxgkRenewTrackedDmaBufferFence(&Adapter, &Buffers[Index], Packets[Index].SubmissionFenceId, Packets[Index].FenceIdentityEpoch);
        HOST_CHECK(Buffers[Index].FenceIdentityOwned);
    }
    HOST_CHECK(Engine.OutstandingWorkers == 0 && !Engine.RenewWorkQueued && Adapter.VidSchActiveCalls == 0);
    DxgkRetireCompletedDmaBuffers(&Adapter);
    HOST_CHECK(Work(0) == DxgkTrackedWorkCommitted);
    Adapter.NodeLastCompletedFenceId[0] = Packets[0].SubmissionFenceId;
    DxgkRetireCompletedDmaBuffers(&Adapter);
    HOST_CHECK_MSG(Work(0) == DxgkTrackedWorkRetired && Work(1) == DxgkTrackedWorkCommitted, "the new fence retires states %d and %d", (int)Work(0), (int)Work(1));

    /* The first buffer completed just before the preemption */
    Setup(TRUE);
    CompletePreemption(1);
    HOST_CHECK(Work(0) == DxgkTrackedWorkRetired);
    RunWork();
    HOST_CHECK_MSG(RenewCount == 1 && Renewed[0] == (ULONG_PTR)&Packets[1], "%u fences renewed", RenewCount);

    /* A preempted buffer whose device goes away has no fence left that could release its memory */
    Setup(TRUE);
    CompletePreemption(0);
    Drop(0);
    HOST_CHECK_MSG(Work(0) == DxgkTrackedWorkCancelled, "dropped before the renewal: state %d", (int)Work(0));
    HOST_CHECK_MSG(Work(1) == DxgkTrackedWorkCommitted, "the other buffer is in state %d", (int)Work(1));
    RunWork();
    HOST_CHECK_MSG(RenewCount == 1 && Renewed[0] == (ULONG_PTR)&Packets[1], "%u fences renewed", RenewCount);
    Setup(TRUE);
    CompletePreemption(0);
    RunWork();
    Drop(1);
    HOST_CHECK_MSG(Work(1) == DxgkTrackedWorkCancelled, "dropped after the renewal: state %d", (int)Work(1));
    HOST_CHECK_MSG(Work(0) == DxgkTrackedWorkCommitted, "the other buffer is in state %d", (int)Work(0));

    /* Work that kept its fence stays tracked until that fence ends */
    Setup(FALSE);
    CompletePreemption(0);
    Drop(0);
    HOST_CHECK_MSG(Work(0) == DxgkTrackedWorkCommitted, "work with a fence was released in state %d", (int)Work(0));

    /* A fixed fence stays */
    Setup(FALSE);
    CompletePreemption(0);
    RunWork();
    HOST_CHECK(RenewCount == 0);
    HOST_CHECK(Buffers[0].SubmissionFenceId == 1 && Buffers[1].SubmissionFenceId == 2);

    /* Work with GPU virtual addresses has no tracked buffer and holds its fence itself */
    Setup(TRUE);
    for (Index = 0; Index < RTL_NUMBER_OF(Packets); Index++)
    {
        RemoveEntryList(&Buffers[Index].ListEntry);
        Packets[Index].TrackerReservation = NULL;
        Packets[Index].TrackerOwnsDmaBuffer = FALSE;
        Packets[Index].VirtualAddressing = TRUE;
        Packets[Index].FenceIdentityReserved = TRUE;
        Packets[Index].FenceIdentityEpoch = 1;
    }
    CompletePreemption(0);
    for (Index = 0; Index < RTL_NUMBER_OF(Packets); Index++)
    {
        HOST_CHECK_MSG(DxgkpShadowReserveSubmissionFenceIdentity(&Adapter, 0, Index + 1), "preempted packet %u keeps its fence", Index);
        HOST_CHECK_MSG(!Packets[Index].FenceIdentityReserved, "preempted packet %u still holds a fence", Index);
    }
    if (!Packets[0].FenceIdentityReserved && !Packets[1].FenceIdentityReserved)
    {
        RunWork();
        HOST_CHECK_MSG(RenewCount == 2 && Wakes == 2, "%u fences renewed, the context was woken %u times", RenewCount, Wakes);
        for (Index = 0; Index < RTL_NUMBER_OF(Packets); Index++)
        {
            HOST_CHECK(Packets[Index].FenceIdentityReserved);
            HOST_CHECK(!DxgkpShadowReserveSubmissionFenceIdentity(&Adapter, 0, Packets[Index].SubmissionFenceId));
        }
    }

    /* The delay before a preemption starts once and ends when nothing waits any more */
    Setup(TRUE);
    State = VidSchEngineRunning;
    Wants = TRUE;
    VidSchpUpdatePreemptionTimer(&Engine);
    VidSchpUpdatePreemptionTimer(&Engine);
    HOST_CHECK_MSG(TimersSet == 1 && Engine.PreemptTimerArmed, "the timer was set %u times", TimersSet);
    Wants = FALSE;
    VidSchpUpdatePreemptionTimer(&Engine);
    HOST_CHECK(!Engine.PreemptTimerArmed);
    Wants = TRUE;
    Adapter.SchedulingCaps.PreemptionAware = 0;
    VidSchpUpdatePreemptionTimer(&Engine);
    HOST_CHECK_MSG(TimersSet == 1, "a driver without preemption support gets a request");
    return HOST_CHECK_DONE();
}
