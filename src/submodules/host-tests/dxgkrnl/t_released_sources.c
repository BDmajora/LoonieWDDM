/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     A living process that gives its sources back leaves them hidden, and its next flip is refused
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "drivers/directx/dxgkrnl/dxgkrnl_private.h"
#include <hostrt.h>

#include "drivers/directx/dxgkrnl/vidpn.c"
#include "drivers/directx/dxgkrnl/display.c"
#include "drivers/directx/dxgkrnl/display_core.c"
#include "drivers/directx/dxgkrnl/adapter.c"
#include "drivers/directx/dxgkrnl/present.c"
#include "drivers/directx/dxgkrnl/present_queue_core.c"
#include "drivers/directx/dxgkrnl/dma.c"

#define SOURCES 2

static DXGKRNL_ADAPTER Adapter;
static DXGKRNL_MINIPORT_CONTEXT Miniport;
static DXGKRNL_DEVICE First, Second, Stranger;
static DXGKVMM_ALLOCATION Frame[SOURCES];
static ULONG Mine, Theirs;
static LONG AdapterReferences, DeviceReferences, FrameReferences;
static ULONG Hidden[SOURCES], Shown, Repaints;
static PCSTR Case;

DPT_BANK g_DxgPresentTrace;
static KEVENT DwmEvent;
static POBJECT_TYPE EventType;
POBJECT_TYPE *ExEventObjectType = &EventType;

