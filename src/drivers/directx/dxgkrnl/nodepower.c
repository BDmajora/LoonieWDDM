/*
 * PROJECT:     LiberNT DirectX Graphics Kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Lets idle engines of the GPU save power, and has them back before they get work
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "dxgkrnl_private.h"
#include "vidmm.h"

#define NDEBUG
#include <debug.h>

/* The caller holds NodePowerLock */
static
VOID
DxgkpArmNodePowerTimerLocked(
    _Inout_ PDXGKRNL_ADAPTER Adapter,
    _In_ ULONGLONG Wait)
{
    LARGE_INTEGER DueTime;

    ASSERT(Wait != 0);
    ASSERT(!Adapter->NodePowerTimerArmed);
    Adapter->NodePowerTimerArmed = TRUE;
    DueTime.QuadPart = -(LONGLONG)Wait;
    KeSetTimer(&Adapter->NodePowerTimer, DueTime, &Adapter->NodePowerDpc);
}

static
BOOLEAN
DxgkpNodeWorks(
    _In_ PDXGKRNL_ADAPTER Adapter,
    _In_ ULONG Node)
{
    if (ReadAcquire(&Adapter->NodeStatistics[Node].ActiveCount) != 0)
        return TRUE;
    return Adapter->VidSchContext == NULL &&
           Adapter->NodeLastSubmittedFenceId[Node] != Adapter->NodeLastCompletedFenceId[Node];
}

static
VOID
NTAPI
DxgkpNodePowerDpc(
    _In_ PKDPC Dpc,
    _In_opt_ PVOID Context,
    _In_opt_ PVOID SystemArgument1,
    _In_opt_ PVOID SystemArgument2)
{
    PDXGKRNL_ADAPTER Adapter = Context;
    ULONGLONG Next = 0, Wait, Now;
    ULONG Node, Idle = 0;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);
    ASSERT(KeGetCurrentIrql() == DISPATCH_LEVEL);
    C_ASSERT(DXGK_MAX_TRACKED_NODES <= 32);

    KeAcquireSpinLockAtDpcLevel(&Adapter->NodePowerLock);
    Adapter->NodePowerTimerArmed = FALSE;
    Now = KeQueryInterruptTime();
    for (Node = 0; Node < DXGK_MAX_TRACKED_NODES && Adapter->NodePowerOpen; Node++)
    {
        if (DxgkNodePowerCoreExpire(&Adapter->NodePower[Node].Core, DxgkpNodeWorks(Adapter, Node), Now, &Wait))
        {
            KeClearEvent(&Adapter->NodePower[Node].ReadyEvent);
            Idle |= 1u << Node;
        }
        if (Wait != 0 && (Next == 0 || Wait < Next))
            Next = Wait;
    }
    if (Next != 0)
        DxgkpArmNodePowerTimerLocked(Adapter, Next);
    KeReleaseSpinLockFromDpcLevel(&Adapter->NodePowerLock);

    for (Node = 0; Idle != 0; Node++, Idle >>= 1)
    {
        if (Idle & 1)
            PoFxIdleComponent(Adapter->PoFxHandle, Adapter->NodePower[Node].Component, 0);
    }
}

/* The caller holds NodePowerLock, which this releases, and it has a use of the core that is not ready. Does not hold a call into the miniport. */
static
VOID
DxgkpWaitForPower(
    _Inout_ PDXGKRNL_ADAPTER Adapter,
    _Inout_ PDXGKRNL_NODE_POWER Power,
    _In_ DXGK_NODE_POWER_ACTION Action,
    _In_ KIRQL OldIrql)
{
    KeReleaseSpinLock(&Adapter->NodePowerLock, OldIrql);
    ASSERT(OldIrql <= APC_LEVEL);
    if (Action == DxgkNodePowerWait)
        KeWaitForSingleObject(&Power->ReadyEvent, Executive, KernelMode, FALSE, NULL);
    if (Action != DxgkNodePowerActivate)
        return;

    /* When the framework is being left, it brings the components back itself */
    if (ExAcquireRundownProtection(&Adapter->PowerHandleRundownRef))
    {
        PoFxActivateComponent(Adapter->PoFxHandle, Power->Component, 0);
        KeWaitForSingleObject(&Adapter->PowerComponents[Power->Component].ActiveEvent, Executive, KernelMode, FALSE, NULL);
        ExReleaseRundownProtection(&Adapter->PowerHandleRundownRef);
    }
    KeAcquireSpinLock(&Adapter->NodePowerLock, &OldIrql);
    DxgkNodePowerCoreReady(&Power->Core);
    KeSetEvent(&Power->ReadyEvent, IO_NO_INCREMENT, FALSE);
    KeReleaseSpinLock(&Adapter->NodePowerLock, OldIrql);
}

/*
 * Gives the node power for one submission. FALSE when that takes a wait, which the caller cannot do at DISPATCH_LEVEL.
 * With Counted, DxgkReleaseNodePower follows once the node counts the submission as work.
 */
