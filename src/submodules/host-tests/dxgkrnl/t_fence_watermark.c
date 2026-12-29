/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     A completed watermark needs no fence of its node, but never passes the submitted one
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <ntddk.h>
#include "drivers/directx/dxgmms2/timeline_core.c"
#include <hostrt.h>

static DXGMMS2_TIMELINE_CONTEXT Timeline;

static NTSTATUS
Notify(ULONG Fence, ULONG Flags, ULONG *Completed)
{
    DXGMMS2_FENCE_SNAPSHOT_V1 Snapshot;
    NTSTATUS Status;

    RtlZeroMemory(&Snapshot, sizeof(Snapshot));
    Snapshot.Size = sizeof(Snapshot);
    Snapshot.Version = DXGMMS2_SCHEDULER_TIMELINE_VERSION_1;
    Status = Dxgmms2TimelineNotifyFenceCompletion(&Timeline, Timeline.Generation, 0, Fence, Flags, &Snapshot);
    *Completed = Timeline.NodeLastCompletedFenceId[0];
    return Status;
}

int main(void)
{
    ULONG Fences[3], Completed, Index;

    Dxgmms2TimelineInitialize(&Timeline);
    HOST_CHECK(NT_SUCCESS(Dxgmms2TimelineStart(&Timeline, 2)));
    /* The middle fence belongs to the other node */
    for (Index = 0; Index < RTL_NUMBER_OF(Fences); Index++)
    {
        Fences[Index] = Dxgmms2TimelineAllocateFence(&Timeline, Timeline.Generation);
        HOST_CHECK(Fences[Index] != 0);
        HOST_CHECK(Dxgmms2TimelineReserveFence(&Timeline, Timeline.Generation, Index & 1, Fences[Index]));
        HOST_CHECK(Dxgmms2TimelinePublishFence(&Timeline, Timeline.Generation, Index & 1, Fences[Index]));
    }
    HOST_CHECK(Notify(Fences[1], 0, &Completed) == STATUS_DATA_ERROR && Completed == 0);
    HOST_CHECK(Notify(0, DXGMMS2_TIMELINE_NOTIFY_WATERMARK, &Completed) == STATUS_DATA_ERROR && Completed == 0);
    HOST_CHECK(Notify(Fences[2] + 1, DXGMMS2_TIMELINE_NOTIFY_WATERMARK, &Completed) == STATUS_DATA_ERROR && Completed == 0);
    HOST_CHECK(Notify(Fences[1], DXGMMS2_TIMELINE_NOTIFY_WATERMARK, &Completed) == STATUS_SUCCESS && Completed == Fences[1]);
    HOST_CHECK(Notify(Fences[0], DXGMMS2_TIMELINE_NOTIFY_WATERMARK, &Completed) == STATUS_SUCCESS && Completed == Fences[1]);
    HOST_CHECK(Notify(Fences[2], DXGMMS2_TIMELINE_NOTIFY_WATERMARK, &Completed) == STATUS_SUCCESS && Completed == Fences[2]);
    return HOST_CHECK_DONE();
}