NTSTATUS NTAPI ZwCreateEvent(PHANDLE Handle, ACCESS_MASK Access, POBJECT_ATTRIBUTES Attributes, EVENT_TYPE Type, BOOLEAN State)
{
    *Handle = &DwmEvent;
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI ZwClose(HANDLE Handle) { return STATUS_SUCCESS; }

NTSTATUS NTAPI ObReferenceObjectByHandle(HANDLE Handle, ACCESS_MASK Access, POBJECT_TYPE Type, KPROCESSOR_MODE Mode, PVOID *Object,
                                         POBJECT_HANDLE_INFORMATION Information)
{
    *Object = Handle;
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI
KeWaitForSingleObject(PVOID Object, KWAIT_REASON WaitReason, KPROCESSOR_MODE WaitMode, BOOLEAN Alertable, PLARGE_INTEGER Timeout)
{
    PKMUTEX Mutex = Object;

    if (Mutex->Header.Type == MutantObject)
    {
        HOST_CHECK_MSG(Mutex->OwnerThread == NULL, "%s: a mutex is taken twice", Case);
        Mutex->OwnerThread = (PKTHREAD)PsGetCurrentThread();
    }
    return STATUS_SUCCESS;
}

LONG NTAPI KeReleaseMutex(PRKMUTEX Mutex, BOOLEAN Wait)
{
    HOST_CHECK_MSG(Mutex->OwnerThread == (PKTHREAD)PsGetCurrentThread(), "%s: a mutex is released twice", Case);
    Mutex->OwnerThread = NULL;
    return 0;
}

BOOLEAN DxgkBeginKmdTransaction(PDXGKRNL_ADAPTER a) { return TRUE; }
VOID DxgkGammaOwnersChanged(PDXGKRNL_ADAPTER a, ULONG Sources) { }
VOID DxgkEndKmdTransaction(PDXGKRNL_ADAPTER a) { }
BOOLEAN DxgkCapsCoreInterfaceVersionAtLeast(ULONG Version, ULONG Level) { return TRUE; }
VOID DxgkVidMmDereferenceAllocation(PDXGKVMM_ALLOCATION Allocation) { FrameReferences--; }
VOID DxgkVidMmReleaseSubmissionResidencyPin(PDXGKVMM_ALLOCATION Allocation) { }
BOOLEAN DxgkReferenceDevice(PDXGKRNL_DEVICE d) { DeviceReferences++; return TRUE; }
VOID DxgkDereferenceDevice(PDXGKRNL_DEVICE d) { DeviceReferences--; }

static NTSTATUS APIENTRY DriverVisibility(IN_CONST_HANDLE Context, IN_CONST_PDXGKARG_SETVIDPNSOURCEVISIBILITY Args)
{
    HOST_CHECK(Args->VidPnSourceId < SOURCES);
    if (Args->Visible)
        Shown++;
    else
        Hidden[Args->VidPnSourceId]++;
    return STATUS_SUCCESS;
}

BOOLEAN DxgkReferenceAdapter(PDXGKRNL_ADAPTER a) { AdapterReferences++; return TRUE; }
VOID DxgkDereferenceAdapter(PDXGKRNL_ADAPTER a) { AdapterReferences--; }

PIO_WORKITEM NTAPI IoAllocateWorkItem(PDEVICE_OBJECT DeviceObject) { return (PIO_WORKITEM)&Repaints; }

VOID NTAPI IoQueueWorkItem(PIO_WORKITEM Item, PIO_WORKITEM_ROUTINE Routine, WORK_QUEUE_TYPE Type, PVOID Context)
{
    PDXGKP_REPAINT_WORK Work = Context;

    HOST_CHECK(Routine == DxgkpDisplayRepaintWorker);
    HOST_CHECK_MSG(Adapter.RepaintQueued == 1, "%s: the repaint is not marked", Case);
    HOST_CHECK_MSG(g_SourceOwnerMutex.Owner == NULL, "%s: the owners are locked", Case);
    Repaints++;
    ExFreePoolWithTag(Work, TAG_DXGK_RESOURCES);
    DxgkDereferenceAdapter(&Adapter);
    Adapter.RepaintQueued = 0;
}

static VOID InitDevice(PDXGKRNL_DEVICE Device, PVOID Process, D3DKMT_HANDLE Handle)
{
    RtlZeroMemory(Device, sizeof(*Device));
    Device->Adapter = &Adapter;
    Device->Handle = Handle;
    Device->OwnerProcess = (PEPROCESS)Process;
    Device->ExecutionState = D3DKMT_DEVICEEXECUTION_ACTIVE;
}

static VOID Start(PCSTR Name)
{
    ULONG i;

    Case = Name;
    RtlZeroMemory(&Adapter, sizeof(Adapter));
    RtlZeroMemory(&Miniport, sizeof(Miniport));
    RtlZeroMemory(Hidden, sizeof(Hidden));
    Shown = 0;
    Repaints = 0;
    InitializeListHead(&Adapter.ChildListHead);
    Adapter.MiniportContext = &Miniport;
    Adapter.NumberOfVideoPresentSources = SOURCES;
    Adapter.NodeCount = 1;
    Adapter.State = DxgkAdapterStateStarted;
    KeInitializeMutex(&Adapter.VidPnMutex, 0);
    KeInitializeMutex(&Adapter.VsyncControlMutex, 0);
    KeInitializeMutex(&Adapter.PresentLifecycleMutex, 0);
    KeInitializeMutex(&Adapter.SharedPrimaryMutex, 0);
    KeInitializeEvent(&Adapter.PresentQueueCallsDrainedEvent, NotificationEvent, TRUE);
    Miniport.InitData.s.DxgkDdiSetVidPnSourceVisibility = DriverVisibility;
    InitDevice(&First, &Mine, 1);
    InitDevice(&Second, &Mine, 2);
    InitDevice(&Stranger, &Theirs, 3);
    DxgkpEnsureSourceOwnerMutex();
    HOST_CHECK(DxgkPresentInit(&Adapter) == STATUS_SUCCESS);
    FrameReferences = 0;
    for (i = 0; i < SOURCES; i++)
        RtlZeroMemory(&Frame[i], sizeof(Frame[i]));
}

static VOID Own(PDXGKRNL_DEVICE Device, ULONG Source, D3DKMT_VIDPNSOURCEOWNER_TYPE Type)
{
    PDXGKP_SOURCE_OWNER_ADAPTER_STATE State;

    ExAcquireFastMutex(&g_SourceOwnerMutex);
    State = DxgkpFindSourceOwnerAdapterLocked(&Adapter);
    if (State == NULL)
    {
        State = ExAllocatePoolZero(NonPagedPool, sizeof(*State), TAG_DXGK_SOURCE_OWNER);
        State->Adapter = &Adapter;
        InsertTailList(&g_SourceOwnerAdapterList, &State->Entry);
    }
    State->Owners[Source].OwnerDevice = Device;
    State->Owners[Source].OwnerType = Type;
    ExReleaseFastMutex(&g_SourceOwnerMutex);
    Frame[Source].Device = Device;
    FrameReferences++;
    ((PDXGKRNL_PRESENT_QUEUE)Adapter.PresentQueues)[Source].MmioCurrentAllocation = &Frame[Source];
}

static PDXGKVMM_ALLOCATION Scanned(ULONG Source)
{
    return ((PDXGKRNL_PRESENT_QUEUE)Adapter.PresentQueues)[Source].MmioCurrentAllocation;
}

static VOID CheckLease(PDXGKRNL_DEVICE Device, ULONG Source, NTSTATUS Expected)
{
    BOOLEAN Program;
    NTSTATUS Status = DxgkVidPnAcquireScanoutLease(&Adapter, Device, Source, 0, 0, &Program);

    HOST_CHECK_MSG(Status == Expected, "%s: a flip on source %u returned 0x%08X, expected 0x%08X", Case, Source, Status, Expected);
    HOST_CHECK_MSG(Program == NT_SUCCESS(Expected), "%s: the flip on source %u is programmed", Case, Source);
    if (Program)
        DxgkVidPnReleaseScanoutLease();
}

/* A frame of the desktop's own device, copied for the compositor of Generation or, with 0, for GDI */
static VOID CheckCopyLease(ULONG64 Generation, BOOLEAN Expected)
{
    BOOLEAN Program;
    NTSTATUS Status = DxgkVidPnAcquireScanoutLease(&Adapter, NULL, 0, 0, Generation, &Program);

    HOST_CHECK_MSG(Status == STATUS_SUCCESS, "%s: a copied frame returned 0x%08X", Case, Status);
    HOST_CHECK_MSG(Program == Expected, "%s: generation %llu programs %d", Case, (unsigned long long)Generation, Program);
    if (Program)
        DxgkVidPnReleaseScanoutLease();
}

static VOID Finish(VOID)
{
    HOST_CHECK_MSG(AdapterReferences == 0, "%s: %d adapter references left", Case, AdapterReferences);
    HOST_CHECK_MSG(DeviceReferences == 0, "%s: %d device references left", Case, DeviceReferences);
    HOST_CHECK_MSG(Shown == 0, "%s: %u sources shown", Case, Shown);
    HOST_CHECK_MSG(IsListEmpty(&g_SourceOwnerAdapterList), "%s: owners are left", Case);
    HOST_CHECK_MSG(FrameReferences == (Scanned(0) != NULL) + (Scanned(1) != NULL), "%s: %d frames held", Case, FrameReferences);
    ExFreePoolWithTag(Adapter.PresentQueues, TAG_DXGK_PRESENT);
    HOST_CHECK_MSG(HostPoolAllocations == HostPoolFrees, "%s: %u allocations, %u frees", Case, HostPoolAllocations, HostPoolFrees);
}

int main(void)
{
    static DXGKP_COMPOSITOR_SOURCE_OWNER Compositor;

    Start("one device");
    Own(&First, 0, D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVE);
    CheckLease(&First, 0, STATUS_SUCCESS);
    HOST_CHECK(DxgkVidPnReleaseProcessOwners((PEPROCESS)&Mine, TRUE) == STATUS_SUCCESS);
    HOST_CHECK_MSG(Hidden[0] == 1, "%s: source 0 was hidden %u times", Case, Hidden[0]);
    HOST_CHECK_MSG(Scanned(0) == NULL, "%s: the released frame still counts as scanned out", Case);
    CheckLease(&First, 0, STATUS_GRAPHICS_NOT_EXCLUSIVE_MODE_OWNER);
    HOST_CHECK(DxgkVidPnReleaseProcessOwners((PEPROCESS)&Mine, TRUE) == STATUS_SUCCESS);
    HOST_CHECK_MSG(Hidden[0] == 1, "%s: a second release hid source 0 again", Case);
    Finish();

    Start("two devices of the process");
    Own(&First, 0, D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVE);
    Own(&Second, 1, D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVE);
    HOST_CHECK(DxgkVidPnReleaseProcessOwners((PEPROCESS)&Mine, TRUE) == STATUS_SUCCESS);
    HOST_CHECK_MSG(Hidden[0] == 1 && Hidden[1] == 1, "%s: hidden %u and %u times", Case, Hidden[0], Hidden[1]);
    HOST_CHECK_MSG(Scanned(0) == NULL && Scanned(1) == NULL, "%s: a released frame still counts as scanned out", Case);
    Finish();

    Start("a source of another process");
    Own(&First, 0, D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVE);
    Own(&Stranger, 1, D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVE);
    HOST_CHECK(DxgkVidPnReleaseProcessOwners((PEPROCESS)&Mine, TRUE) == STATUS_SUCCESS);
    HOST_CHECK_MSG(Hidden[0] == 1 && Hidden[1] == 0, "%s: hidden %u and %u times", Case, Hidden[0], Hidden[1]);
    HOST_CHECK_MSG(Scanned(1) == &Frame[1], "%s: the other process lost its frame", Case);
    CheckLease(&Stranger, 1, STATUS_SUCCESS);
    CheckLease(&First, 1, STATUS_GRAPHICS_NOT_EXCLUSIVE_MODE_OWNER);
    HOST_CHECK(DxgkVidPnReleaseProcessOwners((PEPROCESS)&Theirs, TRUE) == STATUS_SUCCESS);
    HOST_CHECK_MSG(Hidden[1] == 1, "%s: source 1 was hidden %u times", Case, Hidden[1]);
    Finish();

    Start("the desktop beside the source");
    Own(&First, 0, D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVE);
    Adapter.CommittedSourceMode[0] = Adapter.CommittedSourceMode[1] = 1;
    HOST_CHECK(DxgkVidPnReleaseProcessOwners((PEPROCESS)&Mine, TRUE) == STATUS_SUCCESS);
    HOST_CHECK_MSG(Hidden[0] == 1 && Hidden[1] == 1, "%s: hidden %u and %u times", Case, Hidden[0], Hidden[1]);
    HOST_CHECK_MSG(Adapter.DeferredVisibleSourceMask == 3, "%s: sources 0x%X wait for a frame", Case, Adapter.DeferredVisibleSourceMask);
    HOST_CHECK(DxgkVidPnReleaseProcessOwners((PEPROCESS)&Mine, TRUE) == STATUS_SUCCESS);
    HOST_CHECK_MSG(Hidden[0] == 1 && Hidden[1] == 1, "%s: a second release hid a source again", Case);
    HOST_CHECK_MSG(Repaints == 1, "%s: %u repaints", Case, Repaints);
    Finish();

    Start("a process that exits beside the desktop");
    Own(&First, 0, D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVE);
    Adapter.CommittedSourceMode[0] = Adapter.CommittedSourceMode[1] = 1;
    HOST_CHECK(DxgkVidPnReleaseProcessOwners((PEPROCESS)&Mine, FALSE) == STATUS_SUCCESS);
    HOST_CHECK_MSG(Hidden[0] == 1 && Hidden[1] == 0, "%s: hidden %u and %u times", Case, Hidden[0], Hidden[1]);
    HOST_CHECK_MSG(Repaints == 1, "%s: %u repaints", Case, Repaints);
    Finish();

    Start("a dark source beside the source");
    Own(&First, 0, D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVE);
    Adapter.CommittedSourceMode[0] = 1;
    HOST_CHECK(DxgkVidPnReleaseProcessOwners((PEPROCESS)&Mine, TRUE) == STATUS_SUCCESS);
    HOST_CHECK_MSG(Hidden[0] == 1 && Hidden[1] == 0, "%s: hidden %u and %u times", Case, Hidden[0], Hidden[1]);
    Finish();

    Start("an emulated owner");
    Own(&First, 0, D3DKMT_VIDPNSOURCEOWNER_EMULATED);
    HOST_CHECK(DxgkVidPnReleaseProcessOwners((PEPROCESS)&Mine, TRUE) == STATUS_SUCCESS);
    HOST_CHECK_MSG(Hidden[0] == 0, "%s: source 0 was hidden", Case);
    HOST_CHECK_MSG(Repaints == 0, "%s: %u repaints", Case, Repaints);
    Finish();

    Start("the desktop's source");
    CheckCopyLease(0, TRUE);
    CheckCopyLease(1, FALSE);
    Compositor.Generation = 1;
    InsertTailList(&g_CompositorSourceOwnerList, &Compositor.Entry);
    HOST_CHECK(DxgkVidPnGetCompositorGeneration(&Adapter, 0) == 1);
    CheckCopyLease(0, FALSE);
    CheckCopyLease(1, TRUE);
    CheckCopyLease(2, FALSE);
    CheckLease(&First, 0, STATUS_GRAPHICS_NOT_EXCLUSIVE_MODE_OWNER);
    Own(&First, 0, D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVE);
    CheckLease(&First, 0, STATUS_SUCCESS);
    CheckCopyLease(1, FALSE);
    CheckLease(&Stranger, 0, STATUS_GRAPHICS_NOT_EXCLUSIVE_MODE_OWNER);
    HOST_CHECK(DxgkVidPnReleaseProcessOwners((PEPROCESS)&Mine, TRUE) == STATUS_SUCCESS);
    RemoveEntryList(&Compositor.Entry);
    Finish();
    return HOST_CHECK_DONE();
}
