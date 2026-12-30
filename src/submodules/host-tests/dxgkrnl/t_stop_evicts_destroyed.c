/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     An adapter that stops takes back the place of memory whose destruction waits for the stop
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "drivers/directx/dxgkrnl/vidmm.c"
#include "drivers/directx/dxgkrnl/vidmm_worker_drain_core.c"
#include <hostrt.h>

static DXGKRNL_MINIPORT_CONTEXT Miniport;
static DXGKRNL_ADAPTER Adapter;
static DXGKRNL_SEGMENT Segment;
static DXGKVMM_ALLOCATION Allocation;
static DECLSPEC_ALIGN(PAGE_SIZE) UCHAR Memory[PAGE_SIZE];

ULONG DxgkPresentGetScanoutPinCount(PDXGKRNL_ADAPTER PinAdapter, PDXGKVMM_ALLOCATION Pinned) { return 0; }

VOID DxgkReleaseSegmentPower(PDXGKRNL_ADAPTER PowerAdapter, PDXGKRNL_NODE_POWER Power) { }
VOID DxgkRefreshAllocationMappings(PDXGKRNL_ADAPTER MapAdapter, PDXGKVMM_ALLOCATION Moved, BOOLEAN Flush) { }
PHYSICAL_ADDRESS DxgkGetDeviceAddress(PDXGKRNL_ADAPTER MemoryAdapter, PVOID Address)
{
    PHYSICAL_ADDRESS Physical = { .QuadPart = 0x1000 };

    HOST_CHECK(Address == Memory);
    return Physical;
}

static VOID Run(const char *Case, LONG Destroying)
{
    NTSTATUS Status;

    Allocation.Destroying = Destroying;
    Allocation.Resident = TRUE;
    Allocation.SegmentId = 1;
    ExAcquireFastMutex(&Segment.Lock);
    DxgkpVidMmInsertSegmentEntryLocked(&Segment, &Allocation);
    ExReleaseFastMutex(&Segment.Lock);
    Status = DxgkVidMmPrepareForStop(&Adapter);
    HOST_CHECK_MSG(Status == STATUS_SUCCESS, "%s: the driver is not stopped, 0x%x", Case, Status);
    HOST_CHECK_MSG(!Allocation.Resident, "%s: the memory keeps its place", Case);
    HOST_CHECK_MSG(IsListEmpty(&Segment.AllocationList), "%s: the segment still lists it", Case);
    HOST_CHECK(Allocation.ResidencyTransactionOwner == NULL);
}

int main(void)
{
    DxgkpVidMmEnsureGlobalsInitialized();
    Adapter.MiniportContext = &Miniport;
    Adapter.Segments = &Segment;
    Adapter.SegmentCount = 1;
    Adapter.PresentQueueStopping = 1;
    Adapter.VidMmDestroyQueuesBlocked = 1;
    Adapter.KmdExclusiveOwnerThread = PsGetCurrentThread();
    Segment.SegmentId = 1;
    Segment.Flags.Aperture = 1;
    ExInitializeFastMutex(&Segment.Lock);
    InitializeListHead(&Segment.AllocationList);
    Allocation.Magic = DXGKVMM_ALLOCATION_MAGIC;
    Allocation.Adapter = &Adapter;
    Allocation.SystemMemory = Memory;
    Allocation.Size = sizeof(Memory);
    DxgkpVidMmInitializeAllocationLifetime(&Allocation);
    KeInitializeMutex(&Allocation.ResidencyLock, 0);
    InitializeListHead(&Allocation.SegmentEntry);
    InsertTailList(&DxgkVidMmAllocationListHead, &Allocation.GlobalAllocationEntry);

    Run("live", 0);
    Run("destroyed", 1);
    HOST_CHECK(DxgkVidMmEvict(&Allocation) == STATUS_DELETE_PENDING);
    return HOST_CHECK_DONE();
}
