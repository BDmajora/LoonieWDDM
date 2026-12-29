/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     A program can still name and close its objects after their adapter is gone
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "drivers/directx/dxgkrnl/handles.c"
#include <hostrt.h>

LIST_ENTRY DxgkAdapterGlobalListHead;
KSPIN_LOCK DxgkAdapterGlobalListLock;

static ULONG ProcessReferences, RecordReferences;
static DXGKRNL_PROCESS Record;
static union { ULONG64 Align; UCHAR Bytes[4096]; } First, Second, System;
#define FIRST ((PEPROCESS)&First)
#define SECOND ((PEPROCESS)&Second)

LONG_PTR FASTCALL ObfReferenceObject(PVOID Object) { (void)Object; return ++ProcessReferences; }
LONG_PTR FASTCALL ObfDereferenceObject(PVOID Object)
{
    (void)Object;
    HOST_CHECK(ProcessReferences != 0);
    return --ProcessReferences;
}
BOOLEAN DxgkIsProcessExiting(PEPROCESS Process) { (void)Process; return FALSE; }
NTSTATUS DxgkAcquireProcessRecord(PDXGKRNL_ADAPTER Adapter, PEPROCESS Process, PDXGKRNL_PROCESS *Out)
{
    (void)Adapter; (void)Process;
    ++RecordReferences;
    *Out = &Record;
    return STATUS_SUCCESS;
}
VOID DxgkDereferenceProcessRecord(PDXGKRNL_PROCESS Process)
{
    HOST_CHECK(Process == &Record && RecordReferences != 0);
    --RecordReferences;
}
VOID DxgkDeviceBeginDestroy(PDXGKRNL_DEVICE Device) { InterlockedExchange(&Device->Destroying, 1); }
BOOLEAN DxgkReferenceDevice(PDXGKRNL_DEVICE Device) { (void)Device; return TRUE; }
BOOLEAN DxgkReferenceContext(PDXGKRNL_CONTEXT Context) { (void)Context; return TRUE; }
static BOOLEAN ReferenceAny(PVOID Object) { (void)Object; return TRUE; }

typedef struct
{
    PDXGKRNL_ADAPTER Adapter;
    PDXGKRNL_DEVICE Device;
    PDXGKRNL_CONTEXT Context;
    LONG Destroying, Claimed;
    D3DKMT_HANDLE hAdapter, hDevice, hContext, hSync;
} CLIENT;

static void Open(CLIENT *Client, PDXGKRNL_ADAPTER Adapter, PEPROCESS Process)
{
    RtlZeroMemory(Client, sizeof(*Client));
    Client->Adapter = Adapter;
    Client->Device = ExAllocatePoolZero(NonPagedPool, sizeof(*Client->Device), 'tseT');
    Client->Context = ExAllocatePoolZero(NonPagedPool, sizeof(*Client->Context), 'tseT');
    Client->Device->Adapter = Adapter;
    Client->Device->OwnerProcess = Process;
    Client->Context->Device = Client->Device;
    HOST_CHECK(DxgkCreateAdapterHandle(Adapter, Process, &Client->hAdapter) == STATUS_SUCCESS);
    HOST_CHECK(DxgkCreateDeviceHandle(Client->Device, Process, &Client->hDevice) == STATUS_SUCCESS);
    Client->Device->Handle = Client->hDevice;
    HOST_CHECK(DxgkCreateContextHandle(Client->Context, Process, &Client->hContext) == STATUS_SUCCESS);
    HOST_CHECK(DxgkCreateOwnedHandle(DxgkHandleTypeSynchronizationObject, Client, Adapter, Process,
                                     &Client->Destroying, &Client->Claimed, &Client->hSync) == STATUS_SUCCESS);
}

static void Free(CLIENT *Client)
{
    ExFreePoolWithTag(Client->Context, 'tseT');
    ExFreePoolWithTag(Client->Device, 'tseT');
    Client->Device = NULL;
    Client->Context = NULL;
}

