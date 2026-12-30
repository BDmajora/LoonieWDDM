/*
 * PROJECT:     LiberNT WDDM tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Modes, flips and vertical blanks of the test GPU's miniport
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "wddmgpu.h"

#define REFRESH_HZ      60
#define FAST_REFRESH_HZ 144

static const SIZE Modes[] = {{1024, 768}, {800, 600}, {640, 480}, {1280, 720}};

typedef struct _HEAD_MODE
{
    SIZE Size;
    D3DDDI_RATIONAL Rate;
} HEAD_MODE;

static const HEAD_MODE SecondHeadModes[] =
{
    {{640, 480}, {50, 1}}, {{640, 480}, {59, 1}}, {{640, 480}, {594, 10}}, {{640, 480}, {619, 10}}, {{640, 480}, {120, 1}},
    {{800, 600}, {50, 1}}, {{800, 600}, {56, 1}}, {{800, 600}, {617, 10}}, {{800, 600}, {75, 1}}, {{1024, 768}, {50, 1}},
    {{1024, 768}, {60000, 1001}}, {{1024, 768}, {603, 10}}, {{1024, 768}, {61, 1}}, {{1024, 768}, {62, 1}}, {{1024, 768}, {75, 1}},
    {{1024, 768}, {100, 1}}, {{1024, 768}, {144, 1}}, {{1280, 720}, {60000, 1001}}, {{1280, 720}, {50, 1}}, {{1280, 1024}, {60, 1}},
    {{1280, 1024}, {75, 1}}, {{1152, 864}, {75, 1}}, {{1366, 768}, {60, 1}}, {{1366, 768}, {995, 10}}, {{1366, 768}, {1005, 10}},
    {{1600, 900}, {60, 1}}, {{1600, 1200}, {60, 1}}, {{1920, 1080}, {60, 1}}, {{1000, 1100}, {60, 1}}, {{1000, 700}, {60000, 1001}},
    {{1000, 701}, {5994, 100}}, {{1000, 701}, {5995, 100}}, {{1000, 702}, {60, 1}}, {{1000, 702}, {5992, 100}}, {{1000, 703}, {60, 1}},
    {{1000, 703}, {599, 10}}, {{1000, 704}, {60, 1}}, {{1000, 704}, {5997, 100}}, {{1000, 705}, {60, 1}}, {{1000, 705}, {5998, 100}},
    {{1000, 706}, {24, 1}}, {{1000, 706}, {24000, 1001}},
};

static BOOLEAN HeadMode(ULONG Head, ULONG Index, HEAD_MODE *Mode)
{
    ULONG Count = RTL_NUMBER_OF(Modes);

    if ((DriverOptions & TESTGPU_OPTION_CLONE) && Head == 0)
        Count *= 2;
    if (Index < Count)
    {
        Mode->Size = Modes[Index % RTL_NUMBER_OF(Modes)];
        Mode->Rate.Numerator = Index < RTL_NUMBER_OF(Modes) ? REFRESH_HZ : FAST_REFRESH_HZ;
        Mode->Rate.Denominator = 1;
        return TRUE;
    }
    Index -= Count;
    if (!(DriverOptions & TESTGPU_OPTION_LISTS) || Head != 1 || Index >= RTL_NUMBER_OF(SecondHeadModes))
        return FALSE;
    *Mode = SecondHeadModes[Index];
    return TRUE;
}

static BOOLEAN SizeCameBefore(ULONG Head, ULONG Index, const HEAD_MODE *Mode)
{
    HEAD_MODE Other;

    while (Index-- > 0)
    {
        if (HeadMode(Head, Index, &Other) && Other.Size.cx == Mode->Size.cx && Other.Size.cy == Mode->Size.cy)
            return TRUE;
    }
    return FALSE;
}

VOID GpuNotifyVSync(PWDDMGPU_DEVICE Device, ULONG Head)
{
    DXGK_MULTIPLANE_OVERLAY_VSYNC_INFO Planes[TESTGPU_PLANES];
    DXGKARGCB_NOTIFY_INTERRUPT_DATA Data;
    DXGK_MULTIPLANE_OVERLAY_VSYNC_INFO2 Presents[TESTGPU_PLANES];
    ULONG Shown, Offset, Index, Count = 0;

    if (Device->HwFlips)
    {
        GpuAdvanceFlips(Device, Head);
        return;
    }
    RtlZeroMemory(&Data, sizeof(Data));
    if (DriverOptions & TESTGPU_OPTION_TIMINGS)
    {
        LARGE_INTEGER Frequency;

        RtlZeroMemory(Presents, sizeof(Presents));
        for (Index = 0; Index < TESTGPU_PLANES; Index++)
        {
            if (GpuRead(Device, TESTGPU_PLANE(Head, Index, TESTGPU_PLANE_SHOWN)) == 0)
                continue;
            Presents[Count].LayerIndex = Index;
            Presents[Count].PresentId = (ULONG64)GpuRead(Device, TESTGPU_PLANE(Head, Index, TESTGPU_PLANE_SCANNED_HIGH)) << 32 |
                                        GpuRead(Device, TESTGPU_PLANE(Head, Index, TESTGPU_PLANE_SCANNED_LOW));
            Count++;
        }
        TRACE4(NotifyVSync, Head, Count, Presents[0].LayerIndex, Presents[0].PresentId);
        Data.InterruptType = DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2;
        Data.CrtcVsyncWithMultiPlaneOverlay2.VidPnTargetId = Head;
        Data.CrtcVsyncWithMultiPlaneOverlay2.PhysicalAdapterMask = 1;
        Data.CrtcVsyncWithMultiPlaneOverlay2.MultiPlaneOverlayVsyncInfoCount = Count;
        Data.CrtcVsyncWithMultiPlaneOverlay2.pMultiPlaneOverlayVsyncInfo = Presents;
        Data.CrtcVsyncWithMultiPlaneOverlay2.GpuClockCounter = KeQueryPerformanceCounter(&Frequency).QuadPart;
        Data.CrtcVsyncWithMultiPlaneOverlay2.GpuFrequency = Frequency.QuadPart;
    }
    else if (DriverOptions & TESTGPU_OPTION_MPO)
    {
        RtlZeroMemory(Planes, sizeof(Planes));
        for (Index = 0; Index < TESTGPU_PLANES; Index++)
        {
            if (GpuRead(Device, TESTGPU_PLANE(Head, Index, TESTGPU_PLANE_SHOWN)) == 0)
                continue;
            Planes[Count].LayerIndex = Index;
            Planes[Count].Enabled = TRUE;
            Planes[Count].PhysicalAddress.QuadPart =
                TESTGPU_SEGMENT_BASE + GpuRead(Device, TESTGPU_PLANE(Head, Index, TESTGPU_PLANE_SCANNED));
            Count++;
        }
        TRACE4(NotifyVSync, Head, Count, Planes[0].LayerIndex, Planes[0].PhysicalAddress.QuadPart);
        Data.InterruptType = DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY;
        Data.CrtcVsyncWithMultiPlaneOverlay.VidPnTargetId = Head;
        Data.CrtcVsyncWithMultiPlaneOverlay.PhysicalAdapterMask = 1;
        Data.CrtcVsyncWithMultiPlaneOverlay.MultiPlaneOverlayVsyncInfoCount = Count;
        Data.CrtcVsyncWithMultiPlaneOverlay.pMultiPlaneOverlayVsyncInfo = Planes;
    }
    else
    {
        Shown = GpuRead(Device, TESTGPU_PLANE(Head, 0, TESTGPU_PLANE_SHOWN));
        Offset = GpuRead(Device, TESTGPU_PLANE(Head, 0, TESTGPU_PLANE_SCANNED));
        Data.InterruptType = DXGK_INTERRUPT_CRTC_VSYNC;
        Data.CrtcVsync.VidPnTargetId = Head;
        Data.CrtcVsync.PhysicalAddress.QuadPart = Shown ? TESTGPU_SEGMENT_BASE + Offset : 0;
        Data.CrtcVsync.PhysicalAdapterMask = 1;
        TRACE2(NotifyVSync, Head, Data.CrtcVsync.PhysicalAddress.QuadPart);
    }
    Device->Dxgk.DxgkCbNotifyInterrupt(Device->Dxgk.DeviceHandle, &Data);
}

VOID GpuStagePlane(PWDDMGPU_DEVICE Device, ULONG Head, ULONG Plane, ULONG64 Address, ULONG64 PresentId, ULONG Pitch, ULONG Pixel,
                   POINT Source, const RECT *Target)
{
    GpuWrite(Device, TESTGPU_PLANE(Head, Plane, TESTGPU_PLANE_PIXEL), Pixel);
    GpuWrite(Device, TESTGPU_PLANE(Head, Plane, TESTGPU_PLANE_ENABLE), 1);
    GpuWrite(Device, TESTGPU_PLANE(Head, Plane, TESTGPU_PLANE_ADDRESS), (ULONG)(Address - TESTGPU_SEGMENT_BASE));
    GpuWrite(Device, TESTGPU_PLANE(Head, Plane, TESTGPU_PLANE_PITCH), Pitch);
    GpuWrite(Device, TESTGPU_PLANE(Head, Plane, TESTGPU_PLANE_SOURCE), TESTGPU_POINT(Source.x, Source.y));
    GpuWrite(Device, TESTGPU_PLANE(Head, Plane, TESTGPU_PLANE_POSITION), TESTGPU_POINT(Target->left, Target->top));
    GpuWrite(Device, TESTGPU_PLANE(Head, Plane, TESTGPU_PLANE_SIZE),
             TESTGPU_POINT(Target->right - Target->left, Target->bottom - Target->top));
    GpuWrite(Device, TESTGPU_PLANE(Head, Plane, TESTGPU_PLANE_PRESENT_LOW), (ULONG)PresentId);
    GpuWrite(Device, TESTGPU_PLANE(Head, Plane, TESTGPU_PLANE_PRESENT_HIGH), (ULONG)(PresentId >> 32));
}

/* Without the clone option a source drives the head of its own number, lit or not */
static BOOLEAN HeadShows(PWDDMGPU_DEVICE Device, ULONG Head, ULONG Source)
{
    if (!(DriverOptions & TESTGPU_OPTION_CLONE))
        return Head == Source;
    return Device->Heads[Head].Lit && Device->Heads[Head].Source == Source;
}

