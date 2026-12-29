/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Mutexes, semaphores and fences serve every device of their process and outlive the device that created them
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "drivers/directx/dxgkrnl/dxgkrnl_private.h"
#include <hostrt.h>

#include "drivers/directx/dxgkrnl/sync.c"

#define PROCESS_ONE ((PEPROCESS)(ULONG_PTR)0x1000)
#define PROCESS_TWO ((PEPROCESS)(ULONG_PTR)0x2000)

typedef struct _HANDLE_SLOT
{
    PDXGKRNL_SYNC_OBJECT Object;
    PEPROCESS Owner;
    volatile LONG *Destroying;
    volatile LONG *Claimed;
} HANDLE_SLOT;

static const D3DDDI_SYNCHRONIZATIONOBJECT_TYPE Types[] = { D3DDDI_SYNCHRONIZATION_MUTEX, D3DDDI_SEMAPHORE, D3DDDI_FENCE };

static POBJECT_TYPE EventType;
POBJECT_TYPE *ExEventObjectType = &EventType;
static DXGKRNL_ADAPTER Adapter, SecondAdapter;
static DXGKRNL_DEVICE Devices[3];
static ULONG Wakes[3];
static HANDLE_SLOT Handles[16];
static PEPROCESS Caller = PROCESS_ONE;
static PCSTR Case;

PEPROCESS NTAPI PsGetCurrentProcess(VOID) { return Caller; }
BOOLEAN DxgkReferenceDevice(PDXGKRNL_DEVICE Device) { InterlockedIncrement(&Device->ReferenceCount); return TRUE; }
VOID DxgkDereferenceDevice(PDXGKRNL_DEVICE Device) { HOST_CHECK(InterlockedDecrement(&Device->ReferenceCount) >= 1); }
VOID DxgkContextOrderQueueDeviceWake(PDXGKRNL_DEVICE Device) { if (Device != NULL) Wakes[Device - Devices]++; }
VOID DxgkPeriodicNotificationCoreInitialize(PDXGK_PERIODIC_NOTIFICATION_CORE Core) { }
BOOLEAN DxgkDeviceMemoryAvailable(PDXGKRNL_DEVICE Device) { return TRUE; }
LONG_PTR FASTCALL ObfReferenceObject(PVOID Object) { return 1; }
LONG_PTR FASTCALL ObfDereferenceObject(PVOID Object) { return 1; }
BOOLEAN DxgkTryClaimTeardown(volatile LONG *Claimed) { return InterlockedCompareExchange(Claimed, 1, 0) == 0; }

NTSTATUS DxgkReferenceOwnedDeviceByHandle(D3DKMT_HANDLE Handle, PEPROCESS Owner, PDXGKRNL_ADAPTER *OutAdapter, PDXGKRNL_DEVICE *OutDevice)
{
    *OutDevice = &Devices[Handle - 1];
    *OutAdapter = (*OutDevice)->Adapter;
    DxgkReferenceDevice(*OutDevice);
    return STATUS_SUCCESS;
}

NTSTATUS DxgkCreateOwnedHandle(DXGKRNL_HANDLE_TYPE Type, PVOID Object, PDXGKRNL_ADAPTER OnAdapter, PEPROCESS Owner, volatile LONG *Destroying, volatile LONG *Claimed, D3DKMT_HANDLE *Handle)
{
    ULONG Index;

    for (Index = 0; Handles[Index].Object != NULL; ++Index)
        HOST_CHECK(Index + 1 < RTL_NUMBER_OF(Handles));
    Handles[Index] = (HANDLE_SLOT){ Object, Owner, Destroying, Claimed };
    *Handle = Index + 1;
    return STATUS_SUCCESS;
}

NTSTATUS DxgkReferenceOwnedHandle(D3DKMT_HANDLE Handle, DXGKRNL_HANDLE_TYPE Type, PEPROCESS Owner, PDXGKRNL_HANDLE_REFERENCE_ROUTINE Reference, PVOID *Object)
{
    HANDLE_SLOT *Slot = &Handles[Handle - 1];

    *Object = NULL;
    if (Handle == 0 || Slot->Object == NULL || Slot->Owner != Owner || !Reference(Slot->Object))
        return STATUS_INVALID_PARAMETER;
    *Object = Slot->Object;
    return STATUS_SUCCESS;
}