static NTSTATUS UseAdapter(CLIENT *Client, PEPROCESS Process)
{
    PDXGKRNL_ADAPTER Adapter;
    NTSTATUS Status = DxgkReferenceAdapterByHandle(Client->hAdapter, Process, &Adapter);

    if (NT_SUCCESS(Status))
        DxgkDereferenceAdapter(Adapter);
    return Status;
}

static NTSTATUS UseDevice(CLIENT *Client, PEPROCESS Process)
{
    PDXGKRNL_ADAPTER Adapter;
    PDXGKRNL_DEVICE Device;

    return DxgkReferenceDeviceByHandle(Client->hDevice, Process, &Adapter, &Device);
}

static NTSTATUS UseContext(CLIENT *Client, PEPROCESS Process)
{
    PDXGKRNL_ADAPTER Adapter;
    PDXGKRNL_DEVICE Device;
    PDXGKRNL_CONTEXT Context;

    return DxgkReferenceContextByHandle(Client->hContext, Process, &Adapter, &Device, &Context);
}

static NTSTATUS UseSync(CLIENT *Client, PEPROCESS Process)
{
    PVOID Object;

    return DxgkReferenceOwnedHandle(Client->hSync, DxgkHandleTypeSynchronizationObject, Process, ReferenceAny, &Object);
}

static NTSTATUS CloseContext(CLIENT *Client, PEPROCESS Process)
{
    PDXGKRNL_CONTEXT Context;

    return DxgkDetachContextHandle(Client->hContext, Process, &Context);
}

static NTSTATUS CloseSync(CLIENT *Client, PEPROCESS Process)
{
    PVOID Object;

    return DxgkDetachOwnedHandle(Client->hSync, DxgkHandleTypeSynchronizationObject, Process, &Object);
}

static NTSTATUS CloseDevice(CLIENT *Client, PEPROCESS Process)
{
    PDXGKRNL_DEVICE Device;

    return DxgkDetachDeviceHandle(Client->hDevice, Process, &Device);
}

static NTSTATUS CloseAdapterHandle(CLIENT *Client, PEPROCESS Process)
{
    PDXGKRNL_ADAPTER Adapter;

    return DxgkCloseAdapterHandle(Client->hAdapter, Process, &Adapter);
}

