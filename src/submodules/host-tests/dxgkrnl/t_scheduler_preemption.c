/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Higher-priority work preempts an engine, and the preempted work returns with new fences
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <ntddk.h>
#include "drivers/directx/dxgmms2/scheduler_core.c"
#include <hostrt.h>

#define LOW 0x1000
#define HIGH 0x2000
#define SYSTEM 0x3000
#define RENDER (DXGMMS2_SCHEDULER_ADMIT_PREFENCED | DXGMMS2_SCHEDULER_ADMIT_UNBOUND_FENCE | DXGMMS2_SCHEDULER_ADMIT_RENEW_FENCE | Addressing)
#define PAGING (DXGMMS2_SCHEDULER_ADMIT_PREFENCED | DXGMMS2_SCHEDULER_ADMIT_PAGING)

/* 0 or DXGMMS2_SCHEDULER_ADMIT_VIRTUAL */
static ULONG Addressing;
static DXGMMS2_SCHED_CORE Core;
static DXGMMS2_SCHED_PACKET Pool[32];
static ULONG LastFence;
static ULONG TotalPreemptions;

static VOID
Begin(VOID)
{
    RtlZeroMemory(Pool, sizeof(Pool));
    LastFence = 0;
    Dxgmms2SchedCoreInitialize(&Core);
    HOST_CHECK(Dxgmms2SchedCoreStart(&Core, 2) == STATUS_SUCCESS);
}

static ULONG
Admit(ULONG Index, ULONGLONG Owner, LONG Priority, ULONG Flags)
{
    DXGMMS2_SCHEDULER_ADMIT_INFO_V1 Info;
    ULONG Fence = 0;

    RtlZeroMemory(&Info, sizeof(Info));
    Info.PacketCookie = Index;
    Info.OwnerCookie = Owner;
    Info.Priority = Priority;
    Info.Flags = Flags;
    Info.SubmissionFenceId = ++LastFence;
    HOST_CHECK(Dxgmms2SchedCoreAdmit(&Core, &Info, &Pool[Index], &Fence) == STATUS_SUCCESS);
    return Fence;
}

/* Returns the packet that went to the hardware, 0 for none */
static ULONG
Dispatch(ULONG *Fence)
{
    DXGMMS2_SCHEDULER_CLAIM_V1 Claim;
    PDXGMMS2_SCHED_PACKET Failed;

    RtlZeroMemory(&Claim, sizeof(Claim));
    *Fence = 0;
    if (!Dxgmms2SchedCoreClaim(&Core, 0, &Claim))
        return 0;
    HOST_CHECK(Dxgmms2SchedCorePublishDispatch(&Core, 0, Claim.ClaimToken) == STATUS_SUCCESS);
    HOST_CHECK(Dxgmms2SchedCoreCompleteDispatch(&Core, 0, Claim.ClaimToken, STATUS_SUCCESS, &Failed) == STATUS_SUCCESS);
    HOST_CHECK(Failed == NULL);
    *Fence = Claim.SubmissionFenceId;
    return (ULONG)Claim.PacketCookie;
}

static VOID
ExpectDispatch(ULONG Index, ULONG Fence)
{
    ULONG Got;

    HOST_CHECK(Dispatch(&Got) == Index);
    HOST_CHECK(Got == Fence);
}

static NTSTATUS
Ready(ULONG Index)
{
    return Dxgmms2SchedCoreMarkReady(&Core, 0, Index);
}

static ULONG
Complete(ULONG Fence, ULONG *First)
{
    PDXGMMS2_SCHED_PACKET Retired[8];
    ULONG Count = Dxgmms2SchedCoreNotifyCompletion(&Core, 0, Fence, Retired, RTL_NUMBER_OF(Retired));

    *First = Count != 0 ? (ULONG)Retired[0]->PacketCookie : 0;
    return Count;
}

