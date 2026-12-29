/*
 * PROJECT:     LiberNT DirectX Graphics Kernel
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Owner-scoped typed D3DKMT handle namespace
 * COPYRIGHT:   Copyright 2026 LiberNT Team
 */

#include "dxgkrnl_private.h"
#include "handles.h"
#include <ndk/psfuncs.h>

#define DXGKP_HANDLE_TYPE_SHIFT 28
#define DXGKP_HANDLE_TYPE_MASK 0xF0000000UL
#define DXGKP_HANDLE_GENERATION_MASK 0x0FFFFFFFUL
#define DXGKP_HANDLE_COOKIE 0x19B753A1UL
#define DXGKP_HANDLE_HASH_BUCKETS 256

typedef struct _DXGKRNL_HANDLE_ENTRY
{
    LIST_ENTRY ListEntry;
    LIST_ENTRY HashEntry;
    D3DKMT_HANDLE Handle;
    DXGKRNL_HANDLE_TYPE Type;
    D3DKMT_HANDLE Parent;
    PVOID Object;
    PDXGKRNL_ADAPTER Adapter;
    PDXGKRNL_PROCESS ProcessRecord;
    PEPROCESS OwnerProcess;
    volatile LONG *Destroying;
    volatile LONG *TeardownClaimed;
    BOOLEAN OwnsAdapterReference;
    BOOLEAN AdapterRemoved;
    BOOLEAN Closed;
    BOOLEAN HardwareContext;
} DXGKRNL_HANDLE_ENTRY, *PDXGKRNL_HANDLE_ENTRY;

typedef struct _DXGKRNL_REMOVED_ALLOCATION
{
    LIST_ENTRY ListEntry;
    LIST_ENTRY HashEntry;
    D3DKMT_HANDLE Handle;
    D3DKMT_HANDLE Device;
} DXGKRNL_REMOVED_ALLOCATION, *PDXGKRNL_REMOVED_ALLOCATION;

static FAST_MUTEX DxgkHandleTableLock;
static LIST_ENTRY DxgkHandleTableHead;
/* Lookup index for DxgkHandleTableHead; generations are sequential, so the
 * low handle bits spread evenly across buckets. */
static LIST_ENTRY DxgkHandleHashHeads[DXGKP_HANDLE_HASH_BUCKETS];
static LIST_ENTRY DxgkRemovedAllocations;
static LIST_ENTRY DxgkRemovedAllocationHash[DXGKP_HANDLE_HASH_BUCKETS];
static volatile LONG DxgkNextHandleGeneration;
static BOOLEAN DxgkHandleTableInitialized;

static ULONG
DxgkpHandleTypeBits(
    _In_ DXGKRNL_HANDLE_TYPE Type)
{
    return ((ULONG)Type << DXGKP_HANDLE_TYPE_SHIFT) & DXGKP_HANDLE_TYPE_MASK;
}

static DXGKRNL_HANDLE_TYPE
DxgkpHandleType(
    _In_ D3DKMT_HANDLE Handle)
{
    return (DXGKRNL_HANDLE_TYPE)(((ULONG)Handle & DXGKP_HANDLE_TYPE_MASK) >> DXGKP_HANDLE_TYPE_SHIFT);
}

static PLIST_ENTRY
DxgkpHandleHashHead(
    _In_ D3DKMT_HANDLE Handle)
{
    return &DxgkHandleHashHeads[(ULONG)Handle & (DXGKP_HANDLE_HASH_BUCKETS - 1)];
}

static PDXGKRNL_HANDLE_ENTRY
DxgkpFindHandleLocked(
    _In_ D3DKMT_HANDLE Handle)
{
    PLIST_ENTRY Head = DxgkpHandleHashHead(Handle);
    PLIST_ENTRY Entry;

    ASSERT(KeGetCurrentIrql() == APC_LEVEL);

    for (Entry = Head->Flink; Entry != Head; Entry = Entry->Flink)
    {
        PDXGKRNL_HANDLE_ENTRY HandleEntry = CONTAINING_RECORD(Entry, DXGKRNL_HANDLE_ENTRY, HashEntry);

        if (HandleEntry->Handle == Handle)
            return HandleEntry;
    }

    return NULL;
}

static VOID
DxgkpUnlinkHandleLocked(
    _Inout_ PDXGKRNL_HANDLE_ENTRY Entry)
{
    ASSERT(KeGetCurrentIrql() == APC_LEVEL);

    RemoveEntryList(&Entry->ListEntry);
    InitializeListHead(&Entry->ListEntry);
    RemoveEntryList(&Entry->HashEntry);
    InitializeListHead(&Entry->HashEntry);
}

static D3DKMT_HANDLE
DxgkpAllocateHandleLocked(
    _In_ DXGKRNL_HANDLE_TYPE Type)
{
    ULONG Generation;
    D3DKMT_HANDLE Handle = 0;

    ASSERT(KeGetCurrentIrql() == APC_LEVEL);

    do
    {
        Generation = (ULONG)InterlockedIncrement(&DxgkNextHandleGeneration) & DXGKP_HANDLE_GENERATION_MASK;
        if (Generation == 0)
            continue;
        Handle = (D3DKMT_HANDLE)(DxgkpHandleTypeBits(Type) | ((Generation ^ DXGKP_HANDLE_COOKIE) & DXGKP_HANDLE_GENERATION_MASK));
    } while (Handle == 0 || DxgkpFindHandleLocked(Handle) != NULL);

    return Handle;
}