NTSTATUS DxgkDetachOwnedHandle(D3DKMT_HANDLE Handle, DXGKRNL_HANDLE_TYPE Type, PEPROCESS Owner, PVOID *Object)
{
    HANDLE_SLOT *Slot = &Handles[Handle - 1];

    if (Slot->Object == NULL || Slot->Owner != Owner || !DxgkTryClaimTeardown(Slot->Claimed))
        return STATUS_INVALID_PARAMETER;
    InterlockedExchange(Slot->Destroying, 1);
    *Object = Slot->Object;
    Slot->Object = NULL;
    return STATUS_SUCCESS;
}

VOID DxgkRemoveOwnedHandleObject(DXGKRNL_HANDLE_TYPE Type, PVOID Object)
{
    ULONG Index;

    for (Index = 0; Index < RTL_NUMBER_OF(Handles); ++Index)
    {
        if (Handles[Index].Object == Object)
            Handles[Index].Object = NULL;
    }
}

static ULONG OpenHandles(VOID)
{
    ULONG Index, Count = 0;

    for (Index = 0; Index < RTL_NUMBER_OF(Handles); ++Index)
        Count += Handles[Index].Object != NULL;
    return Count;
}

static VOID SetUp(VOID)
{
    ULONG Index;

    RtlZeroMemory(Devices, sizeof(Devices));
    RtlZeroMemory(Wakes, sizeof(Wakes));
    Adapter.RundownStarted = 0;
    for (Index = 0; Index < RTL_NUMBER_OF(Devices); ++Index)
    {
        Devices[Index].Adapter = Index == 2 ? &SecondAdapter : &Adapter;
        Devices[Index].Handle = Index + 1;
        Devices[Index].ReferenceCount = 1;
        Devices[Index].ExecutionState = D3DKMT_DEVICEEXECUTION_ACTIVE;
        Devices[Index].OwnerProcess = PROCESS_ONE;
        ExInitializeFastMutex(&Devices[Index].DeviceMutex);
        InitializeListHead(&Devices[Index].SyncObjListHead);
        DxgkSyncWaitCoreInitializeRegistry(&Devices[Index].SyncWaitRegistry);
    }
}

static D3DKMT_HANDLE Create(ULONG Device, D3DDDI_SYNCHRONIZATIONOBJECT_TYPE Type)
{
    D3DDDI_SYNCHRONIZATIONOBJECTINFO2 Info = { 0 };
    D3DKMT_HANDLE Handle = 0;
    NTSTATUS Status;

    Info.Type = Type;
    if (Type == D3DDDI_SEMAPHORE)
        Info.Semaphore.MaxCount = 2;
    Status = DxgkCreateSynchronizationObject2Core(Device + 1, &Info, &Handle);
    HOST_CHECK_MSG(Status == STATUS_SUCCESS, "%s: create returned 0x%08X", Case, Status);
    HOST_CHECK_MSG(Devices[Device].ReferenceCount == 1, "%s: the object holds its device", Case);
    return Handle;
}

static NTSTATUS Capture(ULONG Device, D3DKMT_HANDLE Handle, BOOLEAN Wait, UINT64 Value, PDXGKRNL_CONTEXT_SYNC_CAPTURE Captured)
{
    return DxgkContextSyncCapture(&Devices[Device], PROCESS_ONE, UserMode, Wait ? DxgkContextSyncOperationWait2 : DxgkContextSyncOperationSignal2,
                                  &Handle, 1, 0, Value, NULL, Captured);
}

static NTSTATUS QueueSignal(ULONG Device, D3DKMT_HANDLE Handle, UINT64 Value, PDXGKRNL_CONTEXT_SYNC_CAPTURE Captured)
{
    NTSTATUS Status = Capture(Device, Handle, FALSE, Value, Captured);

    if (NT_SUCCESS(Status))
    {
        Status = DxgkContextSyncAdmitFenceValues(Captured);
        DxgkContextSyncAdmitSignalState(Captured);
    }
    return Status;
}