BOOLEAN
DxgkUseNodePower(
    _Inout_ PDXGKRNL_ADAPTER Adapter,
    _In_ ULONG Node,
    _Out_ PBOOLEAN Counted)
{
    PDXGKRNL_NODE_POWER Power;
    DXGK_NODE_POWER_ACTION Action;
    KIRQL OldIrql;

    ASSERT(KeGetCurrentIrql() <= DISPATCH_LEVEL);
    *Counted = FALSE;
    if (Node >= DXGK_MAX_TRACKED_NODES)
        return TRUE;
    Power = &Adapter->NodePower[Node];
    KeAcquireSpinLock(&Adapter->NodePowerLock, &OldIrql);
    if (!Adapter->NodePowerOpen || Power->Component == DXGKP_POWER_COMPONENT_NONE)
    {
        KeReleaseSpinLock(&Adapter->NodePowerLock, OldIrql);
        return TRUE;
    }
    if (!Power->Core.Ready && OldIrql == DISPATCH_LEVEL)
    {
        KeReleaseSpinLock(&Adapter->NodePowerLock, OldIrql);
        return FALSE;
    }
    Action = DxgkNodePowerCoreAcquire(&Power->Core);
    *Counted = TRUE;
    if (!Adapter->NodePowerTimerArmed)
        DxgkpArmNodePowerTimerLocked(Adapter, DXGK_NODE_POWER_DELAY);
    DxgkpWaitForPower(Adapter, Power, Action, OldIrql);
    return TRUE;
}

/* An allocation was placed in the segment. On Windows 11 the memory has power for as long as it contains anything. */
VOID
DxgkUseSegmentPower(
    _Inout_ PDXGKRNL_ADAPTER Adapter,
    _Inout_ PDXGKRNL_NODE_POWER Power)
{
    KIRQL OldIrql;

    ASSERT(KeGetCurrentIrql() <= APC_LEVEL);
    KeAcquireSpinLock(&Adapter->NodePowerLock, &OldIrql);
    Power->Placed++;
    ASSERT(Power->Placed != 0);
    if (!Adapter->NodePowerOpen || Power->Component == DXGKP_POWER_COMPONENT_NONE)
    {
        KeReleaseSpinLock(&Adapter->NodePowerLock, OldIrql);
        return;
    }
    DxgkpWaitForPower(Adapter, Power, DxgkNodePowerCoreAcquire(&Power->Core), OldIrql);
}

VOID
DxgkReleaseSegmentPower(
    _Inout_ PDXGKRNL_ADAPTER Adapter,
    _Inout_ PDXGKRNL_NODE_POWER Power)
{
    ULONG Component = DXGKP_POWER_COMPONENT_NONE;
    KIRQL OldIrql;

    KeAcquireSpinLock(&Adapter->NodePowerLock, &OldIrql);
    ASSERT(Power->Placed != 0);
    Power->Placed--;
    if (Adapter->NodePowerOpen && Power->Component != DXGKP_POWER_COMPONENT_NONE && DxgkNodePowerCoreReleaseNow(&Power->Core))
    {
        KeClearEvent(&Power->ReadyEvent);
        if (ExAcquireRundownProtection(&Adapter->PowerHandleRundownRef))
            Component = Power->Component;
    }
    KeReleaseSpinLock(&Adapter->NodePowerLock, OldIrql);
    if (Component == DXGKP_POWER_COMPONENT_NONE)
        return;
    PoFxIdleComponent(Adapter->PoFxHandle, Component, 0);
    ExReleaseRundownProtection(&Adapter->PowerHandleRundownRef);
}

/* Before a time without calls into the miniport, in which the engines may still be needed. Returns the nodes to release. */
ULONG
DxgkHoldAllNodePower(
    _Inout_ PDXGKRNL_ADAPTER Adapter)
{
    ULONG Node, Held = 0;
    BOOLEAN Counted;

    PAGED_CODE();
    for (Node = 0; Node < DXGK_MAX_TRACKED_NODES; Node++)
    {
        (VOID)DxgkUseNodePower(Adapter, Node, &Counted);
        if (Counted)
            Held |= 1u << Node;
    }
    return Held;
}

VOID
DxgkReleaseHeldNodePower(
    _Inout_ PDXGKRNL_ADAPTER Adapter,
    _In_ ULONG Held)
{
    ULONG Node;

    for (Node = 0; Held != 0; Node++, Held >>= 1)
    {
        if (Held & 1)
            DxgkReleaseNodePower(Adapter, Node);
    }
}

VOID
DxgkInitializeSegmentPower(
    _Out_ PDXGKRNL_NODE_POWER Power)
{
    RtlZeroMemory(Power, sizeof(*Power));
    Power->Component = DXGKP_POWER_COMPONENT_NONE;
    KeInitializeEvent(&Power->ReadyEvent, NotificationEvent, FALSE);
}