static NTSTATUS
DxgkpCreateHandle(
    _In_ DXGKRNL_HANDLE_TYPE Type,
    _In_ PVOID Object,
    _In_ PDXGKRNL_ADAPTER Adapter,
    _In_ PEPROCESS OwnerProcess,
    _In_opt_ volatile LONG *Destroying,
    _In_opt_ volatile LONG *TeardownClaimed,
    _In_opt_ PDXGKRNL_PROCESS ProcessRecord,
    _In_ BOOLEAN OwnsAdapterReference,
    _In_ D3DKMT_HANDLE Parent,
    _Out_ D3DKMT_HANDLE *OutHandle)
{
    PDXGKRNL_HANDLE_ENTRY Entry;
    NTSTATUS Status;

    if (!DxgkHandleTableInitialized || Object == NULL || Adapter == NULL || OwnerProcess == NULL || OutHandle == NULL)
        return STATUS_INVALID_PARAMETER;

    *OutHandle = 0;
    Entry = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Entry), TAG_DXGK_HANDLE);
    if (Entry == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    RtlZeroMemory(Entry, sizeof(*Entry));
    Entry->Type = Type;
    Entry->Object = Object;
    Entry->Adapter = Adapter;
    Entry->ProcessRecord = ProcessRecord;
    Entry->OwnerProcess = OwnerProcess;
    Entry->Destroying = Destroying;
    Entry->TeardownClaimed = TeardownClaimed;
    Entry->OwnsAdapterReference = OwnsAdapterReference;
    Entry->Parent = Parent;
    InitializeListHead(&Entry->ListEntry);
    InitializeListHead(&Entry->HashEntry);
    ObReferenceObject(OwnerProcess);

    ExAcquireFastMutex(&DxgkHandleTableLock);
    if (InterlockedCompareExchange(&Adapter->RundownStarted, 0, 0) != 0)
    {
        Status = STATUS_DELETE_PENDING;
    }
    else if (DxgkIsProcessExiting(OwnerProcess))
    {
        Status = STATUS_PROCESS_IS_TERMINATING;
    }
    else
    {
        Status = STATUS_SUCCESS;
    }
    if (!NT_SUCCESS(Status))
    {
        ExReleaseFastMutex(&DxgkHandleTableLock);
        ObDereferenceObject(OwnerProcess);
        ExFreePoolWithTag(Entry, TAG_DXGK_HANDLE);
        return Status;
    }
    Entry->Handle = DxgkpAllocateHandleLocked(Type);
    InsertTailList(&DxgkHandleTableHead, &Entry->ListEntry);
    InsertTailList(DxgkpHandleHashHead(Entry->Handle), &Entry->HashEntry);
    /* Once the lock drops, the object can be destroyed and the entry released */
    *OutHandle = Entry->Handle;
    ExReleaseFastMutex(&DxgkHandleTableLock);

    return STATUS_SUCCESS;
}

BOOLEAN
DxgkTryClaimTeardown(
    _Inout_ volatile LONG *TeardownClaimed)
{
    /* Destroying is only an admission gate and can be set by handle purge.
     * This independent claim transfers the object's one final-release right. */
    ASSERT(TeardownClaimed != NULL);
    return (TeardownClaimed != NULL && InterlockedCompareExchange(TeardownClaimed, 1, 0) == 0);
}

static NTSTATUS
DxgkpValidateHandleEntry(
    _In_opt_ PDXGKRNL_HANDLE_ENTRY Entry,
    _In_ D3DKMT_HANDLE Handle,
    _In_ DXGKRNL_HANDLE_TYPE Type,
    _In_ PEPROCESS OwnerProcess)
{
    /*
     * A D3DKMT_HANDLE is a private handle-table index, not an NT handle, and
     * Windows 11 rejects one that names nothing -- or names the wrong kind of
     * object -- as a bad *parameter*.  Measured across the whole D3DKMT surface
     * against the reference VM; a bad NT handle (hProcess) still yields
     * STATUS_INVALID_HANDLE, which is why that conversion does not belong in
     * the callers.
     */
    if (DxgkpHandleType(Handle) != Type)
        return STATUS_INVALID_PARAMETER;
    if (Entry == NULL)
        return STATUS_INVALID_PARAMETER;
    if (Entry->Type != Type)
        return STATUS_INVALID_PARAMETER;
    if (Entry->OwnerProcess != OwnerProcess)
        return STATUS_ACCESS_DENIED;
    if (Entry->Closed)
        return STATUS_INVALID_PARAMETER;
    if (Entry->AdapterRemoved)
        return STATUS_DEVICE_REMOVED;
    ASSERT(Entry->Object != NULL);
    ASSERT(Entry->Adapter != NULL);
    if (InterlockedCompareExchange(&Entry->Adapter->RundownStarted, 0, 0) != 0)
        return STATUS_DEVICE_REMOVED;
    if (Entry->Destroying != NULL && InterlockedCompareExchange(Entry->Destroying, 0, 0) != 0)
        return STATUS_DELETE_PENDING;
    return STATUS_SUCCESS;
}

static VOID
DxgkpFreeHandleEntry(
    _In_ PDXGKRNL_HANDLE_ENTRY Entry)
{
    if (Entry->ProcessRecord != NULL)
        DxgkDereferenceProcessRecord(Entry->ProcessRecord);
    if (Entry->OwnsAdapterReference)
        DxgkDereferenceAdapter(Entry->Adapter);
    ObDereferenceObject(Entry->OwnerProcess);
    ExFreePoolWithTag(Entry, TAG_DXGK_HANDLE);
}

static VOID
DxgkpFreeHandleEntries(
    _Inout_ PLIST_ENTRY Retired)
{
    while (!IsListEmpty(Retired))
    {
        PDXGKRNL_HANDLE_ENTRY Entry = CONTAINING_RECORD(RemoveHeadList(Retired), DXGKRNL_HANDLE_ENTRY, ListEntry);

        DxgkpFreeHandleEntry(Entry);
    }
}

static PDXGKRNL_REMOVED_ALLOCATION
DxgkpFindRemovedAllocationLocked(
    _In_ D3DKMT_HANDLE Device,
    _In_ D3DKMT_HANDLE Handle)
{
    PLIST_ENTRY Head = &DxgkRemovedAllocationHash[(ULONG)Handle & (DXGKP_HANDLE_HASH_BUCKETS - 1)];
    PLIST_ENTRY Entry;

    ASSERT(KeGetCurrentIrql() == APC_LEVEL);

    for (Entry = Head->Flink; Entry != Head; Entry = Entry->Flink)
    {
        PDXGKRNL_REMOVED_ALLOCATION Allocation = CONTAINING_RECORD(Entry, DXGKRNL_REMOVED_ALLOCATION, HashEntry);

        if (Allocation->Handle == Handle && Allocation->Device == Device)
            return Allocation;
    }
    return NULL;
}

static VOID
DxgkpForgetRemovedAllocationLocked(
    _In_ PDXGKRNL_REMOVED_ALLOCATION Allocation)
{
    ASSERT(KeGetCurrentIrql() == APC_LEVEL);

    RemoveEntryList(&Allocation->ListEntry);
    RemoveEntryList(&Allocation->HashEntry);
    ExFreePoolWithTag(Allocation, TAG_DXGK_HANDLE);
}