static ULONG
Preempt(VOID)
{
    PDXGMMS2_SCHED_PACKET Reset[8];
    ULONG Count;

    HOST_CHECK(Dxgmms2SchedCoreSetEngineState(&Core, 0, Dxgmms2EngineRunning, Dxgmms2EnginePreempting, NULL) == STATUS_SUCCESS);
    HOST_CHECK(!Dxgmms2SchedCoreWantsPreemption(&Core, 0));
    HOST_CHECK(Dxgmms2SchedCoreSetEngineState(&Core, 0, Dxgmms2EnginePreempting, Dxgmms2EnginePreempted, NULL) == STATUS_SUCCESS);
    Count = Dxgmms2SchedCoreResetDispatched(&Core, 0, Reset, RTL_NUMBER_OF(Reset));
    HOST_CHECK(Dxgmms2SchedCoreSetEngineState(&Core, 0, Dxgmms2EnginePreempted, Dxgmms2EngineIdle, NULL) == STATUS_SUCCESS);
    return Count;
}

static NTSTATUS
Renew(ULONG Index)
{
    NTSTATUS Status = Dxgmms2SchedCoreRenewFence(&Core, 0, Index, LastFence + 1);

    if (Status == STATUS_SUCCESS)
        LastFence++;
    return Status;
}

/* The fences and the order Windows 11 uses for six low-priority buffers and one high-priority buffer */
static VOID
TestWindowsOrder(VOID)
{
    ULONG Index, First;

    Begin();
    for (Index = 1; Index <= 6; Index++)
        Admit(Index, LOW, 0, RENDER);
    HOST_CHECK(Ready(1) == STATUS_SUCCESS);
    ExpectDispatch(1, 1);
    HOST_CHECK(Ready(2) == STATUS_SUCCESS);
    ExpectDispatch(2, 2);
    HOST_CHECK(Ready(3) == STATUS_SUCCESS);
    HOST_CHECK(!Dxgmms2SchedCoreWantsPreemption(&Core, 0));

    Admit(7, HIGH, 5, RENDER);
    HOST_CHECK(!Dxgmms2SchedCoreWantsPreemption(&Core, 0));
    HOST_CHECK(Ready(7) == STATUS_SUCCESS);
    HOST_CHECK(Dxgmms2SchedCoreWantsPreemption(&Core, 0));

    HOST_CHECK(Preempt() == 2);
    ExpectDispatch(7, 3);
    HOST_CHECK(Ready(1) == STATUS_DEVICE_BUSY);
    HOST_CHECK(Renew(1) == STATUS_SUCCESS);
    HOST_CHECK(Renew(2) == STATUS_SUCCESS);
    HOST_CHECK(Renew(2) == STATUS_INVALID_DEVICE_STATE);
    HOST_CHECK(Ready(2) == STATUS_DEVICE_BUSY);
    HOST_CHECK(Ready(1) == STATUS_SUCCESS);
    ExpectDispatch(1, 4);
    HOST_CHECK(!Dxgmms2SchedCoreWantsPreemption(&Core, 0));
    HOST_CHECK(Complete(3, &First) == 1 && First == 7);
    HOST_CHECK(Ready(2) == STATUS_SUCCESS);
    ExpectDispatch(2, 5);
    for (Index = 3; Index <= 6; Index++)
    {
        HOST_CHECK(Complete(Index + 1, &First) == 1 && First == Index - 2);
        HOST_CHECK(Ready(Index) == STATUS_SUCCESS);
        ExpectDispatch(Index, Index + 3);
    }
    HOST_CHECK(Complete(9, &First) == 2 && First == 5);
    HOST_CHECK(Dxgmms2SchedCoreIsIdle(&Core));
    HOST_CHECK(Core.Engines[0].State == Dxgmms2EngineIdle);
}

