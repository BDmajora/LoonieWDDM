/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Packets of hardware queues retire one by one, in whatever order their queues finish
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <ntddk.h>
#include "drivers/directx/dxgmms2/scheduler_core.c"
#include <hostrt.h>

#define FIRST 0x1000
#define SECOND 0x2000
#define DEPTH 4
#define RENDER (DXGMMS2_SCHEDULER_ADMIT_PREFENCED | DXGMMS2_SCHEDULER_ADMIT_UNBOUND_FENCE | DXGMMS2_SCHEDULER_ADMIT_RENEW_FENCE | DXGMMS2_SCHEDULER_ADMIT_VIRTUAL)

static DXGMMS2_SCHED_CORE Core;
static DXGMMS2_SCHED_PACKET Pool[16];

static VOID
Begin(VOID)
{
    RtlZeroMemory(Pool, sizeof(Pool));
    Dxgmms2SchedCoreInitialize(&Core);
    HOST_CHECK(Dxgmms2SchedCoreStart(&Core, 2) == STATUS_SUCCESS);
    HOST_CHECK(Dxgmms2SchedCoreUseHardwareQueues(&Core, 0, DEPTH) == STATUS_SUCCESS);
}

static VOID
Admit(ULONG Index, ULONGLONG Owner, LONG Priority)
{
    DXGMMS2_SCHEDULER_ADMIT_INFO_V1 Info;
    ULONG Fence;

    RtlZeroMemory(&Info, sizeof(Info));
    Info.PacketCookie = Index;
    Info.OwnerCookie = Owner;
    Info.Priority = Priority;
    Info.Flags = RENDER;
    Info.SubmissionFenceId = Index;
    HOST_CHECK(Dxgmms2SchedCoreAdmit(&Core, &Info, &Pool[Index], &Fence) == STATUS_SUCCESS);
}

static ULONG
Claim(ULONGLONG *Token)
{
    DXGMMS2_SCHEDULER_CLAIM_V1 Args;

    RtlZeroMemory(&Args, sizeof(Args));
    if (!Dxgmms2SchedCoreClaim(&Core, 0, &Args))
        return 0;
    *Token = Args.ClaimToken;
    HOST_CHECK(Dxgmms2SchedCorePublishDispatch(&Core, 0, Args.ClaimToken) == STATUS_SUCCESS);
    return (ULONG)Args.PacketCookie;
}

static VOID
Commit(ULONGLONG Token, NTSTATUS Status)
{
    PDXGMMS2_SCHED_PACKET Failed;

    HOST_CHECK(Dxgmms2SchedCoreCompleteDispatch(&Core, 0, Token, Status, &Failed) == STATUS_SUCCESS);
    HOST_CHECK(Failed == NULL);
}

static VOID
Run(ULONG Index, ULONGLONG Owner)
{
    ULONGLONG Token = 0;

    Admit(Index, Owner, 0);
    HOST_CHECK(Dxgmms2SchedCoreMarkReady(&Core, 0, Index) == STATUS_SUCCESS);
    HOST_CHECK(Claim(&Token) == Index);
    Commit(Token, STATUS_SUCCESS);
}

/* Returns the retired packets as a mask */
static ULONG
Sweep(ULONG Fence)
{
    PDXGMMS2_SCHED_PACKET Retired[16];
    ULONG Count = Dxgmms2SchedCoreNotifyCompletion(&Core, 0, Fence, Retired, RTL_NUMBER_OF(Retired));
    ULONG Mask = 0;

    while (Count != 0)
        Mask |= 1 << Retired[--Count]->PacketCookie;
    return Mask;
}

static ULONG
Finish(ULONG Index)
{
    HOST_CHECK(Dxgmms2SchedCoreFinishPacket(&Core, 0, Index) == STATUS_SUCCESS);
    return Sweep(0);
}

static VOID
test_order(VOID)
{
    Begin();
    Run(1, FIRST);
    Run(2, SECOND);
    Run(3, SECOND);
    HOST_CHECK(Sweep(3) == 0);
    HOST_CHECK(Finish(2) == 1 << 2);
    HOST_CHECK(Finish(3) == 1 << 3);
    HOST_CHECK(!Dxgmms2SchedCoreIsIdle(&Core));
    HOST_CHECK(Finish(1) == 1 << 1);
    HOST_CHECK(Dxgmms2SchedCoreIsIdle(&Core));
    HOST_CHECK(Dxgmms2SchedCoreFinishPacket(&Core, 0, 1) == STATUS_NOT_FOUND);
}

static VOID
test_depth(VOID)
{
    ULONGLONG Token;
    ULONG Index;

    Begin();
    for (Index = 1; Index <= DEPTH; Index++)
        Run(Index, FIRST);
    Admit(DEPTH + 1, SECOND, 7);
    HOST_CHECK(Dxgmms2SchedCoreMarkReady(&Core, 0, DEPTH + 1) == STATUS_SUCCESS);
    HOST_CHECK(Claim(&Token) == 0);
    HOST_CHECK(!Dxgmms2SchedCoreWantsPreemption(&Core, 0));
    HOST_CHECK(Finish(1) == 1 << 1);
    HOST_CHECK(Claim(&Token) == DEPTH + 1);
    Commit(Token, STATUS_SUCCESS);
}

/* The queue can reach its fence before the driver's submission call returns */
static VOID
test_early_finish(VOID)
{
    ULONGLONG Token = 0;

    Begin();
    Run(1, FIRST);
    Admit(2, SECOND, 0);
    HOST_CHECK(Dxgmms2SchedCoreFinishPacket(&Core, 0, 2) == STATUS_INVALID_DEVICE_STATE);
    HOST_CHECK(Dxgmms2SchedCoreMarkReady(&Core, 0, 2) == STATUS_SUCCESS);
    HOST_CHECK(Claim(&Token) == 2);
    HOST_CHECK(Finish(2) == 0);
    Commit(Token, STATUS_SUCCESS);
    HOST_CHECK(Sweep(0) == 1 << 2);
    HOST_CHECK(Finish(1) == 1 << 1);
}

/* A submission the driver refused never reaches its fence and ends after the work before it */
static VOID
test_refused(VOID)
{
    ULONGLONG Token = 0;

    Begin();
    Run(1, FIRST);
    Admit(2, SECOND, 0);
    HOST_CHECK(Dxgmms2SchedCoreMarkReady(&Core, 0, 2) == STATUS_SUCCESS);
    HOST_CHECK(Claim(&Token) == 2);
    Commit(Token, STATUS_INVALID_PARAMETER);
    HOST_CHECK(Sweep(0) == 0);
    HOST_CHECK(Finish(1) == (1 << 1 | 1 << 2));
    HOST_CHECK(Dxgmms2SchedCoreIsIdle(&Core));
}

int
main(void)
{
    test_order();
    test_depth();
    test_early_finish();
    test_refused();
    return HOST_CHECK_DONE();
}