static VOID
DxgkpForgetRemovedDeviceLocked(
    _In_ D3DKMT_HANDLE Device)
{
    PLIST_ENTRY Entry = DxgkRemovedAllocations.Flink;

    ASSERT(KeGetCurrentIrql() == APC_LEVEL);

    while (Entry != &DxgkRemovedAllocations)
    {
        PDXGKRNL_REMOVED_ALLOCATION Allocation = CONTAINING_RECORD(Entry, DXGKRNL_REMOVED_ALLOCATION, ListEntry);

        Entry = Entry->Flink;
        if (Allocation->Device == Device)
            DxgkpForgetRemovedAllocationLocked(Allocation);
    }
}

/* The adapter teardown owns the object; the program only gives up its name for it. */
static VOID
DxgkpCloseRemovedHandleLocked(
    _Inout_ PDXGKRNL_HANDLE_ENTRY Entry,
    _Inout_ PLIST_ENTRY Retired)
{
    ASSERT(KeGetCurrentIrql() == APC_LEVEL);
    ASSERT(!Entry->Closed);

    Entry->Closed = TRUE;
    if (!Entry->AdapterRemoved)
        return;
    DxgkpUnlinkHandleLocked(Entry);
    InsertTailList(Retired, &Entry->ListEntry);
}

static VOID
DxgkpCloseRemovedDeviceLocked(
    _Inout_ PDXGKRNL_HANDLE_ENTRY Device,
    _Inout_ PLIST_ENTRY Retired)
{
    D3DKMT_HANDLE Handle = Device->Handle;
    PLIST_ENTRY Entry;

    ASSERT(Device->Type == DxgkHandleTypeDevice);

    DxgkpCloseRemovedHandleLocked(Device, Retired);
    DxgkpForgetRemovedDeviceLocked(Handle);
    Entry = DxgkHandleTableHead.Flink;
    while (Entry != &DxgkHandleTableHead)
    {
        PDXGKRNL_HANDLE_ENTRY Child = CONTAINING_RECORD(Entry, DXGKRNL_HANDLE_ENTRY, ListEntry);

        Entry = Entry->Flink;
        if (Child->Parent == Handle && !Child->Closed)
            DxgkpCloseRemovedHandleLocked(Child, Retired);
    }
}

VOID
DxgkKeepRemovedAllocation(
    _In_ D3DKMT_HANDLE Device,
    _In_ D3DKMT_HANDLE Handle)
{
    PDXGKRNL_REMOVED_ALLOCATION Allocation;
    PDXGKRNL_HANDLE_ENTRY Entry;
    BOOLEAN Kept = FALSE;

    Allocation = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Allocation), TAG_DXGK_HANDLE);
    if (Allocation == NULL)
        return;
    Allocation->Handle = Handle;
    Allocation->Device = Device;
    ExAcquireFastMutex(&DxgkHandleTableLock);
    Entry = DxgkpFindHandleLocked(Device);
    if (Entry != NULL && !Entry->Closed && Entry->OwnerProcess != PsInitialSystemProcess)
    {
        ASSERT(Entry->Type == DxgkHandleTypeDevice);
        ASSERT(!Entry->AdapterRemoved);
        ASSERT(InterlockedCompareExchange(&Entry->Adapter->RundownStarted, 0, 0) != 0);
        InsertTailList(&DxgkRemovedAllocations, &Allocation->ListEntry);
        InsertTailList(&DxgkRemovedAllocationHash[(ULONG)Handle & (DXGKP_HANDLE_HASH_BUCKETS - 1)],
                       &Allocation->HashEntry);
        Kept = TRUE;
    }
    ExReleaseFastMutex(&DxgkHandleTableLock);
    if (!Kept)
        ExFreePoolWithTag(Allocation, TAG_DXGK_HANDLE);
}

NTSTATUS
DxgkCloseRemovedAllocations(
    _In_ D3DKMT_HANDLE Device,
    _In_ PEPROCESS OwnerProcess,
    _In_reads_(Count) CONST D3DKMT_HANDLE *Handles,
    _In_ UINT Count)
{
    PDXGKRNL_REMOVED_ALLOCATION Allocation;
    PDXGKRNL_HANDLE_ENTRY Entry;
    NTSTATUS Status;
    UINT Index;

    ASSERT(Handles != NULL);
    ASSERT(Count != 0);

    ExAcquireFastMutex(&DxgkHandleTableLock);
    Entry = DxgkpFindHandleLocked(Device);
    Status = DxgkpValidateHandleEntry(Entry, Device, DxgkHandleTypeDevice, OwnerProcess);
    if (Status == STATUS_DEVICE_REMOVED)
    {
        Status = STATUS_SUCCESS;
        for (Index = 0; Entry->AdapterRemoved && Index < Count; ++Index)
        {
            if (DxgkpFindRemovedAllocationLocked(Device, Handles[Index]) == NULL)
                Status = STATUS_INVALID_PARAMETER;
        }
        for (Index = 0; Status == STATUS_SUCCESS && Index < Count; ++Index)
        {
            Allocation = DxgkpFindRemovedAllocationLocked(Device, Handles[Index]);
            if (Allocation != NULL)
                DxgkpForgetRemovedAllocationLocked(Allocation);
        }
    }
    else if (NT_SUCCESS(Status))
    {
        Status = STATUS_INVALID_PARAMETER;
    }
    ExReleaseFastMutex(&DxgkHandleTableLock);
    return Status;
}

NTSTATUS
DxgkHandleManagerInitialize(VOID)
{
    ULONG Index;

    PAGED_CODE();

    if (DxgkHandleTableInitialized)
        return STATUS_ALREADY_INITIALIZED;
    ExInitializeFastMutex(&DxgkHandleTableLock);
    InitializeListHead(&DxgkHandleTableHead);
    for (Index = 0; Index < DXGKP_HANDLE_HASH_BUCKETS; ++Index)
    {
        InitializeListHead(&DxgkHandleHashHeads[Index]);
        InitializeListHead(&DxgkRemovedAllocationHash[Index]);
    }
    InitializeListHead(&DxgkRemovedAllocations);
    DxgkNextHandleGeneration = 0;
    DxgkHandleTableInitialized = TRUE;
    return STATUS_SUCCESS;
}