/* A preempted buffer that has no fence yet holds back neither the completion nor the start of other work */
static VOID
TestOthersPass(VOID)
{
    ULONG First, Fence;

    Begin();
    Admit(1, LOW, 0, RENDER);
    Admit(2, LOW, 0, RENDER);
    Admit(3, HIGH, 5, RENDER);
    Admit(4, HIGH, 5, RENDER);
    HOST_CHECK(Ready(1) == STATUS_SUCCESS);
    ExpectDispatch(1, 1);
    HOST_CHECK(Ready(2) == STATUS_SUCCESS);
    ExpectDispatch(2, 2);
    HOST_CHECK(Ready(3) == STATUS_SUCCESS);
    HOST_CHECK(Preempt() == 2);
    ExpectDispatch(3, 3);
    HOST_CHECK(Complete(3, &First) == 1 && First == 3);
    HOST_CHECK(Dispatch(&Fence) == 0);
    HOST_CHECK(Ready(4) == STATUS_SUCCESS);
    ExpectDispatch(4, 4);
    HOST_CHECK(Complete(4, &First) == 1 && First == 4);
    HOST_CHECK(Renew(1) == STATUS_SUCCESS);
    HOST_CHECK(Renew(2) == STATUS_SUCCESS);
    HOST_CHECK(Ready(1) == STATUS_SUCCESS);
    ExpectDispatch(1, 5);
    HOST_CHECK(Complete(0, &First) == 0);
    HOST_CHECK(Complete(5, &First) == 1 && First == 1);
    HOST_CHECK(Ready(2) == STATUS_SUCCESS);
    ExpectDispatch(2, 6);
    HOST_CHECK(Complete(6, &First) == 1 && First == 2);
    HOST_CHECK(Dxgmms2SchedCoreIsIdle(&Core));
}

/* Paging work is resubmitted first and keeps its fence */
static VOID
TestPagingKeepsFence(VOID)
{
    ULONG First;

    Begin();
    Admit(1, LOW, 0, RENDER);
    HOST_CHECK(Ready(1) == STATUS_SUCCESS);
    ExpectDispatch(1, 1);
    Admit(2, SYSTEM, 0, PAGING);
    ExpectDispatch(2, 2);
    Admit(3, HIGH, 5, RENDER);
    HOST_CHECK(Ready(3) == STATUS_SUCCESS);
    HOST_CHECK(Preempt() == 2);
    ExpectDispatch(2, 2);
    ExpectDispatch(3, 3);
    HOST_CHECK(Renew(1) == STATUS_SUCCESS);
    HOST_CHECK(Ready(1) == STATUS_SUCCESS);
    HOST_CHECK(Complete(3, &First) == 2 && First == 2);
    ExpectDispatch(1, 4);
    HOST_CHECK(Complete(4, &First) == 1 && First == 1);
    HOST_CHECK(Dxgmms2SchedCoreIsIdle(&Core));
}

/* New fences fit around a paging packet whose fence is already in its commands */
static VOID
TestRenewAroundPaging(VOID)
{
    ULONG First;

    Begin();
    Admit(1, LOW, 0, RENDER);
    Admit(2, LOW, 0, RENDER);
    HOST_CHECK(Ready(1) == STATUS_SUCCESS);
    ExpectDispatch(1, 1);
    HOST_CHECK(Ready(2) == STATUS_SUCCESS);
    ExpectDispatch(2, 2);
    Admit(3, HIGH, 5, RENDER);
    HOST_CHECK(Ready(3) == STATUS_SUCCESS);
    Admit(4, LOW, 0, RENDER);
    HOST_CHECK(Preempt() == 2);
    ExpectDispatch(3, 3);
    HOST_CHECK(Ready(4) == STATUS_DEVICE_BUSY);
    HOST_CHECK(Admit(5, SYSTEM, 0, PAGING) == 4);
    HOST_CHECK(Renew(1) == STATUS_SUCCESS);
    HOST_CHECK(Renew(2) == STATUS_SUCCESS);
    ExpectDispatch(5, 4);
    HOST_CHECK(Complete(4, &First) == 2 && First == 3);
    HOST_CHECK(Ready(1) == STATUS_SUCCESS);
    ExpectDispatch(1, 5);
    HOST_CHECK(Ready(2) == STATUS_SUCCESS);
    ExpectDispatch(2, 6);
    HOST_CHECK(Complete(6, &First) == 2 && First == 1);
    HOST_CHECK(Ready(4) == STATUS_SUCCESS);
    ExpectDispatch(4, 7);
    HOST_CHECK(Complete(7, &First) == 1 && First == 4);
    HOST_CHECK(Dxgmms2SchedCoreIsIdle(&Core));
}

