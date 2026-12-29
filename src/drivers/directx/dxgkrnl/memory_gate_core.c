/*
 * PROJECT:     LiberNT DirectX Graphics Kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Keeps the work of a device off the GPU while memory it asked to keep resident is swapped out
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "memory_gate_core.h"

static BOOLEAN
DxgkpMemoryGateOpenLocked(
    _In_ PDXGK_MEMORY_GATE Gate)
{
    ASSERT(Gate->Running >= 0);
    ASSERT(Gate->Holds >= 0);
    ASSERT(Gate->Missing >= 0);
    return Gate->Holds == 0 && Gate->Missing == 0;
}

static VOID
DxgkpMemoryGateEnterLocked(
    _Inout_ PDXGK_MEMORY_GATE Gate)
{
    ASSERT(Gate->Running >= 0);
    ASSERT(Gate->Running < MAXLONG);
    if (Gate->Running++ == 0)
        KeClearEvent(&Gate->Idle);
}

static VOID
DxgkpMemoryGateLeaveLocked(
    _Inout_ PDXGK_MEMORY_GATE Gate)
{
    ASSERT(Gate->Running > 0);
    if (--Gate->Running == 0)
        KeSetEvent(&Gate->Idle, IO_NO_INCREMENT, FALSE);
}

VOID
DxgkMemoryGateInitialize(
    _Out_ PDXGK_MEMORY_GATE Gate)
{
    KeInitializeSpinLock(&Gate->Lock);
    InitializeListHead(&Gate->Waiters);
    KeInitializeEvent(&Gate->Idle, NotificationEvent, TRUE);
    Gate->Running = 0;
    Gate->Holds = 0;
    Gate->Missing = 0;
}

BOOLEAN
DxgkMemoryGateEnter(
    _Inout_ PDXGK_MEMORY_GATE Gate,
    _Inout_ PDXGK_MEMORY_GATE_WAITER Waiter,
    _Out_ PBOOLEAN Queued)
{
    BOOLEAN Entered = TRUE;
    KIRQL OldIrql;

    *Queued = FALSE;
    KeAcquireSpinLock(&Gate->Lock, &OldIrql);
    ASSERT(!Waiter->Waiting || !Waiter->Granted);
    if (Waiter->Granted)
    {
        ASSERT(Gate->Running > 0);
        Waiter->Granted = FALSE;
    }
    else if (!Waiter->Waiting && DxgkpMemoryGateOpenLocked(Gate))
    {
        DxgkpMemoryGateEnterLocked(Gate);
    }
    else
    {
        Entered = FALSE;
        if (!Waiter->Waiting)
        {
            Waiter->Waiting = TRUE;
            InsertTailList(&Gate->Waiters, &Waiter->Entry);
            *Queued = TRUE;
        }
    }
    KeReleaseSpinLock(&Gate->Lock, OldIrql);
    return Entered;
}

VOID
DxgkMemoryGateLeave(
    _Inout_ PDXGK_MEMORY_GATE Gate)
{
    KIRQL OldIrql;

    KeAcquireSpinLock(&Gate->Lock, &OldIrql);
    DxgkpMemoryGateLeaveLocked(Gate);
    KeReleaseSpinLock(&Gate->Lock, OldIrql);
}

VOID
DxgkMemoryGateReturnGrant(
    _Inout_ PDXGK_MEMORY_GATE Gate,
    _Inout_ PDXGK_MEMORY_GATE_WAITER Waiter)
{
    KIRQL OldIrql;

    KeAcquireSpinLock(&Gate->Lock, &OldIrql);
    if (Waiter->Granted)
    {
        ASSERT(!Waiter->Waiting);
        Waiter->Granted = FALSE;
        DxgkpMemoryGateLeaveLocked(Gate);
    }
    KeReleaseSpinLock(&Gate->Lock, OldIrql);
}

BOOLEAN
DxgkMemoryGateCancel(
    _Inout_ PDXGK_MEMORY_GATE Gate,
    _Inout_ PDXGK_MEMORY_GATE_WAITER Waiter)
{
    BOOLEAN WasWaiting;
    KIRQL OldIrql;

    KeAcquireSpinLock(&Gate->Lock, &OldIrql);
    WasWaiting = Waiter->Waiting;
    if (WasWaiting)
    {
        ASSERT(!Waiter->Granted);
        RemoveEntryList(&Waiter->Entry);
        Waiter->Waiting = FALSE;
    }
    KeReleaseSpinLock(&Gate->Lock, OldIrql);
    return WasWaiting;
}

VOID
DxgkMemoryGateHold(
    _Inout_ PDXGK_MEMORY_GATE Gate)
{
    KIRQL OldIrql;

    KeAcquireSpinLock(&Gate->Lock, &OldIrql);
    ASSERT(Gate->Holds >= 0);
    ASSERT(Gate->Holds < MAXLONG);
    Gate->Holds++;
    KeReleaseSpinLock(&Gate->Lock, OldIrql);
}

NTSTATUS
DxgkMemoryGateWaitIdle(
    _Inout_ PDXGK_MEMORY_GATE Gate,
    _In_ ULONG TimeoutMs)
{
    LARGE_INTEGER Timeout;

    ASSERT(KeGetCurrentIrql() <= APC_LEVEL);
    ASSERT(ReadAcquire(&Gate->Holds) > 0);
    Timeout.QuadPart = -(LONGLONG)TimeoutMs * 10000LL;
    return KeWaitForSingleObject(&Gate->Idle, Executive, KernelMode, FALSE, &Timeout);
}

BOOLEAN
DxgkMemoryGateRelease(
    _Inout_ PDXGK_MEMORY_GATE Gate)
{
    BOOLEAN Wake;
    KIRQL OldIrql;

    KeAcquireSpinLock(&Gate->Lock, &OldIrql);
    ASSERT(Gate->Holds > 0);
    Gate->Holds--;
    Wake = DxgkpMemoryGateOpenLocked(Gate) && !IsListEmpty(&Gate->Waiters);
    KeReleaseSpinLock(&Gate->Lock, OldIrql);
    return Wake;
}

VOID
DxgkMemoryGateAddMissing(
    _Inout_ PDXGK_MEMORY_GATE Gate)
{
    KIRQL OldIrql;

    KeAcquireSpinLock(&Gate->Lock, &OldIrql);
    ASSERT(Gate->Missing >= 0);
    ASSERT(Gate->Missing < MAXLONG);
    Gate->Missing++;
    KeReleaseSpinLock(&Gate->Lock, OldIrql);
}

BOOLEAN
DxgkMemoryGateRemoveMissing(
    _Inout_ PDXGK_MEMORY_GATE Gate)
{
    BOOLEAN Wake;
    KIRQL OldIrql;

    KeAcquireSpinLock(&Gate->Lock, &OldIrql);
    ASSERT(Gate->Missing > 0);
    Gate->Missing--;
    Wake = DxgkpMemoryGateOpenLocked(Gate) && !IsListEmpty(&Gate->Waiters);
    KeReleaseSpinLock(&Gate->Lock, OldIrql);
    return Wake;
}

BOOLEAN
DxgkMemoryGateIsMissing(
    _Inout_ PDXGK_MEMORY_GATE Gate)
{
    BOOLEAN Missing;
    KIRQL OldIrql;

    KeAcquireSpinLock(&Gate->Lock, &OldIrql);
    ASSERT(Gate->Missing >= 0);
    Missing = Gate->Missing != 0;
    KeReleaseSpinLock(&Gate->Lock, OldIrql);
    return Missing;
}

PDXGK_MEMORY_GATE_WAITER
DxgkMemoryGateGrantNext(
    _Inout_ PDXGK_MEMORY_GATE Gate,
    _In_ BOOLEAN Force)
{
    PDXGK_MEMORY_GATE_WAITER Waiter = NULL;
    KIRQL OldIrql;

    KeAcquireSpinLock(&Gate->Lock, &OldIrql);
    if ((Force || DxgkpMemoryGateOpenLocked(Gate)) && !IsListEmpty(&Gate->Waiters))
    {
        Waiter = CONTAINING_RECORD(RemoveHeadList(&Gate->Waiters), DXGK_MEMORY_GATE_WAITER, Entry);
        ASSERT(Waiter->Waiting);
        ASSERT(!Waiter->Granted);
        Waiter->Waiting = FALSE;
        Waiter->Granted = TRUE;
        DxgkpMemoryGateEnterLocked(Gate);
    }
    KeReleaseSpinLock(&Gate->Lock, OldIrql);
    return Waiter;
}