VOID
DxgkHandleManagerUninitialize(VOID)
{
    LIST_ENTRY Retired;

    PAGED_CODE();

    if (!DxgkHandleTableInitialized)
        return;
    InitializeListHead(&Retired);
    ExAcquireFastMutex(&DxgkHandleTableLock);
    while (!IsListEmpty(&DxgkHandleTableHead))
    {
        PDXGKRNL_HANDLE_ENTRY Entry = CONTAINING_RECORD(DxgkHandleTableHead.Flink, DXGKRNL_HANDLE_ENTRY, ListEntry);

        DxgkpUnlinkHandleLocked(Entry);
        InsertTailList(&Retired, &Entry->ListEntry);
    }
    while (!IsListEmpty(&DxgkRemovedAllocations))
    {
        DxgkpForgetRemovedAllocationLocked(
            CONTAINING_RECORD(DxgkRemovedAllocations.Flink, DXGKRNL_REMOVED_ALLOCATION, ListEntry));
    }
    DxgkHandleTableInitialized = FALSE;
    ExReleaseFastMutex(&DxgkHandleTableLock);
    DxgkpFreeHandleEntries(&Retired);
}

BOOLEAN
DxgkReferenceAdapter(
    _In_ PDXGKRNL_ADAPTER Adapter)
{
    if (Adapter == NULL || InterlockedCompareExchange(&Adapter->RundownStarted, 0, 0) != 0)
        return FALSE;
    if (!ExAcquireRundownProtection(&Adapter->RundownRef))
        return FALSE;
    if (InterlockedCompareExchange(&Adapter->RundownStarted, 0, 0) != 0 || Adapter->State != DxgkAdapterStateStarted)
    {
        ExReleaseRundownProtection(&Adapter->RundownRef);
        return FALSE;
    }
    return TRUE;
}

BOOLEAN
DxgkReferenceAdapterObject(
    _In_ PDXGKRNL_ADAPTER Adapter)
{
    PLIST_ENTRY Entry;
    KIRQL OldIrql;
    BOOLEAN Found = FALSE;

    if (Adapter == NULL)
        return FALSE;
    KeAcquireSpinLock(&DxgkAdapterGlobalListLock, &OldIrql);
    for (Entry = DxgkAdapterGlobalListHead.Flink; Entry != &DxgkAdapterGlobalListHead; Entry = Entry->Flink)
    {
        if (CONTAINING_RECORD(Entry, DXGKRNL_ADAPTER, GlobalAdapterListEntry) != Adapter)
            continue;
        Found = DxgkReferenceAdapter(Adapter);
        break;
    }
    KeReleaseSpinLock(&DxgkAdapterGlobalListLock, OldIrql);
    return Found;
}

VOID
DxgkDereferenceAdapter(
    _In_ PDXGKRNL_ADAPTER Adapter)
{
    ExReleaseRundownProtection(&Adapter->RundownRef);
}

BOOLEAN
DxgkBeginDeviceLifecycleOperation(
    _In_ PDXGKRNL_ADAPTER Adapter)
{
    LONG ActiveOperations;

    if (Adapter == NULL)
        return FALSE;
    ActiveOperations = InterlockedIncrement(&Adapter->DeviceLifecycleActiveOperations);
    ASSERT(ActiveOperations > 0);
    if (ActiveOperations == 1)
        KeResetEvent(&Adapter->DeviceLifecycleOperationsDrainedEvent);
    KeMemoryBarrier();
    if (InterlockedCompareExchange(&Adapter->RundownStarted, 0, 0) == 0)
        return TRUE;
    DxgkEndDeviceLifecycleOperation(Adapter);
    return FALSE;
}

VOID
DxgkEndDeviceLifecycleOperation(
    _In_ PDXGKRNL_ADAPTER Adapter)
{
    LONG ActiveOperations;

    ASSERT(Adapter != NULL);
    ActiveOperations = InterlockedDecrement(&Adapter->DeviceLifecycleActiveOperations);
    ASSERT(ActiveOperations >= 0);
    if (ActiveOperations == 0)
        KeSetEvent(&Adapter->DeviceLifecycleOperationsDrainedEvent, IO_NO_INCREMENT, FALSE);
}

VOID
DxgkWaitForDeviceLifecycleOperations(
    _In_ PDXGKRNL_ADAPTER Adapter)
{
    if (Adapter == NULL)
        return;
    while (InterlockedCompareExchange(&Adapter->DeviceLifecycleActiveOperations, 0, 0) != 0)
        KeWaitForSingleObject(&Adapter->DeviceLifecycleOperationsDrainedEvent, Executive, KernelMode, FALSE, NULL);
}

ULONG
DxgkReferenceStartedAdapters(
    _Out_writes_(Capacity) PDXGKRNL_ADAPTER *Adapters,
    _In_ ULONG Capacity)
{
    PLIST_ENTRY Entry;
    KIRQL OldIrql;
    ULONG Count = 0;

    if (Adapters == NULL || Capacity == 0)
        return 0;
    KeAcquireSpinLock(&DxgkAdapterGlobalListLock, &OldIrql);
    for (Entry = DxgkAdapterGlobalListHead.Flink; Entry != &DxgkAdapterGlobalListHead && Count < Capacity; Entry = Entry->Flink)
    {
        PDXGKRNL_ADAPTER Adapter = CONTAINING_RECORD(Entry, DXGKRNL_ADAPTER, GlobalAdapterListEntry);

        if (DxgkReferenceAdapter(Adapter))
            Adapters[Count++] = Adapter;
    }
    KeReleaseSpinLock(&DxgkAdapterGlobalListLock, OldIrql);
    return Count;
}