NTSTATUS APIENTRY GpuSetVidPnSourceAddress(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_SETVIDPNSOURCEADDRESS pSetVidPnSourceAddress)
{
    PWDDMGPU_DEVICE Device = (PWDDMGPU_DEVICE)hAdapter;
    ULONG Head, Shown = pSetVidPnSourceAddress->VidPnSourceId;
    PTESTGPU_TRACE_RECORD Record =
        TRACE6(SetVidPnSourceAddress, Shown, pSetVidPnSourceAddress->PrimarySegment, pSetVidPnSourceAddress->PrimaryAddress.QuadPart,
               pSetVidPnSourceAddress->Flags.Value, pSetVidPnSourceAddress->hAllocation, pSetVidPnSourceAddress->ContextCount);
    PWDDMGPU_ALLOCATION Allocation = pSetVidPnSourceAddress->hAllocation;
    POINT Source = {0, 0};
    RECT Target = {0, 0, 0, 0};

    if (Shown >= TESTGPU_HEADS)
        return TraceDone(Record, STATUS_INVALID_PARAMETER);
    for (Head = 0; Head < TESTGPU_HEADS; Head++)
    {
        if (!HeadShows(Device, Head, Shown))
            continue;
        Target.right = Device->Heads[Head].Width;
        Target.bottom = Device->Heads[Head].Height;
        GpuStagePlane(Device, Head, 0, pSetVidPnSourceAddress->PrimaryAddress.QuadPart, 0,
                   Allocation ? Allocation->Data.Pitch : Device->Heads[Head].Pitch,
                   Allocation ? BytesPerPixel((D3DDDIFORMAT)Allocation->Data.Format) : sizeof(ULONG), Source, &Target);
        GpuWrite(Device, TESTGPU_HEAD(Head, TESTGPU_HEAD_FLIP),
                 pSetVidPnSourceAddress->Flags.FlipImmediate || pSetVidPnSourceAddress->Flags.ModeChange ? TESTGPU_FLIP_IMMEDIATE : 0);
    }
    return TraceDone(Record, STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuSetVidPnSourceAddressMpo(
    IN_CONST_HANDLE hAdapter,
    IN_CONST_PDXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY pSetVidPnSourceAddress)
{
    PWDDMGPU_DEVICE Device = (PWDDMGPU_DEVICE)hAdapter;
    ULONG Shown = pSetVidPnSourceAddress->VidPnSourceId, Head;
    const DXGK_MULTIPLANE_OVERLAY_PLANE *First = pSetVidPnSourceAddress->PlaneCount ? pSetVidPnSourceAddress->pPlanes : NULL;
    PTESTGPU_TRACE_RECORD Record =
        TRACE6(SetVidPnSourceAddressMpo, Shown, pSetVidPnSourceAddress->PlaneCount, pSetVidPnSourceAddress->Flags.Value,
               First ? First->LayerIndex : 0, First ? First->Enabled : 0, First ? First->AllocationAddress.QuadPart : 0);
    ULONG Index;

    if (Shown >= TESTGPU_HEADS || pSetVidPnSourceAddress->PlaneCount > TESTGPU_PLANES)
        return TraceDone(Record, STATUS_INVALID_PARAMETER);
    for (Index = 0; Index < pSetVidPnSourceAddress->PlaneCount; Index++)
    {
        const DXGK_MULTIPLANE_OVERLAY_PLANE *Plane = &pSetVidPnSourceAddress->pPlanes[Index];
        PWDDMGPU_ALLOCATION Allocation = Plane->hAllocation;
        POINT Source;

        if (Plane->LayerIndex >= TESTGPU_PLANES)
            return TraceDone(Record, STATUS_INVALID_PARAMETER);
        Source.x = Plane->PlaneAttributes.SrcRect.left;
        Source.y = Plane->PlaneAttributes.SrcRect.top;
        for (Head = 0; Head < TESTGPU_HEADS; Head++)
        {
            if (!HeadShows(Device, Head, Shown))
                continue;
            if (Plane->Enabled)
                GpuStagePlane(Device, Head, Plane->LayerIndex, Plane->AllocationAddress.QuadPart, 0,
                           Allocation ? Allocation->Data.Pitch : Device->Heads[Head].Pitch,
                           Allocation ? BytesPerPixel((D3DDDIFORMAT)Allocation->Data.Format) : sizeof(ULONG), Source, &Plane->PlaneAttributes.DstRect);
            else
                GpuWrite(Device, TESTGPU_PLANE(Head, Plane->LayerIndex, TESTGPU_PLANE_ENABLE), 0);
        }
    }
    for (Head = 0; Head < TESTGPU_HEADS; Head++)
    {
        if (HeadShows(Device, Head, Shown))
            GpuWrite(Device, TESTGPU_HEAD(Head, TESTGPU_HEAD_FLIP),
                     pSetVidPnSourceAddress->Flags.FlipImmediate || pSetVidPnSourceAddress->Flags.ModeChange ? TESTGPU_FLIP_IMMEDIATE : 0);
    }
    return TraceDone(Record, STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuCheckMpoSupport(IN_CONST_HANDLE hAdapter,
                                     IN_OUT_PDXGKARG_CHECKMULTIPLANEOVERLAYSUPPORT pCheckMultiPlaneOverlaySupport)
{
    PTESTGPU_TRACE_RECORD Record = TRACE1(CheckMpoSupport, pCheckMultiPlaneOverlaySupport->PlaneCount);

    UNREFERENCED_PARAMETER(hAdapter);

    pCheckMultiPlaneOverlaySupport->Supported = pCheckMultiPlaneOverlaySupport->PlaneCount <= TESTGPU_PLANES;
    return TraceDone(Record, STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuSetVidPnSourceVisibility(IN_CONST_HANDLE hAdapter,
                                              IN_CONST_PDXGKARG_SETVIDPNSOURCEVISIBILITY pSetVidPnSourceVisibility)
{
    PWDDMGPU_DEVICE Device = (PWDDMGPU_DEVICE)hAdapter;
    ULONG Head, Shown = pSetVidPnSourceVisibility->VidPnSourceId;
    PTESTGPU_TRACE_RECORD Record = TRACE2(SetVidPnSourceVisibility, Shown, pSetVidPnSourceVisibility->Visible);
    ULONG Control;

    if (Shown >= TESTGPU_HEADS)
        return TraceDone(Record, STATUS_INVALID_PARAMETER);
    for (Head = 0; Head < TESTGPU_HEADS; Head++)
    {
        if (!HeadShows(Device, Head, Shown))
            continue;
        Control = GpuRead(Device, TESTGPU_HEAD(Head, TESTGPU_HEAD_CONTROL)) & ~TESTGPU_CONTROL_VISIBLE;
        if (pSetVidPnSourceVisibility->Visible)
            Control |= TESTGPU_CONTROL_VISIBLE;
        GpuWrite(Device, TESTGPU_HEAD(Head, TESTGPU_HEAD_CONTROL), Control);
    }
    return TraceDone(Record, STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuGetScanLine(IN_CONST_HANDLE hAdapter, INOUT_PDXGKARG_GETSCANLINE pGetScanLine)
{
    PWDDMGPU_DEVICE Device = (PWDDMGPU_DEVICE)hAdapter;
    PTESTGPU_TRACE_RECORD Record = TRACE1(GetScanLine, pGetScanLine->VidPnTargetId);
    ULONG Head = pGetScanLine->VidPnTargetId;

    if (Head >= TESTGPU_HEADS)
        return TraceDone(Record, STATUS_INVALID_PARAMETER);
    pGetScanLine->ScanLine = GpuRead(Device, TESTGPU_HEAD(Head, TESTGPU_HEAD_SCANLINE));
    pGetScanLine->InVerticalBlank = (GpuRead(Device, TESTGPU_HEAD(Head, TESTGPU_HEAD_STATUS)) & TESTGPU_STATUS_IN_VBLANK) != 0;
    return TraceDone(Record, STATUS_SUCCESS);
}

typedef struct _VIDPN
{
    D3DKMDT_HVIDPN Handle;
    CONST DXGK_VIDPN_INTERFACE *Interface;
    D3DKMDT_HVIDPNTOPOLOGY Topology;
    CONST DXGK_VIDPNTOPOLOGY_INTERFACE *TopologyInterface;
} VIDPN, *PVIDPN;

static NTSTATUS OpenVidPn(PWDDMGPU_DEVICE Device, D3DKMDT_HVIDPN Handle, PVIDPN VidPn)
{
    NTSTATUS Status;

    VidPn->Handle = Handle;
    Status = Device->Dxgk.DxgkCbQueryVidPnInterface(Handle, DXGK_VIDPN_INTERFACE_VERSION_V1, &VidPn->Interface);
    if (!NT_SUCCESS(Status))
        return Status;
    return VidPn->Interface->pfnGetTopology(Handle, &VidPn->Topology, &VidPn->TopologyInterface);
}

typedef NTSTATUS PATH_ROUTINE(PVIDPN VidPn, CONST D3DKMDT_VIDPN_PRESENT_PATH *Path, PVOID Context);

static NTSTATUS ForEachPath(PVIDPN VidPn, PATH_ROUTINE *Routine, PVOID Context)
{
    CONST D3DKMDT_VIDPN_PRESENT_PATH *Path, *Next;
    NTSTATUS Status, Result;

    Status = VidPn->TopologyInterface->pfnAcquireFirstPathInfo(VidPn->Topology, &Path);
    if (Status == STATUS_GRAPHICS_DATASET_IS_EMPTY)
        return STATUS_SUCCESS;
    while (NT_SUCCESS(Status) && Status != STATUS_GRAPHICS_NO_MORE_ELEMENTS_IN_DATASET)
    {
        Result = Routine(VidPn, Path, Context);
        if (!NT_SUCCESS(Result))
        {
            VidPn->TopologyInterface->pfnReleasePathInfo(VidPn->Topology, Path);
            return Result;
        }
        Status = VidPn->TopologyInterface->pfnAcquireNextPathInfo(VidPn->Topology, Path, &Next);
        VidPn->TopologyInterface->pfnReleasePathInfo(VidPn->Topology, Path);
        Path = Next;
    }
    return NT_SUCCESS(Status) ? STATUS_SUCCESS : Status;
}

static BOOLEAN GetPinnedSource(PVIDPN VidPn, ULONG Source, D3DKMDT_VIDPN_SOURCE_MODE *Mode)
{
    CONST DXGK_VIDPNSOURCEMODESET_INTERFACE *Interface;
    CONST D3DKMDT_VIDPN_SOURCE_MODE *Pinned = NULL;
    D3DKMDT_HVIDPNSOURCEMODESET Set;

    if (!NT_SUCCESS(VidPn->Interface->pfnAcquireSourceModeSet(VidPn->Handle, Source, &Set, &Interface)))
        return FALSE;
    if (NT_SUCCESS(Interface->pfnAcquirePinnedModeInfo(Set, &Pinned)) && Pinned)
    {
        *Mode = *Pinned;
        Interface->pfnReleaseModeInfo(Set, Pinned);
    }
    VidPn->Interface->pfnReleaseSourceModeSet(VidPn->Handle, Set);
    return Pinned != NULL;
}

static BOOLEAN GetPinnedTarget(PVIDPN VidPn, ULONG Target, D3DKMDT_VIDPN_TARGET_MODE *Mode)
{
    CONST DXGK_VIDPNTARGETMODESET_INTERFACE *Interface;
    CONST D3DKMDT_VIDPN_TARGET_MODE *Pinned = NULL;
    D3DKMDT_HVIDPNTARGETMODESET Set;

    if (!NT_SUCCESS(VidPn->Interface->pfnAcquireTargetModeSet(VidPn->Handle, Target, &Set, &Interface)))
        return FALSE;
    if (NT_SUCCESS(Interface->pfnAcquirePinnedModeInfo(Set, &Pinned)) && Pinned)
    {
        *Mode = *Pinned;
        Interface->pfnReleaseModeInfo(Set, Pinned);
    }
    VidPn->Interface->pfnReleaseTargetModeSet(VidPn->Handle, Set);
    return Pinned != NULL;
}

static NTSTATUS CheckPath(PVIDPN VidPn, CONST D3DKMDT_VIDPN_PRESENT_PATH *Path, PVOID Context)
{
    UNREFERENCED_PARAMETER(VidPn);

    if (Path->VidPnTargetId >= TESTGPU_HEADS || Path->VidPnSourceId >= TESTGPU_HEADS ||
        (Path->VidPnSourceId != Path->VidPnTargetId && !(DriverOptions & TESTGPU_OPTION_CLONE)))
        *(PBOOLEAN)Context = FALSE;
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY GpuIsSupportedVidPn(IN_CONST_HANDLE hAdapter, INOUT_PDXGKARG_ISSUPPORTEDVIDPN pIsSupportedVidPn)
{
    PTESTGPU_TRACE_RECORD Record = TRACE1(IsSupportedVidPn, pIsSupportedVidPn->hDesiredVidPn);
    BOOLEAN Supported = TRUE;
    NTSTATUS Status;
    VIDPN VidPn;

    pIsSupportedVidPn->IsVidPnSupported = FALSE;
    if (pIsSupportedVidPn->hDesiredVidPn)
    {
        Status = OpenVidPn((PWDDMGPU_DEVICE)hAdapter, pIsSupportedVidPn->hDesiredVidPn, &VidPn);
        if (NT_SUCCESS(Status))
            Status = ForEachPath(&VidPn, CheckPath, &Supported);
        if (!NT_SUCCESS(Status))
            return TraceDone(Record, Status);
    }
    pIsSupportedVidPn->IsVidPnSupported = Supported;
    return TraceDone(Record, STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuRecommendFunctionalVidPn(IN_CONST_HANDLE hAdapter,
                                              IN_CONST_PDXGKARG_RECOMMENDFUNCTIONALVIDPN_CONST pRecommendFunctionalVidPn)
{
    UNREFERENCED_PARAMETER(hAdapter);
    return TraceDone(TRACE1(RecommendFunctionalVidPn, pRecommendFunctionalVidPn->NumberOfVidPnTargets),
                     STATUS_GRAPHICS_NO_RECOMMENDED_FUNCTIONAL_VIDPN);
}

NTSTATUS APIENTRY GpuRecommendVidPnTopology(IN_CONST_HANDLE hAdapter,
                                            IN_CONST_PDXGKARG_RECOMMENDVIDPNTOPOLOGY_CONST pRecommendVidPnTopology)
{
    UNREFERENCED_PARAMETER(hAdapter);
    return TraceDone(TRACE1(RecommendVidPnTopology, pRecommendVidPnTopology->VidPnSourceId),
                     STATUS_GRAPHICS_NO_RECOMMENDED_VIDPN_TOPOLOGY);
}

NTSTATUS APIENTRY GpuRecommendMonitorModes(IN_CONST_HANDLE hAdapter,
                                           IN_CONST_PDXGKARG_RECOMMENDMONITORMODES_CONST pRecommendMonitorModes)
{
    CONST DXGK_MONITORSOURCEMODESET_INTERFACE *Interface = pRecommendMonitorModes->pMonitorSourceModeSetInterface;
    D3DKMDT_HMONITORSOURCEMODESET Set = pRecommendMonitorModes->hMonitorSourceModeSet;
    ULONG Head = pRecommendMonitorModes->VideoPresentTargetId;
    ULONG Rate = Head < TESTGPU_HEADS ? ((PWDDMGPU_DEVICE)hAdapter)->RecommendedRate[Head] : 0;
    PTESTGPU_TRACE_RECORD Record = TRACE1(RecommendMonitorModes, Head);
    CONST D3DKMDT_MONITOR_SOURCE_MODE *Listed, *Next;
    D3DKMDT_MONITOR_SOURCE_MODE *Mode;
    NTSTATUS Status;
    SIZE_T Count = 0;
    ULONG Index;

    Interface->pfnGetNumModes(Set, &Count);
    Record->Arguments[1] = Count;
    Status = Interface->pfnAcquireFirstModeInfo(Set, &Listed);
    for (Index = 2; Status == STATUS_SUCCESS; Index++)
    {
        const D3DKMDT_VIDEO_SIGNAL_INFO *Signal = &Listed->VideoSignalInfo;

        if (Index < TESTGPU_TRACE_ARGUMENTS)
        {
            Record->Arguments[Index] = (ULONG64)Listed->Origin << 60 | (ULONG64)Listed->Preference << 56 | (ULONG64)Signal->ActiveSize.cx << 40 |
                                       (ULONG64)Signal->ActiveSize.cy << 24 |
                                       1000ull * Signal->VSyncFreq.Numerator / max(Signal->VSyncFreq.Denominator, 1);
        }
        Status = Interface->pfnAcquireNextModeInfo(Set, Listed, &Next);
        Interface->pfnReleaseModeInfo(Set, Listed);
        Listed = Next;
    }
    if (!Rate)
        return TraceDone(Record, STATUS_SUCCESS);
    Status = Interface->pfnCreateNewModeInfo(Set, &Mode);
    if (!NT_SUCCESS(Status))
        return TraceDone(Record, Status);
    Mode->VideoSignalInfo.VideoStandard = D3DKMDT_VSS_OTHER;
    Mode->VideoSignalInfo.TotalSize.cx = Mode->VideoSignalInfo.ActiveSize.cx = 1366;
    Mode->VideoSignalInfo.TotalSize.cy = Mode->VideoSignalInfo.ActiveSize.cy = 768;
    Mode->VideoSignalInfo.VSyncFreq.Numerator = Rate;
    Mode->VideoSignalInfo.VSyncFreq.Denominator = 10;
    Mode->VideoSignalInfo.HSyncFreq.Numerator = Rate * 768;
    Mode->VideoSignalInfo.HSyncFreq.Denominator = 10;
    Mode->VideoSignalInfo.PixelRate = 1366 * 768 * Rate / 10;
    Mode->VideoSignalInfo.ScanLineOrdering = D3DDDI_VSSLO_PROGRESSIVE;
    Mode->ColorBasis = D3DKMDT_CB_SRGB;
    Mode->ColorCoeffDynamicRanges.FirstChannel = 8;
    Mode->ColorCoeffDynamicRanges.SecondChannel = 8;
    Mode->ColorCoeffDynamicRanges.ThirdChannel = 8;
    Mode->Origin = D3DKMDT_MCO_DRIVER;
    Mode->Preference = D3DKMDT_MP_NOTPREFERRED;
    Status = Interface->pfnAddMode(Set, Mode);
    if (!NT_SUCCESS(Status))
        Interface->pfnReleaseModeInfo(Set, Mode);
    return TraceDone(Record, Status);
}

static NTSTATUS AddSourceModes(PVIDPN VidPn, ULONG Source, const D3DKMDT_2DREGION *Only)
{
    static const D3DDDIFORMAT SourceFormats[] = {D3DDDIFMT_A8R8G8B8, D3DDDIFMT_A2B10G10R10, D3DDDIFMT_A16B16G16R16F};
    CONST DXGK_VIDPNSOURCEMODESET_INTERFACE *Interface;
    D3DKMDT_HVIDPNSOURCEMODESET Set;
    D3DKMDT_VIDPN_SOURCE_MODE *Mode;
    HEAD_MODE Offered;
    NTSTATUS Status;
    ULONG Index, Format, Formats = (DriverOptions & TESTGPU_OPTION_DEEP) ? ARRAYSIZE(SourceFormats) : 1;

    Status = VidPn->Interface->pfnCreateNewSourceModeSet(VidPn->Handle, Source, &Set, &Interface);
    if (!NT_SUCCESS(Status))
        return Status;
    for (Index = 0; NT_SUCCESS(Status) && HeadMode(Source, Index, &Offered); Index++)
    {
        if (SizeCameBefore(Source, Index, &Offered) ||
            (Only && (Only->cx != (UINT)Offered.Size.cx || Only->cy != (UINT)Offered.Size.cy)))
        {
            continue;
        }
        for (Format = 0; NT_SUCCESS(Status) && Format < Formats; Format++)
        {
            Status = Interface->pfnCreateNewModeInfo(Set, &Mode);
            if (!NT_SUCCESS(Status))
                break;
            Mode->Type = D3DKMDT_RMT_GRAPHICS;
            Mode->Format.Graphics.PrimSurfSize.cx = Offered.Size.cx;
            Mode->Format.Graphics.PrimSurfSize.cy = Offered.Size.cy;
            Mode->Format.Graphics.VisibleRegionSize = Mode->Format.Graphics.PrimSurfSize;
            Mode->Format.Graphics.Stride = ALIGN_UP_BY(Offered.Size.cx * (SourceFormats[Format] == D3DDDIFMT_A16B16G16R16F ? 8 : 4),
                                                       TESTGPU_PITCH_ALIGNMENT);
            Mode->Format.Graphics.PixelFormat = SourceFormats[Format];
            Mode->Format.Graphics.ColorBasis = D3DKMDT_CB_SCRGB;
            Mode->Format.Graphics.PixelValueAccessMode = D3DKMDT_PVAM_DIRECT;
            Status = Interface->pfnAddMode(Set, Mode);
            if (!NT_SUCCESS(Status))
                Interface->pfnReleaseModeInfo(Set, Mode);
        }
    }
    if (NT_SUCCESS(Status))
        Status = VidPn->Interface->pfnAssignSourceModeSet(VidPn->Handle, Source, Set);
    if (!NT_SUCCESS(Status))
        VidPn->Interface->pfnReleaseSourceModeSet(VidPn->Handle, Set);
    return Status;
}

static NTSTATUS AddTargetModes(PVIDPN VidPn, ULONG Target, const D3DKMDT_2DREGION *Only)
{
    CONST DXGK_VIDPNTARGETMODESET_INTERFACE *Interface;
    D3DKMDT_HVIDPNTARGETMODESET Set;
    D3DKMDT_VIDPN_TARGET_MODE *Mode;
    HEAD_MODE Offered;
    NTSTATUS Status;
    ULONG Index;

    Status = VidPn->Interface->pfnCreateNewTargetModeSet(VidPn->Handle, Target, &Set, &Interface);
    if (!NT_SUCCESS(Status))
        return Status;
    for (Index = 0; NT_SUCCESS(Status) && HeadMode(Target, Index, &Offered); Index++)
    {
        if (Only && (Only->cx != (UINT)Offered.Size.cx || Only->cy != (UINT)Offered.Size.cy))
            continue;
        Status = Interface->pfnCreateNewModeInfo(Set, &Mode);
        if (!NT_SUCCESS(Status))
            break;
        Mode->VideoSignalInfo.VideoStandard = D3DKMDT_VSS_OTHER;
        Mode->VideoSignalInfo.TotalSize.cx = Offered.Size.cx;
        Mode->VideoSignalInfo.TotalSize.cy = Offered.Size.cy;
        Mode->VideoSignalInfo.ActiveSize = Mode->VideoSignalInfo.TotalSize;
        Mode->VideoSignalInfo.VSyncFreq = Offered.Rate;
        Mode->VideoSignalInfo.HSyncFreq.Numerator = Offered.Rate.Numerator * Offered.Size.cy;
        Mode->VideoSignalInfo.HSyncFreq.Denominator = Offered.Rate.Denominator;
        Mode->VideoSignalInfo.PixelRate = (SIZE_T)Offered.Size.cx * Offered.Size.cy * Offered.Rate.Numerator / Offered.Rate.Denominator;
        Mode->VideoSignalInfo.ScanLineOrdering = D3DDDI_VSSLO_PROGRESSIVE;
        Mode->Preference = Index == 0 ? D3DKMDT_MP_PREFERRED : D3DKMDT_MP_NOTPREFERRED;
        if (DriverOptions & TESTGPU_OPTION_TIMINGS)
            Mode->WireFormatAndPreference.Rgb = D3DKMDT_BITS_PER_COMPONENT_08 | D3DKMDT_BITS_PER_COMPONENT_10;
        Status = Interface->pfnAddMode(Set, Mode);
        if (!NT_SUCCESS(Status))
            Interface->pfnReleaseModeInfo(Set, Mode);
    }
    if (NT_SUCCESS(Status))
        Status = VidPn->Interface->pfnAssignTargetModeSet(VidPn->Handle, Target, Set);
    if (!NT_SUCCESS(Status))
        VidPn->Interface->pfnReleaseTargetModeSet(VidPn->Handle, Set);
    return Status;
}

static NTSTATUS EnumeratePath(PVIDPN VidPn, CONST D3DKMDT_VIDPN_PRESENT_PATH *Path, PVOID Context)
{
    CONST DXGKARG_ENUMVIDPNCOFUNCMODALITY *Args = Context;
    D3DKMDT_VIDPN_SOURCE_MODE SourceMode;
    D3DKMDT_VIDPN_TARGET_MODE TargetMode;
    D3DKMDT_VIDPN_PRESENT_PATH Update = *Path;
    BOOLEAN SourcePinned = GetPinnedSource(VidPn, Path->VidPnSourceId, &SourceMode);
    BOOLEAN TargetPinned = GetPinnedTarget(VidPn, Path->VidPnTargetId, &TargetMode);
    BOOLEAN Changed = FALSE;
    NTSTATUS Status = STATUS_SUCCESS;

    if (!SourcePinned && !(Args->EnumPivotType == D3DKMDT_EPT_VIDPNSOURCE && Args->EnumPivot.VidPnSourceId == Path->VidPnSourceId))
        Status = AddSourceModes(VidPn, Path->VidPnSourceId, TargetPinned ? &TargetMode.VideoSignalInfo.ActiveSize : NULL);
    if (NT_SUCCESS(Status) && !TargetPinned &&
        !(Args->EnumPivotType == D3DKMDT_EPT_VIDPNTARGET && Args->EnumPivot.VidPnTargetId == Path->VidPnTargetId))
        Status = AddTargetModes(VidPn, Path->VidPnTargetId, SourcePinned ? &SourceMode.Format.Graphics.PrimSurfSize : NULL);
    if (!NT_SUCCESS(Status))
        return Status;
    if (Args->EnumPivotType != D3DKMDT_EPT_SCALING && Path->ContentTransformation.Scaling == D3DKMDT_VPPS_UNPINNED)
    {
        RtlZeroMemory(&Update.ContentTransformation.ScalingSupport, sizeof(Update.ContentTransformation.ScalingSupport));
        Update.ContentTransformation.ScalingSupport.Identity = 1;
        Changed = TRUE;
    }
    if (Args->EnumPivotType != D3DKMDT_EPT_ROTATION && Path->ContentTransformation.Rotation == D3DKMDT_VPPR_UNPINNED)
    {
        RtlZeroMemory(&Update.ContentTransformation.RotationSupport, sizeof(Update.ContentTransformation.RotationSupport));
        Update.ContentTransformation.RotationSupport.Identity = 1;
        Update.ContentTransformation.RotationSupport.Offset0 = 1;
        if (DriverOptions & TESTGPU_OPTION_ROTATION)
        {
            Update.ContentTransformation.RotationSupport.Rotate90 = 1;
            Update.ContentTransformation.RotationSupport.Rotate180 = 1;
            Update.ContentTransformation.RotationSupport.Rotate270 = 1;
        }
        Changed = TRUE;
    }
    return Changed ? VidPn->TopologyInterface->pfnUpdatePathSupportInfo(VidPn->Topology, &Update) : STATUS_SUCCESS;
}

NTSTATUS APIENTRY GpuEnumVidPnCofuncModality(IN_CONST_HANDLE hAdapter,
                                             IN_CONST_PDXGKARG_ENUMVIDPNCOFUNCMODALITY_CONST pEnumCofuncModality)
{
    PTESTGPU_TRACE_RECORD Record = TRACE3(EnumVidPnCofuncModality, pEnumCofuncModality->EnumPivotType,
                                          pEnumCofuncModality->EnumPivot.VidPnSourceId, pEnumCofuncModality->EnumPivot.VidPnTargetId);
    NTSTATUS Status;
    VIDPN VidPn;

    Status = OpenVidPn((PWDDMGPU_DEVICE)hAdapter, pEnumCofuncModality->hConstrainingVidPn, &VidPn);
    if (NT_SUCCESS(Status))
        Status = ForEachPath(&VidPn, EnumeratePath, (PVOID)pEnumCofuncModality);
    return TraceDone(Record, Status);
}

typedef struct _COMMIT
{
    PWDDMGPU_DEVICE Device;
    ULONG Source;
    ULONG Lit;
    ULONG Rotation;
    D3DKMDT_2DREGION Size;
} COMMIT, *PCOMMIT;

static NTSTATUS CommitPath(PVIDPN VidPn, CONST D3DKMDT_VIDPN_PRESENT_PATH *Path, PVOID Context)
{
    PCOMMIT Commit = Context;
    PWDDMGPU_DEVICE Device = Commit->Device;
    ULONG Head = Path->VidPnTargetId;
    D3DKMDT_VIDPN_SOURCE_MODE SourceMode;
    D3DKMDT_VIDPN_TARGET_MODE TargetMode;
    ULONG Control;

    if (Commit->Source != D3DDDI_ID_ALL && Commit->Source != Path->VidPnSourceId)
        return STATUS_SUCCESS;
    if (Head >= TESTGPU_HEADS || (Path->VidPnSourceId != Head && !(DriverOptions & TESTGPU_OPTION_CLONE)))
        return STATUS_GRAPHICS_VIDPN_TOPOLOGY_NOT_SUPPORTED;
    if (!GetPinnedSource(VidPn, Path->VidPnSourceId, &SourceMode) || !GetPinnedTarget(VidPn, Head, &TargetMode))
        return STATUS_SUCCESS;
    Device->Heads[Head].Width = SourceMode.Format.Graphics.PrimSurfSize.cx;
    Device->Heads[Head].Height = SourceMode.Format.Graphics.PrimSurfSize.cy;
    Device->Heads[Head].Pitch = SourceMode.Format.Graphics.Stride;
    GpuWrite(Device, TESTGPU_HEAD(Head, TESTGPU_HEAD_WIDTH), Device->Heads[Head].Width);
    GpuWrite(Device, TESTGPU_HEAD(Head, TESTGPU_HEAD_HEIGHT), Device->Heads[Head].Height);
    GpuWrite(Device, TESTGPU_HEAD(Head, TESTGPU_HEAD_REFRESH),
             (ULONG)(1000ull * TargetMode.VideoSignalInfo.VSyncFreq.Numerator / TargetMode.VideoSignalInfo.VSyncFreq.Denominator));
    GpuWrite(Device, TESTGPU_HEAD(Head, TESTGPU_HEAD_MODE_COMMIT), 1);
    Control = GpuRead(Device, TESTGPU_HEAD(Head, TESTGPU_HEAD_CONTROL));
    GpuWrite(Device, TESTGPU_HEAD(Head, TESTGPU_HEAD_CONTROL), Control | TESTGPU_CONTROL_ENABLE);
    Device->Heads[Head].Source = Path->VidPnSourceId;
    Device->Heads[Head].Rotation = Path->ContentTransformation.Rotation;
    Device->Heads[Head].Lit = TRUE;
    Commit->Lit |= 1u << Head;
    Commit->Rotation = Path->ContentTransformation.Rotation;
    Commit->Size = SourceMode.Format.Graphics.PrimSurfSize;
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY GpuCommitVidPn(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_COMMITVIDPN_CONST pCommitVidPn)
{
    PWDDMGPU_DEVICE Device = (PWDDMGPU_DEVICE)hAdapter;
    PTESTGPU_TRACE_RECORD Record =
        TRACE4(CommitVidPn, pCommitVidPn->AffectedVidPnSourceId, pCommitVidPn->MonitorConnectivityChecks, pCommitVidPn->hPrimaryAllocation,
               pCommitVidPn->Flags.PathPowerTransition | pCommitVidPn->Flags.PathPoweredOff << 1);
    COMMIT Commit = {Device, pCommitVidPn->AffectedVidPnSourceId};
    NTSTATUS Status;
    ULONG Head, Control;
    VIDPN VidPn;

    Status = OpenVidPn(Device, pCommitVidPn->hFunctionalVidPn, &VidPn);
    if (NT_SUCCESS(Status))
        Status = ForEachPath(&VidPn, CommitPath, &Commit);
    if (!NT_SUCCESS(Status))
        return TraceDone(Record, Status);
    for (Head = 0; Head < TESTGPU_HEADS; Head++)
    {
        if ((Commit.Source != D3DDDI_ID_ALL && !HeadShows(Device, Head, Commit.Source)) || (Commit.Lit & 1u << Head))
            continue;
        Device->Heads[Head].Lit = FALSE;
        Control = GpuRead(Device, TESTGPU_HEAD(Head, TESTGPU_HEAD_CONTROL));
        GpuWrite(Device, TESTGPU_HEAD(Head, TESTGPU_HEAD_CONTROL), Control & ~(TESTGPU_CONTROL_ENABLE | TESTGPU_CONTROL_VISIBLE));
    }
    Record->Arguments[4] = Commit.Lit;
    Record->Arguments[5] = Commit.Rotation;
    Record->Arguments[6] = (ULONG64)Commit.Size.cx << 32 | Commit.Size.cy;
    return TraceDone(Record, STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuSetTimings(IN_CONST_HANDLE hAdapter, IN_OUT_PDXGKARG_SETTIMINGSFROMVIDPN pSetTimings)
{
    PWDDMGPU_DEVICE Device = (PWDDMGPU_DEVICE)hAdapter;
    PTESTGPU_TRACE_RECORD Record = TRACE2(SetTimings, pSetTimings->PathCount, pSetTimings->SetFlags.Value);
    COMMIT Commit = {Device, D3DDDI_ID_ALL};
    ULONG Head, Index, Control;
    NTSTATUS Status;
    VIDPN VidPn;

    for (Index = 0; Index < pSetTimings->PathCount; Index++)
    {
        DXGK_SET_TIMING_PATH_INFO *Path = &pSetTimings->pSetTimingPathInfo[Index];

        TRACE6(TimingPath, Path->VidPnTargetId, Path->OutputWireColorSpace, Path->SelectedWireFormat.Value, Path->InputFlags,
               Path->TargetState.ConnectionStatus, Path->TargetState.ConnectionChangeId);
        if (Path->VidPnTargetId >= TESTGPU_HEADS)
            return TraceDone(Record, STATUS_INVALID_PARAMETER);
        Path->OutputFlags = 0;
        if (Path->Input.Active)
            GpuQueueChange(Device, Path->VidPnTargetId + TESTGPU_HEADS, LinkConfigurationSucceeded);
        GpuDescribeChange(Device, Path->VidPnTargetId + (Path->Input.Active ? TESTGPU_HEADS : 0), &Path->TargetState);
        Path->DiagnosticInfo = 0;
        Path->GlitchCause = DXGK_GLITCH_CAUSE_NONE;
        Path->GlitchEffect = DXGK_GLITCH_EFFECT_SEAMLESS;
        Path->GlitchDuration = DXGK_GLITCH_DURATION_NONE;
    }
    Status = OpenVidPn(Device, pSetTimings->hFunctionalVidPn, &VidPn);
    if (NT_SUCCESS(Status))
        Status = ForEachPath(&VidPn, CommitPath, &Commit);
    if (!NT_SUCCESS(Status))
        return TraceDone(Record, Status);
    for (Head = 0; Head < TESTGPU_HEADS; Head++)
    {
        if (Commit.Lit & 1u << Head)
            continue;
        Device->Heads[Head].Lit = FALSE;
        Control = GpuRead(Device, TESTGPU_HEAD(Head, TESTGPU_HEAD_CONTROL));
        GpuWrite(Device, TESTGPU_HEAD(Head, TESTGPU_HEAD_CONTROL), Control & ~(TESTGPU_CONTROL_ENABLE | TESTGPU_CONTROL_VISIBLE));
    }
    pSetTimings->pResultsFlags->Value = 0;
    Record->Arguments[2] = Commit.Lit;
    C_ASSERT(5 + TESTGPU_HEADS <= RTL_NUMBER_OF(Record->Arguments));
    for (Head = 0; Head < TESTGPU_HEADS; Head++)
    {
        if (Device->Heads[Head].Lit)
            Record->Arguments[5 + Head] = TESTGPU_TIMING_STATE(Device->Heads[Head].Rotation, Device->Heads[Head].Width, Device->Heads[Head].Height);
    }
    TraceDone(Record, STATUS_SUCCESS);
    if (pSetTimings->PathCount != 0)
        Device->Dxgk.DxgkCbIndicateConnectorChange(Device->Dxgk.DeviceHandle);
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY GpuSetVidPnSourceAddressMpo3(
    IN_CONST_HANDLE hAdapter,
    IN_OUT_PDXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 pSetVidPnSourceAddress)
{
    PWDDMGPU_DEVICE Device = (PWDDMGPU_DEVICE)hAdapter;
    ULONG Shown = pSetVidPnSourceAddress->VidPnSourceId, Head, Index;
    const DXGK_MULTIPLANE_OVERLAY_PLANE3 *Plane = pSetVidPnSourceAddress->PlaneCount ? pSetVidPnSourceAddress->ppPlanes[0] : NULL;
    const DXGK_HDR_METADATA *Metadata = pSetVidPnSourceAddress->pHDRMetaData;
    PTESTGPU_TRACE_RECORD Record =
        TRACE7(SetVidPnSourceAddressMpo3, Shown, pSetVidPnSourceAddress->PlaneCount, pSetVidPnSourceAddress->InputFlags.Value,
               Plane ? Plane->LayerIndex : 0, Plane ? Plane->InputFlags.Value : 0, Plane ? Plane->PresentId : 0,
               Plane && Plane->ContextCount ? Plane->ppContextData[0]->SegmentAddress.QuadPart : 0);
    BOOLEAN Immediate = FALSE;

    TRACE6(FlipDetails, Shown, pSetVidPnSourceAddress->Duration, Plane ? Plane->MaxImmediateFlipLine : 0,
           Plane ? Plane->PlaneAttributes.ColorSpaceType : 0, Plane ? Plane->PlaneAttributes.SDRWhiteLevel : 0,
           Metadata ? (ULONG64)1 << 63 | (ULONG64)Metadata->Type << 32 | Metadata->Size : 0);
    if (Shown >= TESTGPU_HEADS || pSetVidPnSourceAddress->PlaneCount > TESTGPU_PLANES)
        return TraceDone(Record, STATUS_INVALID_PARAMETER);
    if (Device->HwFlips)
        return TraceDone(Record, GpuQueueFlip(Device, pSetVidPnSourceAddress));
    for (Index = 0; Index < pSetVidPnSourceAddress->PlaneCount; Index++)
    {
        PWDDMGPU_ALLOCATION Allocation;
        POINT Source;

        Plane = pSetVidPnSourceAddress->ppPlanes[Index];
        if (Plane->LayerIndex >= TESTGPU_PLANES || (Plane->InputFlags.Enabled && Plane->ContextCount == 0))
            return TraceDone(Record, STATUS_INVALID_PARAMETER);
        Immediate |= Plane->InputFlags.FlipImmediate;
        for (Head = 0; Head < TESTGPU_HEADS; Head++)
        {
            if (!HeadShows(Device, Head, Shown))
                continue;
            if (!Plane->InputFlags.Enabled)
            {
                GpuWrite(Device, TESTGPU_PLANE(Head, Plane->LayerIndex, TESTGPU_PLANE_ENABLE), 0);
                continue;
            }
            Allocation = Plane->ppContextData[0]->hAllocation;
            Source.x = Plane->PlaneAttributes.SrcRect.left;
            Source.y = Plane->PlaneAttributes.SrcRect.top;
            GpuStagePlane(Device, Head, Plane->LayerIndex, Plane->ppContextData[0]->SegmentAddress.QuadPart, Plane->PresentId,
                       Allocation ? Allocation->Data.Pitch : Device->Heads[Head].Pitch,
                       Allocation ? BytesPerPixel((D3DDDIFORMAT)Allocation->Data.Format) : sizeof(ULONG), Source, &Plane->PlaneAttributes.DstRect);
        }
    }
    for (Head = 0; Head < TESTGPU_HEADS; Head++)
    {
        if (HeadShows(Device, Head, Shown))
            GpuWrite(Device, TESTGPU_HEAD(Head, TESTGPU_HEAD_FLIP), Immediate ? TESTGPU_FLIP_IMMEDIATE : 0);
    }
    return TraceDone(Record, STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuCheckMpoSupport3(IN_CONST_HANDLE hAdapter, IN_OUT_PDXGKARG_CHECKMULTIPLANEOVERLAYSUPPORT3 pCheck)
{
    PTESTGPU_TRACE_RECORD Record =
        TRACE3(CheckMpoSupport3, pCheck->PlaneCount, pCheck->PostCompositionCount,
               pCheck->PlaneCount ? pCheck->ppPlanes[0]->PlaneAttributes.ColorSpaceType : 0);

    UNREFERENCED_PARAMETER(hAdapter);
    pCheck->ReturnInfo.Value = 0;
    pCheck->Supported = pCheck->PlaneCount <= ((DriverOptions & TESTGPU_OPTION_MPO) ? TESTGPU_PLANES : 1) * TESTGPU_HEADS;
    return TraceDone(Record, STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuPostMpoPresent(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_POSTMULTIPLANEOVERLAYPRESENT pPostPresent)
{
    UNREFERENCED_PARAMETER(hAdapter);
    return TraceDone(TRACE3(PostMpoPresent, pPostPresent->VidPnTargetId, pPostPresent->LayerIndex, pPostPresent->PresentID), STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuValidateAllocationProperty(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_VALIDATEUPDATEALLOCPROPERTY pValidate)
{
    UNREFERENCED_PARAMETER(hAdapter);
    return TraceDone(TRACE2(ValidateAllocationProperty, pValidate->hAllocation, pValidate->PropertyMaskValue), STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuGetMpoCaps(IN_CONST_HANDLE hAdapter, IN_OUT_PDXGKARG_GETMULTIPLANEOVERLAYCAPS pCaps)
{
    ULONG Planes = (DriverOptions & TESTGPU_OPTION_MPO) ? TESTGPU_PLANES : 1;

    UNREFERENCED_PARAMETER(hAdapter);
    pCaps->MaxPlanes = Planes;
    pCaps->MaxRGBPlanes = Planes;
    pCaps->MaxYUVPlanes = 0;
    pCaps->OverlayCaps.Value = 0;
    pCaps->OverlayCaps.Immediate = !(DriverOptions & TESTGPU_OPTION_NO_IMMEDIATE);
    pCaps->MaxStretchFactor = 1.0f;
    pCaps->MaxShrinkFactor = 1.0f;
    return TraceDone(TRACE1(GetMpoCaps, pCaps->VidPnSourceId), STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuGetPostCompositionCaps(IN_CONST_HANDLE hAdapter, IN_OUT_PDXGKARG_GETPOSTCOMPOSITIONCAPS pCaps)
{
    UNREFERENCED_PARAMETER(hAdapter);
    pCaps->MaxStretchFactor = 1.0f;
    pCaps->MaxShrinkFactor = 1.0f;
    return TraceDone(TRACE1(GetPostCompositionCaps, pCaps->VidPnSourceId), STATUS_SUCCESS);
}

/* The middle of a table, or the middle and the scale of a DXGI ramp */
static ULONG64 RampValue(const D3DKMDT_GAMMA_RAMP *Ramp)
{
    ULONG64 Value = 0;

    if (Ramp->Type == D3DDDI_GAMMARAMP_RGB256x3x16)
        Value = Ramp->Data.pRgb256x3x16->Green[128];
    else if (Ramp->Type == D3DDDI_GAMMARAMP_DXGI_1)
    {
        RtlCopyMemory(&Value, &Ramp->Data.pDxgi1->Scale.Green, sizeof(float));
        RtlCopyMemory((PUCHAR)&Value + sizeof(float), &Ramp->Data.pDxgi1->GammaCurve[512].Green, sizeof(float));
    }
    return Value;
}

NTSTATUS APIENTRY GpuSetTargetGamma(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_SETTARGETGAMMA pSetTargetGamma)
{
    const D3DKMDT_GAMMA_RAMP *Ramp = &pSetTargetGamma->GammaRamp;

    UNREFERENCED_PARAMETER(hAdapter);
    return TraceDone(TRACE5(SetTargetGamma, pSetTargetGamma->TargetId, 0, Ramp->Type, Ramp->DataSize, RampValue(Ramp)), STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuSetTargetContentType(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_SETTARGETCONTENTTYPE pSetContentType)
{
    UNREFERENCED_PARAMETER(hAdapter);
    return TraceDone(TRACE2(SetTargetContentType, pSetContentType->TargetId, pSetContentType->ContentType), STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuSetTargetCopyProtection(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_SETTARGETANALOGCOPYPROTECTION pProtection)
{
    UNREFERENCED_PARAMETER(hAdapter);
    return TraceDone(TRACE2(SetTargetCopyProtection, pProtection->TargetId, pProtection->CopyProtectionType), STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuSetTargetColorimetry(IN_CONST_HANDLE hAdapter, IN D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId,
                                          IN DXGK_COLORIMETRY Colorimetry)
{
    UNREFERENCED_PARAMETER(hAdapter);
    return TraceDone(TRACE7(SetTargetColorimetry, TargetId, Colorimetry.MinLuminance, Colorimetry.MaxLuminance,
                            Colorimetry.MaxFullFrameLuminance, Colorimetry.FormatBitDepths.Value, Colorimetry.StandardColorimetryFlags.Value,
                            (ULONG64)Colorimetry.RedPoint.cx << 32 | Colorimetry.RedPoint.cy), STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuControlModeBehavior(IN_CONST_HANDLE hAdapter, INOUT_PDXGKARG_CONTROLMODEBEHAVIOR pControl)
{
    UNREFERENCED_PARAMETER(hAdapter);
    pControl->Satisfied = pControl->Request;
    pControl->NotSatisfied.Value = 0;
    return TraceDone(TRACE1(ControlModeBehavior, pControl->Request.Value), STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuUpdateActiveVidPnPresentPath(IN_CONST_HANDLE hAdapter,
                                                  IN_CONST_PDXGKARG_UPDATEACTIVEVIDPNPRESENTPATH_CONST pUpdateActiveVidPnPresentPath)
{
    const D3DKMDT_VIDPN_PRESENT_PATH *Path = &pUpdateActiveVidPnPresentPath->VidPnPresentPathInfo;
    const D3DKMDT_GAMMA_RAMP *Ramp = &Path->GammaRamp;

    UNREFERENCED_PARAMETER(hAdapter);
    return TraceDone(TRACE5(UpdateActiveVidPnPresentPath, Path->VidPnSourceId, Path->VidPnTargetId, Ramp->Type, Ramp->DataSize, RampValue(Ramp)),
                     STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuQueryVidPnHWCapability(IN_CONST_HANDLE hAdapter, INOUT_PDXGKARG_QUERYVIDPNHWCAPABILITY pVidPnHWCaps)
{
    PTESTGPU_TRACE_RECORD Record = TRACE2(QueryVidPnHWCapability, pVidPnHWCaps->SourceId, pVidPnHWCaps->TargetId);

    UNREFERENCED_PARAMETER(hAdapter);
    RtlZeroMemory(&pVidPnHWCaps->VidPnHWCaps, sizeof(pVidPnHWCaps->VidPnHWCaps));
    return TraceDone(Record, STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuSetPointerPosition(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_SETPOINTERPOSITION pSetPointerPosition)
{
    UNREFERENCED_PARAMETER(hAdapter);
    return TraceDone(TRACE4(SetPointerPosition, pSetPointerPosition->VidPnSourceId, pSetPointerPosition->X, pSetPointerPosition->Y,
                            pSetPointerPosition->Flags.Value), STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuSetPointerShape(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_SETPOINTERSHAPE pSetPointerShape)
{
    ULONG64 Mark = MAXULONG64;
    ULONG X, Y;

    UNREFERENCED_PARAMETER(hAdapter);
    if (!(DriverOptions & TESTGPU_OPTION_POINTER))
        return TraceDone(TRACE2(SetPointerShape, pSetPointerShape->VidPnSourceId, pSetPointerShape->Flags.Value), STATUS_NOT_SUPPORTED);
    for (Y = 0; pSetPointerShape->Flags.Color && Y < pSetPointerShape->Height; Y++)
    {
        for (X = 0; X < pSetPointerShape->Width; X++)
        {
            if ((((const ULONG *)((const UCHAR *)pSetPointerShape->pPixels + Y * pSetPointerShape->Pitch))[X] & 0xFFFFFF) == TESTGPU_POINTER_MARK)
                Mark = (ULONG64)X << 32 | Y;
        }
    }
    return TraceDone(TRACE6(SetPointerShape, pSetPointerShape->VidPnSourceId, pSetPointerShape->Flags.Value,
                            (ULONG64)pSetPointerShape->Width << 32 | pSetPointerShape->Height, pSetPointerShape->Pitch,
                            (ULONG64)pSetPointerShape->XHot << 32 | pSetPointerShape->YHot, Mark), STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuSetPalette(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_SETPALETTE pSetPalette)
{
    UNREFERENCED_PARAMETER(hAdapter);
    return TraceDone(TRACE1(SetPalette, pSetPalette->VidPnSourceId), STATUS_NOT_SUPPORTED);
}