#define CHECK(Call, Expected) \
    do { NTSTATUS Got = (Call); HOST_CHECK_MSG(Got == (Expected), "%s is %#x", #Call, (unsigned)Got); } while (0)

int main(void)
{
    PDXGKRNL_ADAPTER Adapter = ExAllocatePoolZero(NonPagedPool, sizeof(*Adapter), 'tseT');
    CLIENT A, B, C, D;
    D3DKMT_HANDLE List[3];

    PsInitialSystemProcess = (PEPROCESS)&System;
    ExInitializeRundownProtection(&Adapter->RundownRef);
    Adapter->State = DxgkAdapterStateStarted;
    KeInitializeSpinLock(&DxgkAdapterGlobalListLock);
    InitializeListHead(&DxgkAdapterGlobalListHead);
    InsertTailList(&DxgkAdapterGlobalListHead, &Adapter->GlobalAdapterListEntry);
    HOST_CHECK(DxgkHandleManagerInitialize() == STATUS_SUCCESS);
    Open(&A, Adapter, FIRST);
    Open(&B, Adapter, FIRST);
    Open(&C, Adapter, SECOND);
    Open(&D, Adapter, PsInitialSystemProcess);

    CHECK(CloseContext(&B, FIRST), STATUS_SUCCESS);
    CHECK(CloseContext(&B, FIRST), STATUS_INVALID_PARAMETER);

    DxgkBeginAdapterRundown(Adapter);
    HOST_CHECK(RecordReferences == 0);
    CHECK(UseAdapter(&A, FIRST), STATUS_DEVICE_REMOVED);
    CHECK(UseDevice(&A, FIRST), STATUS_DEVICE_REMOVED);
    CHECK(UseContext(&A, FIRST), STATUS_DEVICE_REMOVED);
    CHECK(UseSync(&A, FIRST), STATUS_DEVICE_REMOVED);
    CHECK(CloseSync(&B, FIRST), STATUS_DEVICE_REMOVED);
    CHECK(CloseSync(&B, FIRST), STATUS_INVALID_PARAMETER);

    DxgkKeepRemovedAllocation(A.hDevice, 0x1234);
    DxgkKeepRemovedAllocation(A.hDevice, 0x5678);
    DxgkKeepRemovedAllocation(C.hDevice, 0x9ABC);
    DxgkKeepRemovedAllocation(D.hDevice, 0xDEF0);
    DxgkPurgeAdapterHandles(Adapter);
    Free(&A);
    Free(&B);
    Free(&C);
    Free(&D);
    ExFreePoolWithTag(Adapter, 'tseT');

    CHECK(UseAdapter(&A, SECOND), STATUS_ACCESS_DENIED);
    CHECK(UseAdapter(&A, FIRST), STATUS_DEVICE_REMOVED);
    CHECK(UseDevice(&A, FIRST), STATUS_DEVICE_REMOVED);
    CHECK(UseContext(&A, FIRST), STATUS_DEVICE_REMOVED);
    CHECK(UseSync(&A, FIRST), STATUS_DEVICE_REMOVED);
    CHECK(CloseSync(&B, FIRST), STATUS_INVALID_PARAMETER);
    CHECK(UseAdapter(&D, PsInitialSystemProcess), STATUS_INVALID_PARAMETER);
    CHECK(UseDevice(&D, PsInitialSystemProcess), STATUS_INVALID_PARAMETER);

    List[0] = 0x1234;
    List[1] = 0x9ABC;
    CHECK(DxgkCloseRemovedAllocations(A.hDevice, FIRST, List, 2), STATUS_INVALID_PARAMETER);
    CHECK(DxgkCloseRemovedAllocations(A.hDevice, SECOND, List, 1), STATUS_ACCESS_DENIED);
    CHECK(DxgkCloseRemovedAllocations(A.hDevice, FIRST, List, 1), STATUS_SUCCESS);
    CHECK(DxgkCloseRemovedAllocations(A.hDevice, FIRST, List, 1), STATUS_INVALID_PARAMETER);

    CHECK(CloseContext(&A, FIRST), STATUS_DEVICE_REMOVED);
    CHECK(CloseContext(&A, FIRST), STATUS_INVALID_PARAMETER);
    CHECK(CloseDevice(&C, SECOND), STATUS_DEVICE_REMOVED);
    CHECK(CloseDevice(&C, SECOND), STATUS_INVALID_PARAMETER);
    CHECK(CloseContext(&C, SECOND), STATUS_INVALID_PARAMETER);
    CHECK(DxgkCloseRemovedAllocations(C.hDevice, SECOND, List + 1, 1), STATUS_INVALID_PARAMETER);
    CHECK(CloseSync(&C, SECOND), STATUS_DEVICE_REMOVED);
    CHECK(CloseSync(&C, SECOND), STATUS_INVALID_PARAMETER);
    CHECK(CloseAdapterHandle(&C, SECOND), STATUS_DEVICE_REMOVED);
    CHECK(CloseAdapterHandle(&C, SECOND), STATUS_INVALID_PARAMETER);

    DxgkPurgeProcessHandles(FIRST);
    CHECK(UseDevice(&A, FIRST), STATUS_INVALID_PARAMETER);
    HOST_CHECK(ProcessReferences == 0);
    HOST_CHECK(IsListEmpty(&DxgkHandleTableHead));
    HOST_CHECK(IsListEmpty(&DxgkRemovedAllocations));
    return HOST_CHECK_DONE();
}