VOID
DxgkReleaseNodePower(
    _Inout_ PDXGKRNL_ADAPTER Adapter,
    _In_ ULONG Node)
{
    KIRQL OldIrql;

    ASSERT(Node < DXGK_MAX_TRACKED_NODES);
    KeAcquireSpinLock(&Adapter->NodePowerLock, &OldIrql);
    if (Adapter->NodePower[Node].Core.Uses != 0)
        DxgkNodePowerCoreRelease(&Adapter->NodePower[Node].Core, KeQueryInterruptTime());
    KeReleaseSpinLock(&Adapter->NodePowerLock, OldIrql);
}

VOID
DxgkInitializeNodePower(
    _Out_ PDXGKRNL_ADAPTER Adapter)
{
    ULONG Node;

    KeInitializeSpinLock(&Adapter->NodePowerLock);
    KeInitializeTimer(&Adapter->NodePowerTimer);
    KeInitializeDpc(&Adapter->NodePowerDpc, DxgkpNodePowerDpc, Adapter);
    Adapter->NodePowerOpen = FALSE;
    Adapter->NodePowerTimerArmed = FALSE;
    for (Node = 0; Node < DXGK_MAX_TRACKED_NODES; Node++)
        KeInitializeEvent(&Adapter->NodePower[Node].ReadyEvent, NotificationEvent, FALSE);
}

/* No work reaches the engines before this returns. The framework has all components in F0 and does not manage them yet. */
VOID
DxgkStartNodePower(
    _Inout_ PDXGKRNL_ADAPTER Adapter)
{
    PDXGKRNL_SEGMENT Segments = Adapter->Segments;
    ULONG Filled[VIDMM_MAX_SEGMENTS];
    ULONG Node, Component, Segment;
    KIRQL OldIrql;

    PAGED_CODE();
    ASSERT(Adapter->PoFxHandle != NULL);
    ASSERT(Adapter->SegmentCount <= VIDMM_MAX_SEGMENTS);
    KeAcquireSpinLock(&Adapter->NodePowerLock, &OldIrql);
    ASSERT(!Adapter->NodePowerOpen);
    for (Node = 0; Node < DXGK_MAX_TRACKED_NODES; Node++)
    {
        RtlZeroMemory(&Adapter->NodePower[Node].Core, sizeof(Adapter->NodePower[Node].Core));
        KeClearEvent(&Adapter->NodePower[Node].ReadyEvent);
        Adapter->NodePower[Node].Component = DXGKP_POWER_COMPONENT_NONE;
    }
    for (Segment = 0; Segment < Adapter->SegmentCount; Segment++)
    {
        RtlZeroMemory(&Segments[Segment].Power.Core, sizeof(Segments[Segment].Power.Core));
        KeClearEvent(&Segments[Segment].Power.ReadyEvent);
        Segments[Segment].Power.Component = DXGKP_POWER_COMPONENT_NONE;
        Filled[Segment] = DXGKP_POWER_COMPONENT_NONE;
    }
    for (Component = 0; Component < Adapter->PowerComponentCount; Component++)
    {
        const DXGK_POWER_COMPONENT_MAPPING *Mapping = &Adapter->PowerComponents[Component].Info.ComponentMapping;

        if (Mapping->ComponentType == DXGK_POWER_COMPONENT_ENGINE && Mapping->EngineDesc.NodeIndex < DXGK_MAX_TRACKED_NODES)
            Adapter->NodePower[Mapping->EngineDesc.NodeIndex].Component = Component;
        /* Counts from 0 here, unlike every other segment identifier */
        if (Mapping->ComponentType == DXGK_POWER_COMPONENT_MEMORY && Mapping->MemoryDesc.SegmentID < Adapter->SegmentCount)
        {
            PDXGKRNL_NODE_POWER Power = &Segments[Mapping->MemoryDesc.SegmentID].Power;

            Power->Component = Component;
            Filled[Mapping->MemoryDesc.SegmentID] = Power->Placed != 0 ? Component : DXGKP_POWER_COMPONENT_NONE;
            if (Power->Placed == 0)
                continue;
            Power->Core.Uses = Power->Placed;
            Power->Core.Held = TRUE;
            Power->Core.Ready = TRUE;
            KeSetEvent(&Power->ReadyEvent, IO_NO_INCREMENT, FALSE);
        }
    }
    Adapter->NodePowerOpen = TRUE;
    KeReleaseSpinLock(&Adapter->NodePowerLock, OldIrql);
    for (Segment = 0; Segment < Adapter->SegmentCount; Segment++)
    {
        if (Filled[Segment] != DXGKP_POWER_COMPONENT_NONE)
            PoFxActivateComponent(Adapter->PoFxHandle, Filled[Segment], 0);
    }
}

/* The device takes no more work */
VOID
DxgkStopNodePower(
    _Inout_ PDXGKRNL_ADAPTER Adapter)
{
    KIRQL OldIrql;

    PAGED_CODE();
    KeAcquireSpinLock(&Adapter->NodePowerLock, &OldIrql);
    Adapter->NodePowerOpen = FALSE;
    KeReleaseSpinLock(&Adapter->NodePowerLock, OldIrql);
    KeCancelTimer(&Adapter->NodePowerTimer);
    KeFlushQueuedDpcs();
    Adapter->NodePowerTimerArmed = FALSE;
}
