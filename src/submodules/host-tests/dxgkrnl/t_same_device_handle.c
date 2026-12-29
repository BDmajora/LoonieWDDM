/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Destroying a device leaves another device's allocations alone when the driver gave both the same handle
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "drivers/directx/dxgkrnl/vidmm.c"
#include "drivers/directx/dxgkrnl/vidmm_worker_drain_core.c"
#include <hostrt.h>

#define MINIPORT_DEVICE ((HANDLE)(ULONG_PTR)0x5000)

static DXGKRNL_ADAPTER Adapter;
static DXGKRNL_DEVICE Devices[2];
static DXGKVMM_ALLOCATION Allocation;

static PDXGKVMM_DESTROY_BATCH
NewBatch(PDXGKRNL_DEVICE Owner, BOOLEAN Committed)
{
    PDXGKVMM_DESTROY_BATCH Batch = DxgkpVidMmAllocateDestroyBatch(&Adapter, 1);

    HOST_CHECK(Batch != NULL);
    RtlZeroMemory(&Allocation, sizeof(Allocation));
    Allocation.Adapter = &Adapter;
    Allocation.Device = Owner;
    Allocation.MiniportDeviceHandle = Owner->hMiniportDevice;
    Batch->Allocations[0] = &Allocation;
    Batch->Device = Owner;
    Batch->DestroyCommitted = Committed;
    DxgkpVidMmRegisterDestroyBatch(Batch);
    return Batch;
}

static VOID
Test(BOOLEAN Committed)
{
    PDXGKVMM_DESTROY_BATCH Batch = NewBatch(&Devices[0], Committed);
    NTSTATUS Status;

    Status = DxgkVidMmCleanupDeviceAllocations(&Devices[1]);
    HOST_CHECK_MSG(Status == STATUS_SUCCESS, "the other device is held back: %08x", (unsigned)Status);
    HOST_CHECK_MSG(Batch->Device == &Devices[0], "the batch lost its own device");
    HOST_CHECK(Allocation.Device == &Devices[0]);

    Status = DxgkVidMmCleanupDeviceAllocations(&Devices[0]);
    HOST_CHECK_MSG(Status == (Committed ? STATUS_SUCCESS : STATUS_DEVICE_BUSY), "the owning device: %08x", (unsigned)Status);
    HOST_CHECK((Batch->Device == NULL) == Committed);
    HOST_CHECK((Allocation.Device == NULL) == Committed);
    RemoveEntryList(&Batch->QuarantineEntry);
    InitializeListHead(&Batch->QuarantineEntry);
}

int
main(void)
{
    ULONG Index;

    DxgkpVidMmEnsureGlobalsInitialized();
    for (Index = 0; Index < RTL_NUMBER_OF(Devices); Index++)
    {
        Devices[Index].Adapter = &Adapter;
        Devices[Index].hMiniportDevice = MINIPORT_DEVICE;
        KeInitializeEvent(&Devices[Index].RetirementEvent, NotificationEvent, FALSE);
    }
    Test(FALSE);
    Test(TRUE);
    return HOST_CHECK_DONE();
}
