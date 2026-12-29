/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     A frame queued on a source that leaves the layout, or whose monitor loses its power, gives its allocation back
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
#define BOTH 3

static DXGKRNL_ADAPTER Render, Display;
static DXGKRNL_MINIPORT_CONTEXT Miniport;
static DXGKRNL_DEVICE Compositor;
static DXGKVMM_ALLOCATION Frame;
static ULONG Pixels[4];
static LONG DeviceReferences, FrameReferences, BindingReferences;
static BOOLEAN DarkWhileQueueing, PowerFails;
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

BOOLEAN NTAPI PsIsThreadTerminating(PETHREAD Thread) { return FALSE; }
BOOLEAN DxgkBeginKmdTransaction(PDXGKRNL_ADAPTER a) { return TRUE; }
VOID DxgkEndKmdTransaction(PDXGKRNL_ADAPTER a) { }
VOID DxgkVidMmDereferenceAllocation(PDXGKVMM_ALLOCATION Allocation) { FrameReferences--; }
VOID DxgkVidMmDereferenceLogicalAllocation(PDXGKVMM_ALLOCATION Allocation) { BindingReferences--; }
VOID DxgkDeviceWorkDestroy(PDXGKRNL_DEVICE_WORK Work) { HOST_CHECK(Work == NULL); }
VOID DxgkDereferenceDevice(PDXGKRNL_DEVICE d) { DeviceReferences--; }

static VOID Light(ULONG Sources)
{
    PDXGKP_VIDPN VidPn = (PDXGKP_VIDPN)Display.VidPn;
    ULONG i;

    VidPn->NumPaths = 0;
    for (i = 0; i < SOURCES; i++)
    {
        if ((Sources & (1u << i)) == 0)
            continue;
        VidPn->Paths[VidPn->NumPaths].VidPnSourceId = i;
        VidPn->Paths[VidPn->NumPaths++].VidPnTargetId = i;
    }
}

/* The frame's pixels are looked up after the source was found lit and before the frame is queued */
NTSTATUS DxgkVidMmMapAllocationCpu(PDXGKVMM_ALLOCATION Allocation, PVOID *Address)
{
    if (DarkWhileQueueing)
    {
        if (PowerFails)
            Display.MonitorsOff = 1;
        else
            Light(1);
        DxgkPresentDropUnlitFrames(&Display);
    }
    *Address = Pixels;
    return STATUS_SUCCESS;
}

static ULONG Queued(ULONG Source)
{
    return ((PDXGKRNL_PRESENT_QUEUE)Display.PresentQueues)[Source].Count;
}

static NTSTATUS Queue(ULONG Source)
{
    DXGKRNL_PRESENT_ENTRY Entry;

    RtlZeroMemory(&Entry, sizeof(Entry));
    Entry.Type = DxgkPresentTypeFlip;
    Entry.VidPnSourceId = Source;
    Entry.FlipInterval = D3DDDI_FLIPINTERVAL_ONE;
    Entry.CompositorGeneration = 1;
    Entry.CrossAdapterWidth = Entry.CrossAdapterHeight = 1;
    Entry.Device = &Compositor;
    Entry.SourceAllocation = &Frame;
    Entry.SourceOpenBindingReference = &Frame;
    DeviceReferences++;
    FrameReferences++;
    BindingReferences++;
    return DxgkPresentCrossAdapter(&Display, &Entry);
}

static PDXGKP_VIDPN NewVidPn(VOID)
{
    PDXGKP_VIDPN v = DxgkpAllocateVidPn(&Display, SOURCES);
    ULONG i;

    v->NumSources = v->NumTargets = SOURCES;
    for (i = 0; i < SOURCES; i++)
    {
        D3DKMDT_VIDPN_SOURCE_MODE *Source;
        D3DKMDT_VIDPN_TARGET_MODE *Target;

        v->SourceModeSets[i] = DxgkpAllocateSourceModeSet(v, i);
        v->TargetModeSets[i] = DxgkpAllocateTargetModeSet(v, i);
        Source = &v->SourceModeSets[i]->Modes[0];
        Source->Id = 0;
        Source->Type = D3DKMDT_RMT_GRAPHICS;
        Source->Format.Graphics.PrimSurfSize.cx = Source->Format.Graphics.VisibleRegionSize.cx = 800;
        Source->Format.Graphics.PrimSurfSize.cy = Source->Format.Graphics.VisibleRegionSize.cy = 600;
        Source->Format.Graphics.PixelFormat = D3DDDIFMT_A8R8G8B8;
        v->SourceModeSets[i]->NumModes = v->SourceModeSets[i]->NextModeId = 1;
        v->SourceModeSets[i]->PinnedModeId = 0;
        Target = &v->TargetModeSets[i]->Modes[0];
        Target->Id = 0;
        Target->VideoSignalInfo.ActiveSize = Target->VideoSignalInfo.TotalSize = Source->Format.Graphics.PrimSurfSize;
        Target->VideoSignalInfo.VSyncFreq.Numerator = 60;
        Target->VideoSignalInfo.VSyncFreq.Denominator = 1;
        Target->VideoSignalInfo.ScanLineOrdering = D3DDDI_VSSLO_PROGRESSIVE;
        v->TargetModeSets[i]->NumModes = v->TargetModeSets[i]->NextModeId = 1;
        v->TargetModeSets[i]->PinnedModeId = 0;
    }
    return v;
}

