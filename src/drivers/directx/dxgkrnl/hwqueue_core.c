/*
 * PROJECT:     LiberNT WDDM graphics kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Rules of hardware-accelerated GPU scheduling that need no adapter
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "hwqueue_core.h"

#define DXGK_HWQUEUE_QUANTUM            20000
#define DXGK_HWQUEUE_GRACE_PERIOD       10000
#define DXGK_HWQUEUE_PAGING_LEVEL       7

BOOLEAN
DxgkHwQueueCoreEnabled(
    _In_ ULONG Mode,
    _In_ ULONG DriverSupportState,
    _In_ BOOLEAN DdisPresent)
{
    /* TODO: INFO_NEEDED: experimental drivers and the default without HwSchMode are not measured */
    return Mode == DXGK_HWSCH_MODE_ON && DriverSupportState >= DXGK_FEATURE_SUPPORT_STABLE && DdisPresent;
}

VOID
DxgkHwQueueCorePriorityBands(
    _Out_ DXGKARG_SETUPPRIORITYBANDS *Bands)
{
    static const DXGKARG_SETUPPRIORITYBANDS Default =
    {
        {0, 0, 10000, 0},
        {50000, 50000, 10000, 20000},
        {20000, 20000, 30000, 50000},
        10
    };

    ASSERT(Bands != NULL);
    *Bands = Default;
}

static VOID
DxgkpHwQueueCoreFillProperties(
    _Out_ DXGKARG_SETCONTEXTSCHEDULINGPROPERTIES *Properties,
    _In_ DXGK_SCHEDULING_PRIORITY_BAND Band,
    _In_ INT Level)
{
    ASSERT(Properties != NULL);
    ASSERT(Band < DXGK_SCHEDULING_PRIORITY_BAND_COUNT);
    RtlZeroMemory(Properties, sizeof(*Properties));
    Properties->priorityBand = Band;
    Properties->realtimeBandPriorityLevel = Level;
    Properties->quantum = DXGK_HWQUEUE_QUANTUM;
    Properties->gracePeriodSamePriority = DXGK_HWQUEUE_GRACE_PERIOD;
}

NTSTATUS
DxgkHwQueueCoreContextProperties(
    _In_ LONG Priority,
    _Out_ DXGKARG_SETCONTEXTSCHEDULINGPROPERTIES *Properties)
{
    RtlZeroMemory(Properties, sizeof(*Properties));
    if (Priority < -7 || Priority > 7)
        return STATUS_INVALID_PARAMETER;
    DxgkpHwQueueCoreFillProperties(Properties, Priority == -7 ? DXGK_SCHEDULING_PRIORITY_BAND_IDLE : DXGK_SCHEDULING_PRIORITY_BAND_NORMAL, 0);
    return STATUS_SUCCESS;
}

VOID
DxgkHwQueueCorePagingProperties(
    _Out_ DXGKARG_SETCONTEXTSCHEDULINGPROPERTIES *Properties)
{
    DxgkpHwQueueCoreFillProperties(Properties, DXGK_SCHEDULING_PRIORITY_BAND_REALTIME, DXGK_HWQUEUE_PAGING_LEVEL);
}

/* OldestActiveFence is 0 when nothing runs; 0 comes back when nothing is known to be done. */
ULONG
DxgkHwQueueCoreCompletedFence(
    _In_ ULONG LastSubmittedFence,
    _In_ ULONG OldestActiveFence)
{
    return OldestActiveFence != 0 ? OldestActiveFence - 1 : LastSubmittedFence;
}
