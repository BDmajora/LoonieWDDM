/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Hardware scheduling: when it is on, its bands and its completed fence, as measured on Windows 11
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <ntddk.h>
#include "drivers/directx/dxgkrnl/hwqueue_core.c"
#include <hostrt.h>

static VOID
test_enabled(VOID)
{
    HOST_CHECK(DxgkHwQueueCoreEnabled(2, DXGK_FEATURE_SUPPORT_STABLE, TRUE));
    HOST_CHECK(DxgkHwQueueCoreEnabled(2, DXGK_FEATURE_SUPPORT_ALWAYS_ON, TRUE));
    HOST_CHECK(!DxgkHwQueueCoreEnabled(2, DXGK_FEATURE_SUPPORT_STABLE, FALSE));
    HOST_CHECK(!DxgkHwQueueCoreEnabled(2, DXGK_FEATURE_SUPPORT_ALWAYS_OFF, TRUE));
    HOST_CHECK(!DxgkHwQueueCoreEnabled(1, DXGK_FEATURE_SUPPORT_STABLE, TRUE));
    HOST_CHECK(!DxgkHwQueueCoreEnabled(0, DXGK_FEATURE_SUPPORT_STABLE, TRUE));
}

static VOID
test_bands(VOID)
{
    static const UINT64 Expected[4][3] = {{0, 50000, 20000}, {0, 50000, 20000}, {10000, 10000, 30000}, {0, 20000, 50000}};
    DXGKARG_SETUPPRIORITYBANDS Bands;
    ULONG Band;

    DxgkHwQueueCorePriorityBands(&Bands);
    for (Band = 0; Band < RTL_NUMBER_OF(Expected); Band++)
    {
        HOST_CHECK(Bands.gracePeriodForBand[Band] == Expected[Band][0]);
        HOST_CHECK(Bands.processQuantumForBand[Band] == Expected[Band][1]);
        HOST_CHECK(Bands.processGracePeriodForBand[Band] == Expected[Band][2]);
    }
    HOST_CHECK(Bands.targetNormalBandPercentage == 10);
}

static VOID
test_priorities(VOID)
{
    DXGKARG_SETCONTEXTSCHEDULINGPROPERTIES Properties;
    LONG Priority;

    for (Priority = -9; Priority <= 33; Priority++)
    {
        BOOLEAN Good = Priority >= -7 && Priority <= 7;

        HOST_CHECK(DxgkHwQueueCoreContextProperties(Priority, &Properties) == (Good ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER));
        if (!Good)
            continue;
        HOST_CHECK(Properties.priorityBand == (Priority == -7 ? DXGK_SCHEDULING_PRIORITY_BAND_IDLE : DXGK_SCHEDULING_PRIORITY_BAND_NORMAL));
        HOST_CHECK(Properties.realtimeBandPriorityLevel == 0);
        HOST_CHECK(Properties.inProcessPriority == 0);
        HOST_CHECK(Properties.quantum == 20000);
        HOST_CHECK(Properties.gracePeriodSamePriority == 10000);
        HOST_CHECK(Properties.gracePeriodLowerPriority == 0);
    }
    DxgkHwQueueCorePagingProperties(&Properties);
    HOST_CHECK(Properties.priorityBand == DXGK_SCHEDULING_PRIORITY_BAND_REALTIME);
    HOST_CHECK(Properties.realtimeBandPriorityLevel == 7);
    HOST_CHECK(Properties.inProcessPriority == 0);
    HOST_CHECK(Properties.quantum == 20000);
    HOST_CHECK(Properties.gracePeriodSamePriority == 10000);
    HOST_CHECK(Properties.gracePeriodLowerPriority == 0);
}

/* An engine is done only up to the packet before the oldest one that still runs */
static VOID
test_completed(VOID)
{
    HOST_CHECK(DxgkHwQueueCoreCompletedFence(9, 0) == 9);
    HOST_CHECK(DxgkHwQueueCoreCompletedFence(9, 5) == 4);
    HOST_CHECK(DxgkHwQueueCoreCompletedFence(9, 9) == 8);
    HOST_CHECK(DxgkHwQueueCoreCompletedFence(0, 0) == 0);
    /* 0 is no fence: before the first one nothing is known to be done */
    HOST_CHECK(DxgkHwQueueCoreCompletedFence(1, 1) == 0);
    HOST_CHECK(DxgkHwQueueCoreCompletedFence(3, 1) == 0);
    HOST_CHECK(DxgkHwQueueCoreCompletedFence(3, 0xFFFFFFFE) == 0xFFFFFFFD);
}

int
main(void)
{
    test_enabled();
    test_bands();
    test_priorities();
    test_completed();
    return HOST_CHECK_DONE();
}