static VOID Start(PCSTR Name)
{
    Case = Name;
    DarkWhileQueueing = PowerFails = FALSE;
    RtlZeroMemory(&Display, sizeof(Display));
    Display.MiniportContext = &Miniport;
    Display.NumberOfVideoPresentSources = SOURCES;
    Display.NodeCount = 1;
    Display.State = DxgkAdapterStateStarted;
    Display.VsyncInterruptEnabled = 1;
    KeInitializeMutex(&Display.VidPnMutex, 0);
    KeInitializeMutex(&Display.PresentLifecycleMutex, 0);
    KeInitializeEvent(&Display.PresentQueueCallsDrainedEvent, NotificationEvent, TRUE);
    KeInitializeEvent(&Display.PresentStopEvent, NotificationEvent, FALSE);
    RtlZeroMemory(&Compositor, sizeof(Compositor));
    Compositor.Adapter = &Render;
    Compositor.ExecutionState = D3DKMT_DEVICEEXECUTION_ACTIVE;
    Frame.Size = PAGE_SIZE;
    HOST_CHECK(DxgkPresentInit(&Display) == STATUS_SUCCESS);
    Display.VidPn = NewVidPn();
    Display.VidPnCommitted = TRUE;
    Display.CommittedWidth = 800;
    Display.CommittedHeight = 600;
    Light(BOTH);
}

static VOID CheckHeld(LONG Frames)
{
    HOST_CHECK_MSG(FrameReferences == Frames, "%s: %d frames held, expected %d", Case, FrameReferences, Frames);
    HOST_CHECK_MSG(BindingReferences == Frames, "%s: %d bindings held, expected %d", Case, BindingReferences, Frames);
    HOST_CHECK_MSG(DeviceReferences == Frames, "%s: %d device references, expected %d", Case, DeviceReferences, Frames);
}

static VOID Finish(VOID)
{
    Light(0);
    DxgkPresentDropUnlitFrames(&Display);
    CheckHeld(0);
    ExFreePoolWithTag(Display.PresentQueues, TAG_DXGK_PRESENT);
    HOST_CHECK_MSG(Display.PresentQueueActiveCalls == 0, "%s: %d queue calls left", Case, Display.PresentQueueActiveCalls);
}

int main(void)
{
    Start("a source goes dark");
    HOST_CHECK(Queue(0) == STATUS_SUCCESS);
    HOST_CHECK(Queue(1) == STATUS_SUCCESS);
    HOST_CHECK(Queued(0) == 1 && Queued(1) == 1);
    CheckHeld(2);
    DxgkPresentDropUnlitFrames(&Display);
    HOST_CHECK_MSG(Queued(0) == 1 && Queued(1) == 1, "%s: a lit source lost its frame", Case);
    Light(1);
    DxgkPresentDropUnlitFrames(&Display);
    HOST_CHECK_MSG(Queued(0) == 1, "%s: the lit source lost its frame", Case);
    HOST_CHECK_MSG(Queued(1) == 0, "%s: the dark source keeps a frame", Case);
    CheckHeld(1);
    Light(BOTH);
    HOST_CHECK_MSG(Queue(1) == STATUS_SUCCESS && Queued(1) == 1, "%s: the source takes no frame after it came back", Case);
    CheckHeld(2);
    Finish();

    Start("a source goes dark while a frame is queued");
    DarkWhileQueueing = TRUE;
    HOST_CHECK(Queue(1) == STATUS_GRAPHICS_PRESENT_OCCLUDED);
    HOST_CHECK_MSG(Queued(1) == 0, "%s: the frame stays queued", Case);
    CheckHeld(0);
    Finish();

    Start("the monitors lose their power");
    HOST_CHECK(Queue(0) == STATUS_SUCCESS);
    HOST_CHECK(Queue(1) == STATUS_SUCCESS);
    Display.MonitorsOff = 1;
    DxgkPresentDropUnlitFrames(&Display);
    HOST_CHECK_MSG(Queued(0) == 0 && Queued(1) == 0, "%s: a dark source keeps a frame", Case);
    CheckHeld(0);
    HOST_CHECK_MSG(Queue(0) == STATUS_GRAPHICS_PRESENT_OCCLUDED, "%s: a dark source takes a frame", Case);
    HOST_CHECK_MSG(Queued(0) == 0, "%s: a dark source queues a frame", Case);
    CheckHeld(0);
    Display.MonitorsOff = 0;
    HOST_CHECK_MSG(Queue(0) == STATUS_SUCCESS && Queued(0) == 1, "%s: the source takes no frame after it came back", Case);
    Finish();

    Start("the monitors lose their power while a frame is queued");
    DarkWhileQueueing = PowerFails = TRUE;
    HOST_CHECK(Queue(1) == STATUS_GRAPHICS_PRESENT_OCCLUDED);
    HOST_CHECK_MSG(Queued(1) == 0, "%s: the frame stays queued", Case);
    CheckHeld(0);
    Display.MonitorsOff = 0;
    Finish();
    return HOST_CHECK_DONE();
}