/* Equal priority, paging on the engine and a free hardware slot never cause a preemption */
static VOID
TestNoPreemption(VOID)
{
    Begin();
    Admit(1, LOW, 1, RENDER);
    HOST_CHECK(Ready(1) == STATUS_SUCCESS);
    ExpectDispatch(1, 1);
    Admit(2, HIGH, 5, RENDER);
    HOST_CHECK(Ready(2) == STATUS_SUCCESS);
    HOST_CHECK(!Dxgmms2SchedCoreWantsPreemption(&Core, 0));
    ExpectDispatch(2, 2);
    Admit(3, HIGH + 1, 5, RENDER);
    HOST_CHECK(Ready(3) == STATUS_SUCCESS);
    HOST_CHECK(!Dxgmms2SchedCoreWantsPreemption(&Core, 0));
    Admit(4, HIGH + 2, 6, RENDER);
    HOST_CHECK(Ready(4) == STATUS_SUCCESS);
    HOST_CHECK(Dxgmms2SchedCoreWantsPreemption(&Core, 0));
    HOST_CHECK(!Dxgmms2SchedCoreWantsPreemption(&Core, 1));

    Begin();
    Admit(1, SYSTEM, 0, PAGING);
    ExpectDispatch(1, 1);
    Admit(2, SYSTEM, 0, PAGING);
    ExpectDispatch(2, 2);
    Admit(3, HIGH, 5, RENDER);
    HOST_CHECK(Ready(3) == STATUS_SUCCESS);
    HOST_CHECK(!Dxgmms2SchedCoreWantsPreemption(&Core, 0));
}

/* A context that goes away takes its preempted work with it, with or without a new fence */
static VOID
TestCancelPreempted(VOID)
{
    PDXGMMS2_SCHED_PACKET Cancelled[8];
    ULONG First;

    Begin();
    Admit(1, LOW, 0, RENDER);
    Admit(2, LOW, 0, RENDER);
    Admit(3, LOW, 0, RENDER);
    HOST_CHECK(Ready(1) == STATUS_SUCCESS);
    ExpectDispatch(1, 1);
    HOST_CHECK(Ready(2) == STATUS_SUCCESS);
    ExpectDispatch(2, 2);
    Admit(4, HIGH, 5, RENDER);
    Admit(5, HIGH, 5, RENDER);
    HOST_CHECK(Ready(4) == STATUS_SUCCESS);
    HOST_CHECK(Preempt() == 2);
    HOST_CHECK(Renew(1) == STATUS_SUCCESS);
    HOST_CHECK(Dxgmms2SchedCoreCancelOwner(&Core, LOW, Cancelled, RTL_NUMBER_OF(Cancelled)) == 3);
    ExpectDispatch(4, 3);
    HOST_CHECK(Ready(5) == STATUS_SUCCESS);
    ExpectDispatch(5, 4);
    HOST_CHECK(Complete(4, &First) == 2 && First == 4);
    HOST_CHECK(Dxgmms2SchedCoreIsIdle(&Core));
}

static VOID
CheckQueue(VOID)
{
    PLIST_ENTRY Entry, Other;
    ULONG Fence = 0, Count = 0;
    BOOLEAN Waiting = FALSE;

    for (Entry = Core.Engines[0].RunQueue.Flink; Entry != &Core.Engines[0].RunQueue; Entry = Entry->Flink)
    {
        PDXGMMS2_SCHED_PACKET Packet = CONTAINING_RECORD(Entry, DXGMMS2_SCHED_PACKET, Entry);

        HOST_CHECK_MSG(Packet->SubmissionFenceId > Fence, "fence %u follows %u", Packet->SubmissionFenceId, Fence);
        HOST_CHECK_MSG(!Packet->Dispatched || !Waiting, "a waiting packet is ahead of the hardware's");
        Waiting |= !Packet->Dispatched;
        Fence = Packet->SubmissionFenceId;
        Count++;
        for (Other = Entry->Flink; Other != &Core.Engines[0].RunQueue; Other = Other->Flink)
            HOST_CHECK(CONTAINING_RECORD(Other, DXGMMS2_SCHED_PACKET, Entry)->OwnerCookie != Packet->OwnerCookie ||
                       CONTAINING_RECORD(Other, DXGMMS2_SCHED_PACKET, Entry)->AdmitSequence > Packet->AdmitSequence);
    }
    HOST_CHECK(Fence <= LastFence);
    for (Entry = Core.Engines[0].PreemptedList.Flink; Entry != &Core.Engines[0].PreemptedList; Entry = Entry->Flink)
        Count++;
    HOST_CHECK(Count == Core.TotalPackets && Count == Core.Engines[0].PendingPacketCount);
}

