/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Hardware flip queue: when a flip is due, and the driver's log, as Microsoft documents them
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <ntddk.h>
#include "drivers/directx/dxgkrnl/flipqueue_core.c"
#include <hostrt.h>

static VOID
test_targets(VOID)
{
    HOST_CHECK(DxgkFlipQueueCoreTarget(0, 4, 100) == 0);
    HOST_CHECK(DxgkFlipQueueCoreTarget(10000, 0, 100) == 9950);
    HOST_CHECK(DxgkFlipQueueCoreTarget(10000, 1, 100) == 10050);
    HOST_CHECK(DxgkFlipQueueCoreTarget(10000, 2, 100) == 10150);
    HOST_CHECK(DxgkFlipQueueCoreTarget(10000, 4, 100) == 10350);
    HOST_CHECK(DxgkFlipQueueCoreTarget(10, 0, 100) == 0);
}

static VOID
Show(PDXGK_FLIP_LOG Log, ULONG Index, ULONGLONG PresentId, ULONGLONG Time)
{
    Log->Entries[Index].PresentId = PresentId;
    Log->Entries[Index].PresentTimestamp = Time;
}

static VOID
test_log(VOID)
{
    DXGK_FLIP_LOG Log;
    ULONGLONG PresentId = 0, Time = 0;
    ULONG Index;

    RtlZeroMemory(&Log, sizeof(Log));
    HOST_CHECK(DxgkFlipQueueCoreRead(&Log, 0, &PresentId, &Time) && PresentId == 0 && Time == 0);
    Show(&Log, 0, 1, 500);
    HOST_CHECK(DxgkFlipQueueCoreRead(&Log, 1, &PresentId, &Time) && PresentId == 1 && Time == 500);
    /* Of three flips due at one blank the last is shown and the others are cancelled */
    Show(&Log, 1, 2, DXGK_HWFLIPQUEUE_TIMESTAMP_CANCELLED);
    Show(&Log, 2, 3, DXGK_HWFLIPQUEUE_TIMESTAMP_CANCELLED);
    Show(&Log, 3, 4, 600);
    HOST_CHECK(DxgkFlipQueueCoreRead(&Log, 4, &PresentId, &Time) && PresentId == 4 && Time == 600);
    Time = 0;
    Show(&Log, 4, 5, DXGK_HWFLIPQUEUE_TIMESTAMP_CANCELLED);
    HOST_CHECK(DxgkFlipQueueCoreRead(&Log, 5, &PresentId, &Time) && PresentId == 4 && Time == 0);
    HOST_CHECK(!DxgkFlipQueueCoreRead(&Log, DXGK_FLIP_LOG_ENTRIES, &PresentId, &Time) && Log.Next == 5);
    for (Index = 5; Index < DXGK_FLIP_LOG_ENTRIES + 3; Index++)
        Show(&Log, Index % DXGK_FLIP_LOG_ENTRIES, Index + 1, 1000 + Index);
    HOST_CHECK(DxgkFlipQueueCoreRead(&Log, 3, &PresentId, &Time) && PresentId == DXGK_FLIP_LOG_ENTRIES + 3);
    HOST_CHECK(Log.Next == 3 && Time == 1000 + DXGK_FLIP_LOG_ENTRIES + 2);
}

int
main(VOID)
{
    test_targets();
    test_log();
    return HOST_CHECK_DONE();
}