static NTSTATUS QueueWait(ULONG Device, D3DKMT_HANDLE Handle, UINT64 Value, PDXGKRNL_CONTEXT_SYNC_CAPTURE Captured)
{
    NTSTATUS Status = Capture(Device, Handle, TRUE, Value, Captured);

    if (NT_SUCCESS(Status))
        Status = DxgkContextSyncAdmitWaitState(Captured);
    return Status;
}

static VOID TestType(D3DDDI_SYNCHRONIZATIONOBJECT_TYPE Type, BOOLEAN DestroyCreator, BOOLEAN Abandon)
{
    static DXGKRNL_CONTEXT_SYNC_CAPTURE Signal, Wait;
    D3DKMT_DESTROYSYNCHRONIZATIONOBJECT Destroy = { 0 };
    UINT64 Value = 7;
    D3DKMT_HANDLE Handle;
    NTSTATUS Status;

    SetUp();
    Handle = Create(0, Type);
    if (DestroyCreator)
    {
        DxgkCleanupDeviceSynchronizationObjects(&Devices[0]);
        HOST_CHECK_MSG(OpenHandles() == 1, "%s: the object died with its device", Case);
    }
    Status = QueueWait(1, Handle, Value, &Wait);
    HOST_CHECK_MSG(Status == (Type == D3DDDI_FENCE ? STATUS_INVALID_PARAMETER : STATUS_UNSUCCESSFUL),
                   "%s: a wait before the signal returned 0x%08X", Case, Status);
    DxgkContextSyncRelease(&Wait);
    Status = QueueSignal(0, Handle, Value, &Signal);
    HOST_CHECK_MSG(Status == STATUS_SUCCESS, "%s: the signal returned 0x%08X", Case, Status);
    Status = QueueWait(1, Handle, Value, &Wait);
    HOST_CHECK_MSG(Status == STATUS_SUCCESS, "%s: the wait of another device returned 0x%08X", Case, Status);
    if (Status != STATUS_SUCCESS)
        return;
    HOST_CHECK_MSG(DxgkContextSyncExecute(&Wait) == STATUS_PENDING, "%s: the wait ended before the signal", Case);
    Wakes[1] = 0;
    if (Abandon)
        DxgkContextSyncAbandonSignal(&Signal);
    else
        HOST_CHECK(DxgkContextSyncExecute(&Signal) == STATUS_SUCCESS);
    HOST_CHECK_MSG(Wakes[1] != 0, "%s: the waiting device is not woken", Case);
    HOST_CHECK_MSG(DxgkContextSyncExecute(&Wait) == STATUS_SUCCESS, "%s: the wait did not end", Case);
    DxgkContextSyncRelease(&Signal);
    DxgkContextSyncRelease(&Wait);
    Destroy.hSyncObject = Handle;
    HOST_CHECK_MSG(DxgkDestroySynchronizationObject(&Destroy) == STATUS_SUCCESS, "%s: destroy failed", Case);
    HOST_CHECK_MSG(IsListEmpty(&DxgkSyncProcessObjectListHead), "%s: the object is still listed", Case);
    HOST_CHECK_MSG(Devices[0].ReferenceCount == 1 && Devices[1].ReferenceCount == 1, "%s: device references are left", Case);
}

/* Waits take a count in the order they were queued: the second one is woken when the first one leaves */
static VOID TestSemaphoreTurn(BOOLEAN CancelFirst)
{
    static DXGKRNL_CONTEXT_SYNC_CAPTURE Signals[2], First, Second;
    D3DKMT_HANDLE Handle;

    Case = CancelFirst ? "a cancelled first wait" : "a finished first wait";
    SetUp();
    Handle = Create(0, D3DDDI_SEMAPHORE);
    HOST_CHECK(QueueSignal(0, Handle, 0, &Signals[0]) == STATUS_SUCCESS);
    HOST_CHECK(QueueSignal(0, Handle, 0, &Signals[1]) == STATUS_SUCCESS);
    HOST_CHECK(QueueWait(0, Handle, 0, &First) == STATUS_SUCCESS);
    HOST_CHECK(QueueWait(1, Handle, 0, &Second) == STATUS_SUCCESS);
    HOST_CHECK(DxgkContextSyncExecute(&Signals[0]) == STATUS_SUCCESS);
    HOST_CHECK(DxgkContextSyncExecute(&Signals[1]) == STATUS_SUCCESS);
    HOST_CHECK_MSG(DxgkContextSyncExecute(&Second) == STATUS_PENDING, "%s: the second wait went first", Case);
    Wakes[1] = 0;
    if (!CancelFirst)
        HOST_CHECK(DxgkContextSyncExecute(&First) == STATUS_SUCCESS);
    DxgkContextSyncRelease(&First);
    HOST_CHECK_MSG(Wakes[1] != 0, "%s: the second device is not woken", Case);
    HOST_CHECK_MSG(DxgkContextSyncExecute(&Second) == STATUS_SUCCESS, "%s: the second wait did not end", Case);
    DxgkContextSyncRelease(&Second);
    DxgkContextSyncRelease(&Signals[0]);
    DxgkContextSyncRelease(&Signals[1]);
    DxgkSyncProcessCleanup(PROCESS_ONE);
    HOST_CHECK_MSG(OpenHandles() == 0, "%s: handles are left", Case);
}