/* Contexts, priorities, paging, preemptions and completions in random order */
static VOID
TestRandom(ULONG Seed)
{
    ULONG Next[4] = {0}, Admitted = 0, Finished = 0, Step, Index, Fence, First, LastDispatched = 0, Got;
    ULONG Owner[RTL_NUMBER_OF(Pool)], Preemptions = 0;
    BOOLEAN Done[RTL_NUMBER_OF(Pool)] = {0};
    PLIST_ENTRY Entry;

    Begin();
    srand(Seed);
    for (Step = 0; Finished < RTL_NUMBER_OF(Pool) - 1 && Step < 100000; Step++)
    {
        if (Dxgmms2SchedCoreWantsPreemption(&Core, 0) && rand() % 2 == 0)
        {
            HOST_CHECK(Preempt() == DXGMMS2_SCHED_MAX_DISPATCHED);
            Preemptions++;
            CheckQueue();
        }
        switch (rand() % 6)
        {
            case 0:
                if (Admitted == RTL_NUMBER_OF(Pool) - 1)
                    break;
                Index = ++Admitted;
                Owner[Index] = rand() % 4;
                Admit(Index, SYSTEM + Owner[Index], Owner[Index] * 2, Owner[Index] == 0 ? PAGING : RENDER);
                break;
            case 1:
            case 2:
                for (Index = 0; Index < 8; Index++)
                    (VOID)Ready(1 + rand() % (RTL_NUMBER_OF(Pool) - 1));
                break;
            case 3:
                Index = Dispatch(&Fence);
                if (Index == 0)
                    break;
                HOST_CHECK_MSG(Fence > LastDispatched || Owner[Index] == 0, "seed %u: fence %u after %u", Seed, Fence, LastDispatched);
                if (Fence > LastDispatched)
                    LastDispatched = Fence;
                break;
            case 4:
                if (rand() % 6 != 0)
                    break;
                Entry = Core.Engines[0].RunQueue.Flink;
                if (Entry == &Core.Engines[0].RunQueue || !CONTAINING_RECORD(Entry, DXGMMS2_SCHED_PACKET, Entry)->Dispatched)
                    break;
                Got = Complete(CONTAINING_RECORD(Entry, DXGMMS2_SCHED_PACKET, Entry)->SubmissionFenceId, &First);
                HOST_CHECK(Got == 1);
                HOST_CHECK_MSG(!Done[First], "seed %u: packet %u ends twice", Seed, First);
                HOST_CHECK_MSG(First > Next[Owner[First]], "seed %u: packet %u of context %u ends after %u", Seed, First, Owner[First], Next[Owner[First]]);
                Next[Owner[First]] = First;
                Done[First] = TRUE;
                Finished++;
                break;
            default:
                for (Index = 1; Index < RTL_NUMBER_OF(Pool); Index++)
                {
                    if (rand() % 3 == 0)
                        (VOID)Renew(Index);
                }
                break;
        }
        CheckQueue();
    }
    HOST_CHECK_MSG(Finished == RTL_NUMBER_OF(Pool) - 1, "seed %u: %u packets ended", Seed, Finished);
    HOST_CHECK(Dxgmms2SchedCoreIsIdle(&Core));
    TotalPreemptions += Preemptions;
}

int
main(void)
{
    ULONG Seed;

    for (Addressing = 0; Addressing <= DXGMMS2_SCHEDULER_ADMIT_VIRTUAL; Addressing += DXGMMS2_SCHEDULER_ADMIT_VIRTUAL)
    {
        TotalPreemptions = 0;
        TestWindowsOrder();
        TestOthersPass();
        TestPagingKeepsFence();
        TestRenewAroundPaging();
        TestNoPreemption();
        TestCancelPreempted();
        for (Seed = 1; Seed <= 3000; Seed++)
            TestRandom(Seed);
        HOST_CHECK_MSG(TotalPreemptions > 300, "only %u preemptions", TotalPreemptions);
    }
    return HOST_CHECK_DONE();
}
