/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     A flip that is shown at once takes no room among the flips that wait for a vertical blank
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "drivers/directx/dxgkrnl/dxgkrnl_private.h"
#include <hostrt.h>

#include "drivers/directx/dxgkrnl/present.c"

#define SOURCE 1
#define FRAMES 4

static DXGKRNL_ADAPTER Adapter;
static DXGKRNL_MINIPORT_CONTEXT Miniport;
static DXGKRNL_PRESENT_QUEUE Queues[2];
static ULONG Blanks, DriverCalls;
static BOOLEAN Converts;
static NTSTATUS DriverStatus;

DPT_BANK g_DxgPresentTrace;

VOID DxgkVsyncPowerDemand(PDXGKRNL_ADAPTER a) { }

/* Whoever waits for the vertical blank gets the next one */
NTSTATUS NTAPI
KeWaitForSingleObject(PVOID Object, KWAIT_REASON WaitReason, KPROCESSOR_MODE WaitMode, BOOLEAN Alertable, PLARGE_INTEGER Timeout)
{
    HOST_CHECK(Object == &Queues[SOURCE].MmioVSyncEvent);
    Blanks++;
    InterlockedIncrement64(&Adapter.VsyncScanoutSequence[SOURCE]);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY DriverSetAddress(IN_CONST_HANDLE Context, IN_CONST_PDXGKARG_SETVIDPNSOURCEADDRESS Args)
{
    DriverCalls++;
    return DriverStatus;
}

static NTSTATUS APIENTRY DriverSetPlanes(IN_CONST_HANDLE Context, IN_CONST_PDXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY Args)
{
    DriverCalls++;
    return DriverStatus;
}

static NTSTATUS APIENTRY DriverSetPlanes3(IN_CONST_HANDLE Context, IN_OUT_PDXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 Args)
{
    DriverCalls++;
    Args->ppPlanes[0]->OutputFlags.FlipConvertedToImmediate = Converts;
    return DriverStatus;
}

static VOID FlipAddress(BOOLEAN Immediate)
{
    DXGKP_MMIO_FLIP_CALL Call;

    RtlZeroMemory(&Call, sizeof(Call));
    Call.Adapter = &Adapter;
    Call.Args.VidPnSourceId = SOURCE;
    Call.Args.Flags.FlipImmediate = Immediate;
    Call.Args.Flags.FlipOnNextVSync = !Immediate;
    DxgkpSetMmioSourceAddress(&Call);
    HOST_CHECK(Call.Status == DriverStatus);
}

static VOID FlipPlanes(BOOLEAN Immediate)
{
    DXGKP_MMIO_OVERLAY_CALL Call;

    RtlZeroMemory(&Call, sizeof(Call));
    Call.Adapter = &Adapter;
    Call.Args.VidPnSourceId = SOURCE;
    Call.Args.PlaneCount = 1;
    Call.Args.pPlanes = Call.Planes;
    Call.Args.Flags.FlipImmediate = Immediate;
    Call.Args.Flags.FlipOnNextVSync = !Immediate;
    DxgkpSetMmioOverlays(&Call);
    HOST_CHECK(Call.Status == DriverStatus);
}

static VOID FlipPlanes3(BOOLEAN Immediate)
{
    DXGKP_MMIO_MPO3_CALL Call;

    RtlZeroMemory(&Call, sizeof(Call));
    Call.Adapter = &Adapter;
    Call.PlanePointers[0] = &Call.Planes[0];
    Call.Planes[0].InputFlags.Enabled = 1;
    Call.Planes[0].InputFlags.FlipImmediate = Immediate;
    Call.Planes[0].InputFlags.FlipOnNextVSync = !Immediate;
    Call.Args.VidPnSourceId = SOURCE;
    Call.Args.PlaneCount = 1;
    Call.Args.ppPlanes = Call.PlanePointers;
    DxgkpSetMmioMpo3(&Call);
    HOST_CHECK(Call.Status == DriverStatus);
}

static VOID FlipScanout3(BOOLEAN Immediate)
{
    DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 Args;
    DXGK_MULTIPLANE_OVERLAY_PLANE3 Plane, *Pointer = &Plane;
    DXGKP_SCANOUT_MPO3_CALL Call = {&Adapter, &Args, STATUS_UNSUCCESSFUL};

    RtlZeroMemory(&Args, sizeof(Args));
    RtlZeroMemory(&Plane, sizeof(Plane));
    Plane.InputFlags.Enabled = 1;
    Plane.InputFlags.FlipImmediate = Immediate;
    Plane.InputFlags.FlipOnNextVSync = !Immediate;
    Args.VidPnSourceId = SOURCE;
    Args.PlaneCount = 1;
    Args.ppPlanes = &Pointer;
    DxgkpSetScanoutMpo3(&Call);
    HOST_CHECK(Call.Status == DriverStatus);
}

/* Blanks waited for by Frames flips and the room for one more */
static ULONG Waited(VOID (*Flip)(BOOLEAN), const BOOLEAN *Immediate, ULONG Frames)
{
    ULONG Frame;
    KIRQL Irql;

    Blanks = DriverCalls = 0;
    RtlZeroMemory((PVOID)Adapter.VsyncScanoutSequence, sizeof(Adapter.VsyncScanoutSequence));
    RtlZeroMemory((PVOID)Adapter.ScanoutPendingUntil, sizeof(Adapter.ScanoutPendingUntil));
    for (Frame = 0; Frame < Frames; Frame++)
    {
        DxgkpWaitForScanoutQueueRoom(&Adapter, SOURCE);
        KeRaiseIrql(DISPATCH_LEVEL, &Irql);
        Flip(Immediate[Frame]);
        KeLowerIrql(Irql);
    }
    DxgkpWaitForScanoutQueueRoom(&Adapter, SOURCE);
    HOST_CHECK(DriverCalls == Frames);
    return Blanks;
}

int main(void)
{
    static const struct
    {
        PCSTR Name;
        VOID (*Flip)(BOOLEAN);
        BOOLEAN Converts;
    } Paths[] =
    {
        {"SetVidPnSourceAddress", FlipAddress, FALSE},
        {"SetVidPnSourceAddressWithMultiPlaneOverlay", FlipPlanes, FALSE},
        {"SetVidPnSourceAddressWithMultiPlaneOverlay3", FlipPlanes3, TRUE},
        {"SetVidPnSourceAddressWithMultiPlaneOverlay3 for the desktop", FlipScanout3, TRUE},
    };
    static const BOOLEAN AtOnce[FRAMES] = {TRUE, TRUE, TRUE, TRUE};
    static const BOOLEAN AtBlank[FRAMES] = {FALSE, FALSE, FALSE, FALSE};
    static const BOOLEAN Mixed[FRAMES] = {TRUE, FALSE, TRUE, TRUE};
    ULONG Path, Count;

    Adapter.MiniportContext = &Miniport;
    Adapter.PresentQueues = Queues;
    Adapter.PresentQueueCount = RTL_NUMBER_OF(Queues);
    Miniport.InitData.s.DxgkDdiSetVidPnSourceAddress = DriverSetAddress;
    Miniport.InitData.s.DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay = DriverSetPlanes;
    Miniport.InitData.s.DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay3 = DriverSetPlanes3;
    for (Count = 0; Count < RTL_NUMBER_OF(Queues); Count++)
    {
        Queues[Count].Adapter = &Adapter;
        Queues[Count].VidPnSourceId = Count;
    }
    for (Path = 0; Path < RTL_NUMBER_OF(Paths); Path++)
    {
        DriverStatus = STATUS_SUCCESS;
        Converts = FALSE;
        Count = Waited(Paths[Path].Flip, AtOnce, FRAMES);
        HOST_CHECK_MSG(Count == 0, "%s: flips shown at once wait for %u blanks", Paths[Path].Name, Count);
        Count = Waited(Paths[Path].Flip, AtBlank, FRAMES);
        HOST_CHECK_MSG(Count == FRAMES, "%s: flips for the blank wait for %u blanks", Paths[Path].Name, Count);
        Count = Waited(Paths[Path].Flip, Mixed, FRAMES);
        HOST_CHECK_MSG(Count == 1, "%s: one flip for the blank waits for %u blanks", Paths[Path].Name, Count);
        if (Paths[Path].Converts)
        {
            Converts = TRUE;
            Count = Waited(Paths[Path].Flip, AtBlank, FRAMES);
            HOST_CHECK_MSG(Count == 0, "%s: flips the driver shows at once wait for %u blanks", Paths[Path].Name, Count);
            Converts = FALSE;
        }
        DriverStatus = STATUS_UNSUCCESSFUL;
        Count = Waited(Paths[Path].Flip, AtBlank, FRAMES);
        HOST_CHECK_MSG(Count == 0, "%s: refused flips wait for %u blanks", Paths[Path].Name, Count);
    }
    return HOST_CHECK_DONE();
}
