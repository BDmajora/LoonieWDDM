/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     An owner sets a mode before it flips and after it lost a primary, a mode set refuses a primary of another size and a mode change shows its source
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
#define DESKTOP_WIDTH 16
#define DESKTOP_HEIGHT 8
#define PRIMARY 0x1000
#define WIDTH 12
#define HEIGHT 6

static DXGKRNL_ADAPTER Adapter;
static DXGKRNL_MINIPORT_CONTEXT Miniport;
static DXGKRNL_DEVICE Device, Stranger;
static ULONG Hidden, Shown;
static NTSTATUS AddressStatus;
static DXGKVMM_ALLOCATION Primary;
static PDXGKP_VIDPN Before, After;
static VOID (*AtTransaction)(VOID);
static BOOLEAN TransactionHeld;
static ULONG Describes, Presents, Scanouts, FrameWidth, FrameHeight;
static NTSTATUS DescribeStatus;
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

BOOLEAN DxgkBeginKmdTransaction(PDXGKRNL_ADAPTER a)
{
    VOID (*Hook)(VOID) = AtTransaction;

    AtTransaction = NULL;
    if (Hook != NULL)
        Hook();
    HOST_CHECK_MSG(!TransactionHeld, "%s: the transaction is taken twice", Case);
    TransactionHeld = TRUE;
    return TRUE;
}

VOID DxgkEndKmdTransaction(PDXGKRNL_ADAPTER a)
{
    HOST_CHECK(TransactionHeld);
    TransactionHeld = FALSE;
}

BOOLEAN DxgkCapsCoreInterfaceVersionAtLeast(ULONG Version, ULONG Level) { return TRUE; }
NTSTATUS DxgkVidMmEnsureAllocationApertureMapped(PDXGKVMM_ALLOCATION Allocation) { return STATUS_SUCCESS; }
VOID DxgkVidMmDereferenceAllocation(PDXGKVMM_ALLOCATION Allocation) { }
VOID DxgkDereferenceDevice(PDXGKRNL_DEVICE d) { }
VOID DxgkDereferenceContext(PDXGKRNL_CONTEXT Context) { }
VOID DxgkVidMmDereferenceLogicalAllocation(PDXGKVMM_ALLOCATION Allocation) { }
NTSTATUS DxgkVidMmDestroyPresentBinding(PDXGKRNL_DEVICE d, PDXGKVMM_ALLOCATION Allocation) { return STATUS_SUCCESS; }
VOID DxgkDeviceWorkDestroy(PDXGKRNL_DEVICE_WORK Work) { }

LARGE_INTEGER DxgkVidMmGetAllocationPrimaryAddress(PDXGKVMM_ALLOCATION Allocation)
{
    LARGE_INTEGER Address;

    Address.QuadPart = PRIMARY;
    return Address;
}

NTSTATUS DxgkVidMmReferenceAllocation(HANDLE Handle, PDXGKRNL_ADAPTER a, PDXGKRNL_DEVICE d, PDXGKVMM_ALLOCATION *Allocation)
{
    if (Handle != (HANDLE)(ULONG_PTR)PRIMARY)
        return STATUS_INVALID_HANDLE;
    *Allocation = &Primary;
    return STATUS_SUCCESS;
}

NTSTATUS DxgkVidMmAcquireSubmissionResidencyPinEx(PDXGKVMM_ALLOCATION Allocation, PDXGKRNL_ADAPTER a, DXGK_ALLOCATIONLIST *List, BOOLEAN Write)
{
    return STATUS_SUCCESS;
}

VOID DxgkVidMmReleaseSubmissionResidencyPin(PDXGKVMM_ALLOCATION Allocation) { }
BOOLEAN DxgkVidMmDuplicateAllocationReference(PDXGKVMM_ALLOCATION Allocation) { return TRUE; }

NTSTATUS DxgkReferenceContextByHandle(D3DKMT_HANDLE Handle, PEPROCESS Process, PDXGKRNL_ADAPTER *a, PDXGKRNL_DEVICE *d,
                                      PDXGKRNL_CONTEXT *c)
{
    *c = NULL;
    return STATUS_INVALID_PARAMETER;
}