NTSTATUS
DxgkCreateAdapterHandle(
    _In_ PDXGKRNL_ADAPTER Adapter,
    _In_ PEPROCESS OwnerProcess,
    _Out_ D3DKMT_HANDLE *OutHandle)
{
    PDXGKRNL_PROCESS ProcessRecord = NULL;
    NTSTATUS Status;

    if (Adapter == NULL ||
        OwnerProcess == NULL ||
        OutHandle == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    *OutHandle = 0;

    if (!DxgkReferenceAdapterObject(Adapter))
        return STATUS_DELETE_PENDING;
    Status = DxgkAcquireProcessRecord(Adapter,
                                      OwnerProcess,
                                      &ProcessRecord);
    if (NT_SUCCESS(Status))
    {
        Status = DxgkpCreateHandle(DxgkHandleTypeAdapter,
                                   Adapter,
                                   Adapter,
                                   OwnerProcess,
                                   NULL,
                                   NULL,
                                   ProcessRecord,
                                   TRUE,
                                   0,
                                   OutHandle);
    }
    if (!NT_SUCCESS(Status))
    {
        if (ProcessRecord != NULL)
            DxgkDereferenceProcessRecord(ProcessRecord);
        DxgkDereferenceAdapter(Adapter);
    }
    return Status;
}

NTSTATUS
DxgkReferenceAdapterByHandle(
    _In_ D3DKMT_HANDLE Handle,
    _In_ PEPROCESS OwnerProcess,
    _Out_ PDXGKRNL_ADAPTER *OutAdapter)
{
    PDXGKRNL_HANDLE_ENTRY Entry;
    NTSTATUS Status;

    if (OwnerProcess == NULL || OutAdapter == NULL)
        return STATUS_INVALID_PARAMETER;
    *OutAdapter = NULL;
    ExAcquireFastMutex(&DxgkHandleTableLock);
    Entry = DxgkpFindHandleLocked(Handle);
    Status = DxgkpValidateHandleEntry(Entry, Handle, DxgkHandleTypeAdapter, OwnerProcess);
    if (NT_SUCCESS(Status) && !DxgkReferenceAdapter((PDXGKRNL_ADAPTER)Entry->Object))
        Status = STATUS_DELETE_PENDING;
    if (NT_SUCCESS(Status))
        *OutAdapter = (PDXGKRNL_ADAPTER)Entry->Object;
    ExReleaseFastMutex(&DxgkHandleTableLock);
    return Status;
}

NTSTATUS
DxgkCloseAdapterHandle(
    _In_ D3DKMT_HANDLE Handle,
    _In_ PEPROCESS OwnerProcess,
    _Out_ PDXGKRNL_ADAPTER *OutAdapter)
{
    PDXGKRNL_HANDLE_ENTRY Entry;
    LIST_ENTRY Retired;
    NTSTATUS Status;

    if (OwnerProcess == NULL || OutAdapter == NULL)
        return STATUS_INVALID_PARAMETER;
    *OutAdapter = NULL;
    InitializeListHead(&Retired);
    ExAcquireFastMutex(&DxgkHandleTableLock);
    Entry = DxgkpFindHandleLocked(Handle);
    Status = DxgkpValidateHandleEntry(Entry, Handle, DxgkHandleTypeAdapter, OwnerProcess);
    if (NT_SUCCESS(Status))
    {
        DxgkpUnlinkHandleLocked(Entry);
        InsertTailList(&Retired, &Entry->ListEntry);
        Entry->OwnsAdapterReference = FALSE;
        *OutAdapter = (PDXGKRNL_ADAPTER)Entry->Object;
    }
    else if (Status == STATUS_DEVICE_REMOVED)
    {
        DxgkpCloseRemovedHandleLocked(Entry, &Retired);
    }
    ExReleaseFastMutex(&DxgkHandleTableLock);
    DxgkpFreeHandleEntries(&Retired);
    return Status;
}

NTSTATUS
DxgkCreateDeviceHandle(
    _In_ PDXGKRNL_DEVICE Device,
    _In_ PEPROCESS OwnerProcess,
    _Out_ D3DKMT_HANDLE *OutHandle)
{
    if (Device == NULL || Device->Adapter == NULL || Device->OwnerProcess != OwnerProcess || InterlockedCompareExchange(&Device->Destroying, 0, 0) != 0)
        return STATUS_INVALID_PARAMETER;
    return DxgkpCreateHandle(DxgkHandleTypeDevice, Device, Device->Adapter, OwnerProcess, &Device->Destroying, &Device->TeardownClaimed, NULL, FALSE, 0, OutHandle);
}

NTSTATUS
DxgkReferenceDeviceByHandle(
    _In_ D3DKMT_HANDLE Handle,
    _In_ PEPROCESS OwnerProcess,
    _Out_ PDXGKRNL_ADAPTER *OutAdapter,
    _Out_ PDXGKRNL_DEVICE *OutDevice)
{
    PDXGKRNL_HANDLE_ENTRY Entry;
    PDXGKRNL_DEVICE Device;
    NTSTATUS Status;

    if (OwnerProcess == NULL || OutAdapter == NULL || OutDevice == NULL)
        return STATUS_INVALID_PARAMETER;
    *OutAdapter = NULL;
    *OutDevice = NULL;
    ExAcquireFastMutex(&DxgkHandleTableLock);
    Entry = DxgkpFindHandleLocked(Handle);
    Status = DxgkpValidateHandleEntry(Entry, Handle, DxgkHandleTypeDevice, OwnerProcess);
    Device = NT_SUCCESS(Status) ? (PDXGKRNL_DEVICE)Entry->Object : NULL;
    if (NT_SUCCESS(Status) && !DxgkReferenceDevice(Device))
        Status = STATUS_DELETE_PENDING;
    if (NT_SUCCESS(Status))
    {
        *OutAdapter = Device->Adapter;
        *OutDevice = Device;
    }
    ExReleaseFastMutex(&DxgkHandleTableLock);
    return Status;
}

NTSTATUS
DxgkDetachDeviceHandle(
    _In_ D3DKMT_HANDLE Handle,
    _In_ PEPROCESS OwnerProcess,
    _Out_ PDXGKRNL_DEVICE *OutDevice)
{
    PDXGKRNL_HANDLE_ENTRY Entry;
    LIST_ENTRY Retired;
    NTSTATUS Status;

    if (OwnerProcess == NULL || OutDevice == NULL)
        return STATUS_INVALID_PARAMETER;
    *OutDevice = NULL;
    InitializeListHead(&Retired);
    ExAcquireFastMutex(&DxgkHandleTableLock);
    Entry = DxgkpFindHandleLocked(Handle);
    Status = DxgkpValidateHandleEntry(Entry, Handle, DxgkHandleTypeDevice, OwnerProcess);
    if (NT_SUCCESS(Status) && !DxgkBeginDeviceLifecycleOperation(Entry->Adapter))
        Status = STATUS_DELETE_PENDING;
    if (NT_SUCCESS(Status) && !DxgkTryClaimTeardown(Entry->TeardownClaimed))
    {
        DxgkEndDeviceLifecycleOperation(Entry->Adapter);
        Status = STATUS_DELETE_PENDING;
    }
    if (NT_SUCCESS(Status))
    {
        DxgkDeviceBeginDestroy((PDXGKRNL_DEVICE)Entry->Object);
        DxgkpUnlinkHandleLocked(Entry);
        InsertTailList(&Retired, &Entry->ListEntry);
        *OutDevice = (PDXGKRNL_DEVICE)Entry->Object;
    }
    else if (Status == STATUS_DEVICE_REMOVED)
    {
        DxgkpCloseRemovedDeviceLocked(Entry, &Retired);
    }
    ExReleaseFastMutex(&DxgkHandleTableLock);
    DxgkpFreeHandleEntries(&Retired);
    return Status;
}

NTSTATUS
DxgkCreateContextHandle(
    _In_ PDXGKRNL_CONTEXT Context,
    _In_ PEPROCESS OwnerProcess,
    _Out_ D3DKMT_HANDLE *OutHandle)
{
    PDXGKRNL_HANDLE_ENTRY Entry;
    NTSTATUS Status;

    if (Context == NULL || Context->Device == NULL || Context->Device->OwnerProcess != OwnerProcess || InterlockedCompareExchange(&Context->Destroying, 0, 0) != 0 || InterlockedCompareExchange(&Context->Device->Destroying, 0, 0) != 0)
        return STATUS_INVALID_PARAMETER;
    Status = DxgkpCreateHandle(DxgkHandleTypeContext, Context, Context->Device->Adapter, OwnerProcess, &Context->Destroying, &Context->TeardownClaimed, NULL, FALSE, Context->Device->Handle, OutHandle);
    if (NT_SUCCESS(Status) && Context->Device->Adapter->HwSchEnabled && Context->UserModeCreateFlags.HwQueueSupported)
    {
        ExAcquireFastMutex(&DxgkHandleTableLock);
        Entry = DxgkpFindHandleLocked(*OutHandle);
        ASSERT(Entry != NULL);
        ASSERT(Entry->Object == Context);
        Entry->HardwareContext = TRUE;
        ExReleaseFastMutex(&DxgkHandleTableLock);
    }
    return Status;
}

BOOLEAN
DxgkIsHardwareContextHandle(
    _In_ D3DKMT_HANDLE Handle)
{
    PDXGKRNL_HANDLE_ENTRY Entry;
    BOOLEAN Hardware;

    ExAcquireFastMutex(&DxgkHandleTableLock);
    Entry = DxgkpFindHandleLocked(Handle);
    Hardware = Entry != NULL && Entry->HardwareContext;
    ASSERT(!Hardware || Entry->Type == DxgkHandleTypeContext);
    ExReleaseFastMutex(&DxgkHandleTableLock);
    return Hardware;
}

NTSTATUS
DxgkReferenceContextByHandle(
    _In_ D3DKMT_HANDLE Handle,
    _In_ PEPROCESS OwnerProcess,
    _Out_ PDXGKRNL_ADAPTER *OutAdapter,
    _Out_ PDXGKRNL_DEVICE *OutDevice,
    _Out_ PDXGKRNL_CONTEXT *OutContext)
{
    PDXGKRNL_HANDLE_ENTRY Entry;
    PDXGKRNL_CONTEXT Context;
    NTSTATUS Status;

    if (OwnerProcess == NULL || OutAdapter == NULL || OutDevice == NULL || OutContext == NULL)
        return STATUS_INVALID_PARAMETER;
    *OutAdapter = NULL;
    *OutDevice = NULL;
    *OutContext = NULL;
    ExAcquireFastMutex(&DxgkHandleTableLock);
    Entry = DxgkpFindHandleLocked(Handle);
    Status = DxgkpValidateHandleEntry(Entry, Handle, DxgkHandleTypeContext, OwnerProcess);
    Context = NT_SUCCESS(Status) ? (PDXGKRNL_CONTEXT)Entry->Object : NULL;
    if (NT_SUCCESS(Status) && !DxgkReferenceContext(Context))
        Status = STATUS_DELETE_PENDING;
    if (NT_SUCCESS(Status))
    {
        *OutAdapter = Context->Device->Adapter;
        *OutDevice = Context->Device;
        *OutContext = Context;
    }
    ExReleaseFastMutex(&DxgkHandleTableLock);
    return Status;
}

static VOID
DxgkpRemoveObjectHandle(
    _In_ DXGKRNL_HANDLE_TYPE Type,
    _In_ PVOID Object)
{
    PDXGKRNL_HANDLE_ENTRY Found = NULL;
    PLIST_ENTRY Entry;

    if (!DxgkHandleTableInitialized || Object == NULL)
        return;
    ExAcquireFastMutex(&DxgkHandleTableLock);
    for (Entry = DxgkHandleTableHead.Flink; Entry != &DxgkHandleTableHead; Entry = Entry->Flink)
    {
        PDXGKRNL_HANDLE_ENTRY HandleEntry = CONTAINING_RECORD(Entry, DXGKRNL_HANDLE_ENTRY, ListEntry);

        if (HandleEntry->Type != Type || HandleEntry->Object != Object)
            continue;
        DxgkpUnlinkHandleLocked(HandleEntry);
        Found = HandleEntry;
        break;
    }
    ExReleaseFastMutex(&DxgkHandleTableLock);
    if (Found != NULL)
        DxgkpFreeHandleEntry(Found);
}

NTSTATUS
DxgkCreateOwnedHandle(
    _In_ DXGKRNL_HANDLE_TYPE Type,
    _In_ PVOID Object,
    _In_ PDXGKRNL_ADAPTER Adapter,
    _In_ PEPROCESS OwnerProcess,
    _In_opt_ volatile LONG *Destroying,
    _Inout_ volatile LONG *TeardownClaimed,
    _Out_ D3DKMT_HANDLE *OutHandle)
{
    if (Type < DxgkHandleTypeSynchronizationObject || Type > DxgkHandleTypeHwQueue)
        return STATUS_INVALID_PARAMETER;
    if (TeardownClaimed == NULL)
        return STATUS_INVALID_PARAMETER;
    return DxgkpCreateHandle(Type, Object, Adapter, OwnerProcess, Destroying, TeardownClaimed, NULL, FALSE, 0, OutHandle);
}

NTSTATUS
DxgkReferenceOwnedHandle(
    _In_ D3DKMT_HANDLE Handle,
    _In_ DXGKRNL_HANDLE_TYPE Type,
    _In_opt_ PEPROCESS OwnerProcess,
    _In_ PDXGKRNL_HANDLE_REFERENCE_ROUTINE ReferenceRoutine,
    _Out_ PVOID *OutObject)
{
    PDXGKRNL_HANDLE_ENTRY Entry;
    NTSTATUS Status;

    if (ReferenceRoutine == NULL || OutObject == NULL)
        return STATUS_INVALID_PARAMETER;
    *OutObject = NULL;
    ExAcquireFastMutex(&DxgkHandleTableLock);
    Entry = DxgkpFindHandleLocked(Handle);
    if (OwnerProcess != NULL)
        Status = DxgkpValidateHandleEntry(Entry, Handle, Type, OwnerProcess);
    else if (DxgkpHandleType(Handle) != Type)
        Status = STATUS_INVALID_PARAMETER;
    else if (Entry == NULL || Entry->Type != Type)
        Status = STATUS_INVALID_PARAMETER;
    else
        Status = STATUS_SUCCESS;
    if (NT_SUCCESS(Status) && !ReferenceRoutine(Entry->Object))
        Status = STATUS_DELETE_PENDING;
    if (NT_SUCCESS(Status))
        *OutObject = Entry->Object;
    ExReleaseFastMutex(&DxgkHandleTableLock);
    return Status;
}

NTSTATUS
DxgkDetachOwnedHandle(
    _In_ D3DKMT_HANDLE Handle,
    _In_ DXGKRNL_HANDLE_TYPE Type,
    _In_ PEPROCESS OwnerProcess,
    _Out_ PVOID *OutObject)
{
    PDXGKRNL_HANDLE_ENTRY Entry;
    LIST_ENTRY Retired;
    NTSTATUS Status;

    if (OwnerProcess == NULL || OutObject == NULL)
        return STATUS_INVALID_PARAMETER;
    *OutObject = NULL;
    InitializeListHead(&Retired);
    ExAcquireFastMutex(&DxgkHandleTableLock);
    Entry = DxgkpFindHandleLocked(Handle);
    Status = DxgkpValidateHandleEntry(Entry, Handle, Type, OwnerProcess);
    if (NT_SUCCESS(Status) && !DxgkTryClaimTeardown(Entry->TeardownClaimed))
        Status = STATUS_DELETE_PENDING;
    if (NT_SUCCESS(Status))
    {
        if (Entry->Destroying != NULL)
            InterlockedExchange(Entry->Destroying, 1);
        DxgkpUnlinkHandleLocked(Entry);
        InsertTailList(&Retired, &Entry->ListEntry);
        *OutObject = Entry->Object;
    }
    else if (Status == STATUS_DEVICE_REMOVED)
    {
        DxgkpCloseRemovedHandleLocked(Entry, &Retired);
    }
    ExReleaseFastMutex(&DxgkHandleTableLock);
    DxgkpFreeHandleEntries(&Retired);
    return Status;
}

VOID
DxgkRemoveOwnedHandleObject(
    _In_ DXGKRNL_HANDLE_TYPE Type,
    _In_ PVOID Object)
{
    DxgkpRemoveObjectHandle(Type, Object);
}

BOOLEAN
DxgkReferenceLiveContext(
    _In_ PDXGKRNL_ADAPTER Adapter,
    _In_ PVOID Candidate)
{
    BOOLEAN Referenced = FALSE;
    PLIST_ENTRY Link;

    PAGED_CODE();
    ASSERT(Adapter != NULL);
    ASSERT(Candidate != NULL);
    ExAcquireFastMutex(&DxgkHandleTableLock);
    for (Link = DxgkHandleTableHead.Flink; Link != &DxgkHandleTableHead; Link = Link->Flink)
    {
        PDXGKRNL_HANDLE_ENTRY Entry = CONTAINING_RECORD(Link, DXGKRNL_HANDLE_ENTRY, ListEntry);

        if (Entry->Type != DxgkHandleTypeContext || Entry->Object != Candidate || Entry->Adapter != Adapter)
            continue;
        Referenced = DxgkReferenceContext(Candidate);
        break;
    }
    ExReleaseFastMutex(&DxgkHandleTableLock);
    return Referenced;
}

VOID
DxgkRemoveDeviceHandleObject(
    _In_ PDXGKRNL_DEVICE Device)
{
    DxgkpRemoveObjectHandle(DxgkHandleTypeDevice, Device);
}

VOID
DxgkRemoveContextHandleObject(
    _In_ PDXGKRNL_CONTEXT Context)
{
    DxgkpRemoveObjectHandle(DxgkHandleTypeContext, Context);
}

NTSTATUS
DxgkDetachContextHandle(
    _In_ D3DKMT_HANDLE Handle,
    _In_ PEPROCESS OwnerProcess,
    _Out_ PDXGKRNL_CONTEXT *OutContext)
{
    PDXGKRNL_HANDLE_ENTRY Entry;
    LIST_ENTRY Retired;
    NTSTATUS Status;

    if (OwnerProcess == NULL || OutContext == NULL)
        return STATUS_INVALID_PARAMETER;
    *OutContext = NULL;
    InitializeListHead(&Retired);
    ExAcquireFastMutex(&DxgkHandleTableLock);
    Entry = DxgkpFindHandleLocked(Handle);
    Status = DxgkpValidateHandleEntry(Entry, Handle, DxgkHandleTypeContext, OwnerProcess);
    if (NT_SUCCESS(Status) && !DxgkTryClaimTeardown(Entry->TeardownClaimed))
        Status = STATUS_DELETE_PENDING;
    if (NT_SUCCESS(Status))
    {
        InterlockedExchange(&((PDXGKRNL_CONTEXT)Entry->Object)->Destroying, 1);
        DxgkpUnlinkHandleLocked(Entry);
        InsertTailList(&Retired, &Entry->ListEntry);
        *OutContext = (PDXGKRNL_CONTEXT)Entry->Object;
    }
    else if (Status == STATUS_DEVICE_REMOVED)
    {
        DxgkpCloseRemovedHandleLocked(Entry, &Retired);
    }
    ExReleaseFastMutex(&DxgkHandleTableLock);
    DxgkpFreeHandleEntries(&Retired);
    return Status;
}

static BOOLEAN
DxgkpKeepsRemovedHandle(
    _In_ PDXGKRNL_HANDLE_ENTRY Entry)
{
    return !Entry->Closed && Entry->OwnerProcess != PsInitialSystemProcess;
}

static VOID
DxgkpMarkHandleRemovedLocked(
    _Inout_ PDXGKRNL_HANDLE_ENTRY Entry)
{
    ASSERT(KeGetCurrentIrql() == APC_LEVEL);
    ASSERT(!Entry->AdapterRemoved);
    ASSERT(!Entry->Closed);

    Entry->Object = NULL;
    Entry->Adapter = NULL;
    Entry->ProcessRecord = NULL;
    Entry->OwnsAdapterReference = FALSE;
    Entry->Destroying = NULL;
    Entry->TeardownClaimed = NULL;
    Entry->AdapterRemoved = TRUE;
}

static VOID
DxgkpPurgeHandles(
    _In_opt_ PEPROCESS Process,
    _In_opt_ PDXGKRNL_ADAPTER Adapter)
{
    LIST_ENTRY Retired;
    PLIST_ENTRY Entry;

    InitializeListHead(&Retired);
    ExAcquireFastMutex(&DxgkHandleTableLock);
    Entry = DxgkHandleTableHead.Flink;
    while (Entry != &DxgkHandleTableHead)
    {
        PDXGKRNL_HANDLE_ENTRY HandleEntry = CONTAINING_RECORD(Entry, DXGKRNL_HANDLE_ENTRY, ListEntry);
        PLIST_ENTRY Next = Entry->Flink;

        if ((Process == NULL || HandleEntry->OwnerProcess == Process) && (Adapter == NULL || HandleEntry->Adapter == Adapter))
        {
            if (!HandleEntry->AdapterRemoved)
            {
                if (HandleEntry->Type == DxgkHandleTypeDevice)
                    DxgkDeviceBeginDestroy((PDXGKRNL_DEVICE)HandleEntry->Object);
                else if (HandleEntry->Type == DxgkHandleTypeContext || HandleEntry->Type == DxgkHandleTypeHwQueue)
                    InterlockedExchange(&((PDXGKRNL_CONTEXT)HandleEntry->Object)->Destroying, 1);
            }
            else if (HandleEntry->Type == DxgkHandleTypeDevice)
            {
                DxgkpForgetRemovedDeviceLocked(HandleEntry->Handle);
            }
            if (Adapter != NULL && DxgkpKeepsRemovedHandle(HandleEntry))
            {
                ASSERT(HandleEntry->ProcessRecord == NULL);
                ASSERT(!HandleEntry->OwnsAdapterReference);
                DxgkpMarkHandleRemovedLocked(HandleEntry);
                Entry = Next;
                continue;
            }
            DxgkpUnlinkHandleLocked(HandleEntry);
            InsertTailList(&Retired, &HandleEntry->ListEntry);
        }
        Entry = Next;
    }
    ExReleaseFastMutex(&DxgkHandleTableLock);
    DxgkpFreeHandleEntries(&Retired);
}

VOID
DxgkPurgeProcessHandles(
    _In_ PEPROCESS Process)
{
    if (DxgkHandleTableInitialized && Process != NULL)
        DxgkpPurgeHandles(Process, NULL);
}

VOID
DxgkPurgeAdapterHandles(
    _In_ PDXGKRNL_ADAPTER Adapter)
{
    if (DxgkHandleTableInitialized && Adapter != NULL)
        DxgkpPurgeHandles(NULL, Adapter);
}

static VOID
DxgkpPurgeAdapterOpenHandles(
    _In_ PDXGKRNL_ADAPTER Adapter)
{
    PDXGKRNL_HANDLE_ENTRY Found;
    PDXGKRNL_PROCESS ProcessRecord;
    PLIST_ENTRY Entry;
    BOOLEAN Kept;

    for (;;)
    {
        Found = NULL;
        ProcessRecord = NULL;
        Kept = FALSE;
        ExAcquireFastMutex(&DxgkHandleTableLock);
        for (Entry = DxgkHandleTableHead.Flink; Entry != &DxgkHandleTableHead && Found == NULL; Entry = Entry->Flink)
        {
            PDXGKRNL_HANDLE_ENTRY HandleEntry = CONTAINING_RECORD(Entry, DXGKRNL_HANDLE_ENTRY, ListEntry);

            if (HandleEntry->Adapter == Adapter && HandleEntry->Type == DxgkHandleTypeAdapter)
                Found = HandleEntry;
        }
        if (Found != NULL)
        {
            ASSERT(Found->OwnsAdapterReference);
            Kept = DxgkpKeepsRemovedHandle(Found);
            if (Kept)
            {
                ProcessRecord = Found->ProcessRecord;
                DxgkpMarkHandleRemovedLocked(Found);
            }
            else
            {
                DxgkpUnlinkHandleLocked(Found);
            }
        }
        ExReleaseFastMutex(&DxgkHandleTableLock);
        if (Found == NULL)
            break;
        if (!Kept)
        {
            DxgkpFreeHandleEntry(Found);
            continue;
        }
        if (ProcessRecord != NULL)
            DxgkDereferenceProcessRecord(ProcessRecord);
        DxgkDereferenceAdapter(Adapter);
    }
}

VOID
DxgkBeginAdapterRundown(
    _In_ PDXGKRNL_ADAPTER Adapter)
{
    if (Adapter == NULL)
        return;
    if (InterlockedCompareExchange(&Adapter->RundownStarted, 1, 0) != 0)
        return;
    if (Adapter->State == DxgkAdapterStateStarted)
        InterlockedCompareExchange((volatile LONG *)&Adapter->State, DxgkAdapterStateStopping, DxgkAdapterStateStarted);
    DxgkpPurgeAdapterOpenHandles(Adapter);
}

VOID
DxgkWaitForAdapterRundown(
    _In_ PDXGKRNL_ADAPTER Adapter)
{
    if (Adapter != NULL && InterlockedCompareExchange(&Adapter->RundownStarted, 0, 0) != 0)
        ExWaitForRundownProtectionRelease(&Adapter->RundownRef);
}

VOID
DxgkReinitializeAdapterRundown(
    _In_ PDXGKRNL_ADAPTER Adapter)
{
    if (Adapter == NULL || InterlockedCompareExchange(&Adapter->RundownStarted, 0, 0) == 0)
        return;
    ExReInitializeRundownProtection(&Adapter->RundownRef);
    InterlockedExchange(&Adapter->RundownStarted, 0);
}