static VOID TestCleanup(VOID)
{
    static DXGKRNL_CONTEXT_SYNC_CAPTURE Signal;
    D3DDDI_SYNCHRONIZATIONOBJECTINFO2 Info = { .Type = D3DDDI_SEMAPHORE, .Semaphore.MaxCount = 1 };
    D3DKMT_HANDLE One, Foreign, Late = 5;

    Case = "cleanup";
    SetUp();
    One = Create(0, D3DDDI_SEMAPHORE);
    (void)Create(0, D3DDDI_FENCE);
    Foreign = Create(2, D3DDDI_SEMAPHORE);
    HOST_CHECK_MSG(Capture(0, Foreign, FALSE, 0, &Signal) != STATUS_SUCCESS, "a device signals an object of another adapter");
    Caller = PROCESS_TWO;
    (void)Create(0, D3DDDI_SYNCHRONIZATION_MUTEX);
    DxgkSyncProcessCleanup(PROCESS_TWO);
    Caller = PROCESS_ONE;
    HOST_CHECK_MSG(OpenHandles() == 3, "a process that ends leaves %u handles, expected 3", OpenHandles());

    /* A signal that is still queued keeps the state alive past the last handle */
    HOST_CHECK(QueueSignal(0, One, 0, &Signal) == STATUS_SUCCESS);
    InterlockedExchange(&Adapter.RundownStarted, 1);
    DxgkSyncAdapterCleanup(&Adapter);
    HOST_CHECK_MSG(OpenHandles() == 1, "a stopped adapter leaves %u handles, expected 1", OpenHandles());
    HOST_CHECK(DxgkContextSyncExecute(&Signal) == STATUS_SUCCESS);
    DxgkContextSyncRelease(&Signal);
    HOST_CHECK_MSG(DxgkCreateSynchronizationObject2Core(1, &Info, &Late) == STATUS_DEVICE_REMOVED && Late == 0, "a stopping adapter takes an object");
    HOST_CHECK_MSG(OpenHandles() == 1 && Devices[0].ReferenceCount == 1, "a refused object leaves a handle or a reference");
    DxgkSyncAdapterCleanup(&SecondAdapter);
    HOST_CHECK(OpenHandles() == 0);
    HOST_CHECK(IsListEmpty(&DxgkSyncProcessObjectListHead));
}

int main(void)
{
    static const PCSTR Names[] = { "mutex", "semaphore", "fence" };
    ULONG Index;

    Adapter.AdapterLuid.LowPart = 1;
    SecondAdapter.AdapterLuid.LowPart = 2;
    KeInitializeSpinLock(&Adapter.ContextSyncLock);
    KeInitializeSpinLock(&SecondAdapter.ContextSyncLock);
    for (Index = 0; Index < RTL_NUMBER_OF(Types); ++Index)
    {
        Case = Names[Index];
        TestType(Types[Index], FALSE, FALSE);
        TestType(Types[Index], TRUE, FALSE);
        TestType(Types[Index], FALSE, TRUE);
    }
    TestSemaphoreTurn(FALSE);
    TestSemaphoreTurn(TRUE);
    TestCleanup();
    return HOST_CHECK_DONE();
}