NTSTATUS DxgkReferenceOwnedDeviceByHandle(D3DKMT_HANDLE Handle, PEPROCESS Process, PDXGKRNL_ADAPTER *a, PDXGKRNL_DEVICE *d)
{
    *a = &Adapter;
    *d = &Device;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY DriverDescribe(IN_CONST_HANDLE Context, INOUT_PDXGKARG_DESCRIBEALLOCATION Args)
{
    HOST_CHECK(Args->hAllocation == Primary.MiniportHandle);
    HOST_CHECK_MSG(Presents == 0 && Scanouts == 0, "%s: the size is checked too late", Case);
    Describes++;
    Args->Width = FrameWidth;
    Args->Height = FrameHeight;
    Args->Format = D3DDDIFMT_A8R8G8B8;
    return DescribeStatus;
}

static NTSTATUS APIENTRY DriverPresent(IN_CONST_HANDLE Context, INOUT_PDXGKARG_PRESENT Args)
{
    Presents++;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY DriverSetAddress(IN_CONST_HANDLE Context, IN_CONST_PDXGKARG_SETVIDPNSOURCEADDRESS Args)
{
    HOST_CHECK(Args->VidPnSourceId == 1);
    HOST_CHECK_MSG(Shown == 0, "%s: the source is visible before its picture", Case);
    Scanouts++;
    return AddressStatus;
}

static NTSTATUS APIENTRY DriverVisibility(IN_CONST_HANDLE Context, IN_CONST_PDXGKARG_SETVIDPNSOURCEVISIBILITY Args)
{
    HOST_CHECK(Args->VidPnSourceId == 1);
    if (Args->Visible)
        Shown++;
    else
        Hidden++;
    return STATUS_SUCCESS;
}

/* Source 0 shows the desktop; source 1 has its own mode, or no path when Width is 0 */
static PDXGKP_VIDPN NewVidPn(ULONG Width, ULONG Height)
{
    PDXGKP_VIDPN v = DxgkpAllocateVidPn(&Adapter, SOURCES);
    ULONG Paths = Width != 0 ? 2 : 1;
    ULONG i;

    v->NumSources = SOURCES;
    v->NumTargets = Paths;
    v->NumPaths = Paths;
    for (i = 0; i < SOURCES; i++)
        v->SourceModeSets[i] = DxgkpAllocateSourceModeSet(v, i);
    for (i = 0; i < Paths; i++)
    {
        D3DKMDT_VIDPN_SOURCE_MODE *Source = &v->SourceModeSets[i]->Modes[0];

        RtlZeroMemory(Source, sizeof(*Source));
        Source->Type = D3DKMDT_RMT_GRAPHICS;
        Source->Format.Graphics.PrimSurfSize.cx = Source->Format.Graphics.VisibleRegionSize.cx = i ? Width : DESKTOP_WIDTH;
        Source->Format.Graphics.PrimSurfSize.cy = Source->Format.Graphics.VisibleRegionSize.cy = i ? Height : DESKTOP_HEIGHT;
        Source->Format.Graphics.PixelFormat = D3DDDIFMT_A8R8G8B8;
        v->SourceModeSets[i]->NumModes = v->SourceModeSets[i]->NextModeId = 1;
        v->SourceModeSets[i]->PinnedModeId = Source->Id;
        v->TargetModeSets[i] = DxgkpAllocateTargetModeSet(v, i);
        v->MonitorModeSets[i] = DxgkpAllocateMonitorModeSet(v, i);
        v->Paths[i].VidPnSourceId = i;
        v->Paths[i].VidPnTargetId = i;
        v->Paths[i].ContentTransformation.Scaling = D3DKMDT_VPPS_IDENTITY;
        v->Paths[i].ContentTransformation.Rotation = D3DKMDT_VPPR_IDENTITY;
    }
    return v;
}

static VOID ChangeMode(VOID)
{
    Adapter.VidPn = After;
}

static VOID Start(PCSTR Name, ULONG Width, ULONG Height, ULONG NewWidth, ULONG NewHeight)
{
    Case = Name;
    RtlZeroMemory(&Adapter, sizeof(Adapter));
    RtlZeroMemory(&Miniport, sizeof(Miniport));
    RtlZeroMemory(&Device, sizeof(Device));
    RtlZeroMemory(&Primary, sizeof(Primary));
    InitializeListHead(&Adapter.ChildListHead);
    Adapter.MiniportContext = &Miniport;
    Adapter.NumberOfVideoPresentSources = SOURCES;
    Adapter.NodeCount = 1;
    Adapter.State = DxgkAdapterStateStarted;
    Adapter.CommittedWidth = DESKTOP_WIDTH;
    Adapter.CommittedHeight = DESKTOP_HEIGHT;
    Adapter.VidPnCommitted = TRUE;
    Adapter.SharedPrimaryVidPnSourceId = 0;
    KeInitializeMutex(&Adapter.VidPnMutex, 0);
    KeInitializeMutex(&Adapter.VsyncControlMutex, 0);
    KeInitializeMutex(&Adapter.PresentLifecycleMutex, 0);
    KeInitializeMutex(&Adapter.SharedPrimaryMutex, 0);
    KeInitializeEvent(&Adapter.PresentQueueCallsDrainedEvent, NotificationEvent, TRUE);
    Miniport.InitData.s.DxgkDdiDescribeAllocation = DriverDescribe;
    Miniport.InitData.s.DxgkDdiPresent = DriverPresent;
    Miniport.InitData.s.DxgkDdiSetVidPnSourceAddress = DriverSetAddress;
    Miniport.InitData.s.DxgkDdiSetVidPnSourceVisibility = DriverVisibility;
    Device.Adapter = &Adapter;
    Device.ExecutionState = D3DKMT_DEVICEEXECUTION_ACTIVE;
    Device.hMiniportDevice = &Device;
    Primary.Adapter = &Adapter;
    Primary.MiniportHandle = (HANDLE)(ULONG_PTR)PRIMARY;
    Primary.SegmentId = 1;
    Primary.PrimaryVidPnSourceId = 1;
    DxgkpEnsureSourceOwnerMutex();
    InitializeListHead(&g_CompositorSourceOwnerList);
    HOST_CHECK(DxgkPresentInit(&Adapter) == STATUS_SUCCESS);
    Before = NewVidPn(Width, Height);
    After = NewVidPn(NewWidth, NewHeight);
    Adapter.VidPn = Before;
    Describes = Presents = Scanouts = Hidden = Shown = 0;
    AddressStatus = STATUS_SUCCESS;
    RtlZeroMemory(&Stranger, sizeof(Stranger));
    Stranger.Adapter = &Adapter;
    Stranger.Handle = 2;
    Stranger.ExecutionState = D3DKMT_DEVICEEXECUTION_ACTIVE;
    Device.Handle = 1;
    Primary.Device = &Device;
    DescribeStatus = STATUS_SUCCESS;
    FrameWidth = WIDTH;
    FrameHeight = HEIGHT;
    AtTransaction = NULL;
}

static VOID Finish(VOID)
{
    HOST_CHECK_MSG(!TransactionHeld, "%s: the transaction is still held", Case);
    HOST_CHECK_MSG(Adapter.KmdActiveCalls == 0, "%s: %d driver calls", Case, Adapter.KmdActiveCalls);
    Adapter.VidPn = NULL;
    DxgkVidPnDestroy((D3DKMDT_HVIDPN)Before);
    DxgkVidPnDestroy((D3DKMDT_HVIDPN)After);
    if (((PDXGKRNL_PRESENT_QUEUE)Adapter.PresentQueues)[1].MmioSpareFlip != NULL)
        ExFreePoolWithTag(((PDXGKRNL_PRESENT_QUEUE)Adapter.PresentQueues)[1].MmioSpareFlip, TAG_DXGK_PRESENT);
    ExFreePoolWithTag(Adapter.PresentQueues, TAG_DXGK_PRESENT);
    HOST_CHECK_MSG(HostPoolAllocations == HostPoolFrees, "%s: %u allocations, %u frees", Case, HostPoolAllocations, HostPoolFrees);
}

static VOID Own(VOID)
{
    PDXGKP_SOURCE_OWNER_ADAPTER_STATE State = ExAllocatePoolZero(NonPagedPool, sizeof(*State), TAG_DXGK_SOURCE_OWNER);

    State->Adapter = &Adapter;
    HOST_CHECK(DxgkpApplySourceOwnerOperation(State->Owners, &Device, 1, D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVE, 0) == STATUS_SUCCESS);
    ExAcquireFastMutex(&g_SourceOwnerMutex);
    InsertTailList(&g_SourceOwnerAdapterList, &State->Entry);
    ExReleaseFastMutex(&g_SourceOwnerMutex);
}

static VOID Disown(VOID)
{
    PDXGKP_SOURCE_OWNER_ADAPTER_STATE State;

    ExAcquireFastMutex(&g_SourceOwnerMutex);
    State = DxgkpFindSourceOwnerAdapterLocked(&Adapter);
    RemoveEntryList(&State->Entry);
    ExReleaseFastMutex(&g_SourceOwnerMutex);
    ExFreePoolWithTag(State, TAG_DXGK_SOURCE_OWNER);
}

static NTSTATUS SetMode(VOID)
{
    D3DKMT_SETDISPLAYMODE Set = {0};

    Set.hDevice = 1;
    Set.hPrimaryAllocation = PRIMARY;
    Set.ScanLineOrdering = D3DDDI_VSSLO_PROGRESSIVE;
    Set.DisplayOrientation = D3DDDI_ROTATION_IDENTITY;
    Presents = Scanouts = 0;
    return DxgkSetDisplayMode(&Set);
}

static NTSTATUS Flip(VOID)
{
    DXGKRNL_PRESENT_ENTRY Entry;
    BOOLEAN RefusedByReset;
    NTSTATUS Status;

    RtlZeroMemory(&Entry, sizeof(Entry));
    Entry.Device = &Device;
    Entry.SourceAllocation = &Primary;
    Entry.VidPnSourceId = 1;
    Entry.FlipInterval = D3DDDI_FLIPINTERVAL_ONE;
    Entry.SourceOpenBindingReference = &Primary;
    Entry.SourceOpenBindingHandle = &Primary;
    Presents = 0;
    Status = DxgkpBuildMmioFlipOnce(&Adapter, &Entry, &RefusedByReset);
    HOST_CHECK_MSG(!RefusedByReset, "%s: the flip waits for a reset", Case);
    HOST_CHECK_MSG(Presents == NT_SUCCESS(Status), "%s: the driver presents %u times", Case, Presents);
    return Status;
}

static VOID Expect(PCSTR What, NTSTATUS Status, NTSTATUS Expected)
{
    HOST_CHECK_MSG(Status == Expected, "%s: %s returned 0x%08X, expected 0x%08X", Case, What, Status, Expected);
}

/* What Windows 11 answers in the same order of calls, see the test "sizes" of wddmgpu_test */
static VOID Lifetime(VOID)
{
    Start("a source over its lifetime", WIDTH, HEIGHT, WIDTH, HEIGHT);
    Expect("a mode set without the source", SetMode(), STATUS_GRAPHICS_NOT_EXCLUSIVE_MODE_OWNER);
    HOST_CHECK(Scanouts == 0);
    Own();
    Expect("the first flip", Flip(), STATUS_GRAPHICS_PRESENT_MODE_CHANGED);
    Expect("the mode set", SetMode(), STATUS_SUCCESS);
    Expect("a flip after the mode set", Flip(), STATUS_SUCCESS);
    HOST_CHECK(Hidden == 0);
    DxgkVidPnLosePrimaries(&Stranger, 1 << 1);
    HOST_CHECK_MSG(Hidden == 0, "%s: a primary of another device hides the source", Case);
    DxgkVidPnLosePrimaries(&Device, 1 << 0);
    HOST_CHECK_MSG(Hidden == 0, "%s: a primary of another source hides the source", Case);
    Expect("a flip after others lost a primary", Flip(), STATUS_SUCCESS);
    DxgkVidPnLosePrimaries(&Device, 1 << 1);
    HOST_CHECK_MSG(Hidden == 1, "%s: a lost primary hides the source %u times", Case, Hidden);
    Expect("a flip after a lost primary", Flip(), STATUS_GRAPHICS_PRESENT_MODE_CHANGED);
    FrameWidth = WIDTH + 4;
    Expect("a mode set of another size", SetMode(), STATUS_GRAPHICS_PRESENT_MODE_CHANGED);
    Expect("a flip after a refused mode set", Flip(), STATUS_GRAPHICS_PRESENT_MODE_CHANGED);
    FrameWidth = WIDTH;
    Expect("the next mode set", SetMode(), STATUS_SUCCESS);
    FrameWidth = WIDTH + 4;
    Expect("a flip of another size", Flip(), STATUS_SUCCESS);
    Expect("a refused mode set", SetMode(), STATUS_GRAPHICS_PRESENT_MODE_CHANGED);
    Expect("a flip after it", Flip(), STATUS_SUCCESS);
    Disown();
    Finish();
}

static VOID SetTo(PCSTR Name, ULONG Width, ULONG Height, NTSTATUS Describe, BOOLEAN Known, NTSTATUS Expected)
{
    Start(Name, WIDTH, HEIGHT, WIDTH, HEIGHT);
    Own();
    FrameWidth = Width;
    FrameHeight = Height;
    DescribeStatus = Describe;
    if (!Known)
        Miniport.InitData.s.DxgkDdiDescribeAllocation = NULL;
    Expect("the mode set", SetMode(), Expected);
    HOST_CHECK_MSG(Scanouts == NT_SUCCESS(Expected), "%s: %u scanouts", Case, Scanouts);
    HOST_CHECK_MSG(Describes == Known, "%s: the driver describes the primary %u times", Case, Describes);
    Disown();
    Finish();
}

/* The desktop's primary of a new mode reaches the scanout without a flip */
static VOID SwitchDesktop(PCSTR Name, NTSTATUS Address)
{
    Start(Name, WIDTH, HEIGHT, WIDTH, HEIGHT);
    Adapter.SharedPrimaryVidPnSourceId = 1;
    Adapter.SharedPrimaryAllocationHandle = (HANDLE)(ULONG_PTR)PRIMARY;
    Adapter.SharedPrimaryWidth = Adapter.ScanoutModeChangeWidth[1] = WIDTH;
    Adapter.SharedPrimaryHeight = Adapter.ScanoutModeChangeHeight[1] = HEIGHT;
    Adapter.ScanoutModeChangePending = 1 << 1;
    AddressStatus = Address;
    HOST_CHECK(DxgkPresentDeferVisibility(&Adapter, 1));
    Expect("the switch", DxgkPresentApplyPendingModeChange(&Adapter, 1), Address);
    HOST_CHECK_MSG(Scanouts == 1, "%s: %u scanouts", Case, Scanouts);
    HOST_CHECK_MSG(Shown == NT_SUCCESS(Address), "%s: the source is shown %u times", Case, Shown);
    HOST_CHECK_MSG(!(Adapter.DeferredVisibleSourceMask & 1 << 1) == NT_SUCCESS(Address), "%s: the source waits: 0x%X", Case, Adapter.DeferredVisibleSourceMask);
    Finish();
}

int main(void)
{
    SwitchDesktop("a new primary of the desktop", STATUS_SUCCESS);
    SwitchDesktop("a refused primary of the desktop", STATUS_UNSUCCESSFUL);
    SetTo("a mode set of the right size", WIDTH, HEIGHT, STATUS_SUCCESS, TRUE, STATUS_SUCCESS);
    SetTo("a mode set to a narrower primary", WIDTH - 4, HEIGHT, STATUS_SUCCESS, TRUE, STATUS_GRAPHICS_PRESENT_MODE_CHANGED);
    SetTo("a mode set to a higher primary", WIDTH, HEIGHT + 2, STATUS_SUCCESS, TRUE, STATUS_GRAPHICS_PRESENT_MODE_CHANGED);
    SetTo("a mode set the driver cannot describe", WIDTH, HEIGHT, STATUS_NO_MEMORY, TRUE, STATUS_NO_MEMORY);
    SetTo("a driver that does not describe", WIDTH - 4, HEIGHT, STATUS_SUCCESS, FALSE, STATUS_SUCCESS);
    Lifetime();
    return HOST_CHECK_DONE();
}
