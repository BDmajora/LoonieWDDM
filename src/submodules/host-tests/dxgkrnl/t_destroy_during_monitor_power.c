/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Destroying memory waits out a change of the monitor power and a reset instead of leaving it until the stop
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "drivers/directx/dxgkrnl/vidmm.c"
#include "drivers/directx/dxgkrnl/vidmm_worker_drain_core.c"
#include <hostrt.h>

static DXGKRNL_ADAPTER Adapter;
static DXGKVMM_ALLOCATION Allocation;
static BOOLEAN PowerWindow, Resetting, Stopping;
static ULONG Transactions;

BOOLEAN DxgkBeginKmdTransaction(PDXGKRNL_ADAPTER CallAdapter)
{
    if (PowerWindow || Resetting || Stopping)
        return FALSE;
    Transactions++;
    return TRUE;
}

BOOLEAN DxgkBeginKmdTransactionPastMonitorPower(PDXGKRNL_ADAPTER CallAdapter)
{
    HOST_CHECK(CallAdapter == &Adapter);
    PowerWindow = FALSE;
    return DxgkBeginKmdTransaction(CallAdapter);
}

VOID DxgkEndKmdTransaction(PDXGKRNL_ADAPTER CallAdapter)
{
    HOST_CHECK(Transactions == 1);
    Transactions--;
}

/* The owner of the reset waits until no worker is counted */
BOOLEAN DxgkGpuVaWaitForKmdResetBoundary(PDXGKRNL_ADAPTER CallAdapter, PDXGKRNL_DEVICE Device)
{
    HOST_CHECK_MSG(Adapter.VidMmDestroyWorkerCount == 0, "the reset waits for the worker that waits for it");
    Resetting = FALSE;
    return !Stopping;
}

VOID DxgkRetireCompletedDmaBuffers(PDXGKRNL_ADAPTER CallAdapter) { }
BOOLEAN DxgkPagingOperationSupported(PDXGKRNL_ADAPTER CallAdapter, DXGKRNL_PAGING_OP_TYPE Type) { return FALSE; }
VOID DxgkDereferenceAdapter(PDXGKRNL_ADAPTER CallAdapter) { }

static VOID Run(const char *Case, BOOLEAN Power, BOOLEAN Reset, BOOLEAN Stop)
{
    PDXGKVMM_DESTROY_BATCH Batch = DxgkpVidMmAllocateDestroyBatch(&Adapter, 1);
    LONG References;

    PowerWindow = Power;
    Resetting = Reset;
    Stopping = Stop;
    RtlZeroMemory(&Allocation, sizeof(Allocation));
    Allocation.Magic = DXGKVMM_ALLOCATION_MAGIC;
    Allocation.Adapter = &Adapter;
    DxgkpVidMmInitializeAllocationLifetime(&Allocation);
    InterlockedExchange(&Allocation.ReferenceCount, 100);
    Batch->Allocations[0] = &Allocation;
    Batch->PendingAllocationCount = 1;
    DxgkpVidMmRegisterDestroyBatch(Batch);
    InterlockedIncrement(&Batch->LifetimeReferenceCount);
    References = Batch->LifetimeReferenceCount;
    Batch->RetirementState = DxgkVmmRetirementCounted;
    Adapter.VidMmDestroyWorkerCount = 1;
    KeResetEvent(&Adapter.VidMmDestroyWorkersDrainedEvent);
    DxgkpVidMmRetireBatch(Batch);
    HOST_CHECK_MSG(Batch->AwaitingStopBoundary == Stop, "%s: the memory %s", Case, Stop ? "was destroyed" : "stays until the adapter stops");
    HOST_CHECK_MSG(Adapter.VidMmDestroyWorkerCount == 0, "%s: %ld workers are left", Case, (long)Adapter.VidMmDestroyWorkerCount);
    HOST_CHECK(Batch->LifetimeReferenceCount == References - 1);
    HOST_CHECK(Transactions == 0);
}

int main(void)
{
    DxgkpVidMmEnsureGlobalsInitialized();
    KeInitializeEvent(&Adapter.VidMmDestroyWorkersDrainedEvent, NotificationEvent, TRUE);
    KeInitializeMutex(&Adapter.AdapterMutex, 0);
    KeInitializeSpinLock(&Adapter.SubmitDmaLock);
    Run("idle", FALSE, FALSE, FALSE);
    Run("monitor power", TRUE, FALSE, FALSE);
    Run("reset", FALSE, TRUE, FALSE);
    Run("stop", FALSE, FALSE, TRUE);
    return HOST_CHECK_DONE();
}
