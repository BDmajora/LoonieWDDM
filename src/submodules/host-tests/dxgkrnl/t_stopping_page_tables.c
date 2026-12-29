/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     A stopping adapter still flushes page tables through its system paging device
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#define __MINGW_ATTRIB_UNUSED __attribute__((unused))
#include "drivers/directx/dxgkrnl/dxgkrnl_private.h"
#include <hostrt.h>

#include "drivers/directx/dxgkrnl/gpuva.c"
#include "drivers/directx/dxgkrnl/context.c"

static DXGKRNL_ADAPTER Adapter;
static DXGKRNL_PROCESS Process;
static DXGKRNL_DEVICE SystemDevice;

/* The adapter's rundown has started: it takes no new user */
BOOLEAN DxgkReferenceAdapter(PDXGKRNL_ADAPTER a) { return FALSE; }
BOOLEAN DxgkPagingOperationSupported(PDXGKRNL_ADAPTER a, DXGKRNL_PAGING_OP_TYPE Type) { return TRUE; }
BOOLEAN DxgkBeginKmdTransaction(PDXGKRNL_ADAPTER a)
{
    HOST_CHECK(a->KmdTransactionDepth == 0);
    a->KmdTransactionDepth = 1;
    a->KmdTransactionOwnerThread = PsGetCurrentThread();
    return TRUE;
}

VOID DxgkEndKmdTransaction(PDXGKRNL_ADAPTER a)
{
    HOST_CHECK(a->KmdTransactionDepth == 1);
    a->KmdTransactionDepth = 0;
    a->KmdTransactionOwnerThread = NULL;
}

static VOID Flush(PCSTR Case, LONG Destroying, HANDLE Miniport, NTSTATUS Expected)
{
    NTSTATUS Status;

    SystemDevice.ReferenceCount = 1;
    SystemDevice.Destroying = Destroying;
    SystemDevice.hMiniportDevice = Miniport;
    Status = DxgkGpuVaFlushPageTableUpdates(&Process);
    HOST_CHECK_MSG(Status == Expected, "%s: the flush returned 0x%08X, expected 0x%08X", Case, Status, Expected);
    HOST_CHECK_MSG(SystemDevice.ReferenceCount == 1, "%s: %d references left", Case, SystemDevice.ReferenceCount);
    HOST_CHECK_MSG(Adapter.KmdTransactionDepth == 0, "%s: the transaction is still held", Case);
}

int main(void)
{
    Adapter.RundownStarted = 1;
    Adapter.PagingSystemDevice = &SystemDevice;
    SystemDevice.Adapter = &Adapter;
    KeInitializeEvent(&SystemDevice.ReferencesDrainedEvent, NotificationEvent, FALSE);
    Process.Adapter = &Adapter;
    ExInitializeFastMutex(&Process.ProcessMutex);
    InitializeListHead(&Process.DeviceListHead);
    InitializeListHead(&Process.GpuVaRangeList);
    InitializeListHead(&Process.GpuVaPendingUpdateList);
    ExInitializeFastMutex(&Process.GpuVaLock);
    KeInitializeMutex(&Process.PageTableFlushMutex, 0);
    KeInitializeSpinLock(&Process.PageTableIdleLock);
    InitializeListHead(&Process.PageTableIdleWaiters);
    InitializeListHead(&Process.GpuVaPageTableList);
    InitializeListHead(&Process.GpuVaChangedTableList);

    Flush("a stopping adapter", 0, (HANDLE)1, STATUS_SUCCESS);
    Flush("a system device being destroyed", 1, (HANDLE)1, STATUS_DEVICE_NOT_READY);
    Flush("a destroyed system device", 0, NULL, STATUS_DEVICE_NOT_READY);
    return HOST_CHECK_DONE();
}
