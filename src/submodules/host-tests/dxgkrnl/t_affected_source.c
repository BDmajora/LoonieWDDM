/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Every changed source is hidden, committed alone and shown again, and a source that lost its path stays hidden
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "drivers/directx/dxgkrnl/vidpn.c"
#include "drivers/directx/dxgkrnl/display.c"
#include "drivers/directx/dxgkrnl/display_core.c"
#include <hostrt.h>

#define SOURCES 3
#define SHOWN(Source) (1u << (Source))

static PCSTR Case;
static DXGKRNL_ADAPTER Adapter;
static DXGKRNL_MINIPORT_CONTEXT Miniport;
static ULONG Transitions, HiddenLast;
static ULONG Commits, Order, Unchecked, HiddenBefore, Pending, Hidden, Made, Committed, Applied, Fails;
static DXGK_CHILD_PDO_EXTENSION Children[SOURCES];
static ULONG Reports;

NTSTATUS KeWaitForSingleObject(PVOID Object, KWAIT_REASON Reason, KPROCESSOR_MODE Mode, BOOLEAN Alertable, PLARGE_INTEGER Timeout) { return STATUS_SUCCESS; }
LONG KeReleaseMutex(PRKMUTEX Mutex, BOOLEAN Wait) { return 0; }
BOOLEAN DxgkBeginKmdTransaction(PDXGKRNL_ADAPTER a)
{
    a->KmdTransactionOwnerThread = PsGetCurrentThread();
    return TRUE;
}
VOID DxgkEndKmdTransaction(PDXGKRNL_ADAPTER a) { a->KmdTransactionOwnerThread = NULL; }
BOOLEAN DxgkAcquireKmdCall(PDXGKRNL_ADAPTER a) { return TRUE; }
VOID DxgkReleaseKmdCall(PDXGKRNL_ADAPTER a) { }
BOOLEAN DxgkCapsCoreInterfaceVersionAtLeast(ULONG Version, ULONG Level) { return FALSE; }
VOID DxgkpLoadSourceGamma(PDXGKRNL_ADAPTER a, D3DDDI_VIDEO_PRESENT_SOURCE_ID Source, D3DKMDT_GAMMA_RAMP *Ramp) { }
BOOLEAN DxgkPresentDeferVisibility(PDXGKRNL_ADAPTER a, D3DDDI_VIDEO_PRESENT_SOURCE_ID Source) { Pending |= SHOWN(Source); return TRUE; }
BOOLEAN DxgkpHasPrimaryScanout(PDXGKRNL_ADAPTER a) { return FALSE; }
VOID DxgkPresentModeCommitted(PDXGKRNL_ADAPTER a, D3DDDI_VIDEO_PRESENT_SOURCE_ID Source) { Committed |= SHOWN(Source); }
NTSTATUS DxgkPresentApplyPendingModeChange(PDXGKRNL_ADAPTER a, D3DDDI_VIDEO_PRESENT_SOURCE_ID Source) 
{
    if (Source != 0)
        return STATUS_INVALID_DEVICE_STATE;
    Applied |= SHOWN(Source);
    InterlockedAnd(&a->ScanoutModeChangePending, ~(LONG)SHOWN(Source));
    return STATUS_SUCCESS;
}
NTSTATUS DxgkCollectAdapterDiagnosticInfo(PDXGKRNL_ADAPTER a, DXGK_DIAGNOSTICINFO_TYPE Reason) { return STATUS_SUCCESS; }
VOID DxgkPresentDropUnlitFrames(PDXGKRNL_ADAPTER a) { HOST_CHECK(a->MonitorsOff != 0 || a->ChildRelationsEnumerated != 0); }
BOOLEAN DxgkPresentLockScanouts(PDXGKRNL_ADAPTER a) { return FALSE; }
VOID DxgkpBeginSharedSurfaceMutationLocked(PDXGKRNL_ADAPTER a) { a->SharedSurfaceMutationDepth++; }
VOID DxgkpEndSharedSurfaceMutationLocked(PDXGKRNL_ADAPTER a) { a->SharedSurfaceMutationDepth--; }
VOID DxgkNotifyDesktopDisplaysAdded(VOID) { }
BOOLEAN DxgkpBootLogHoldsDisplay(VOID) { return TRUE; }
VOID DxgkPresentHideSource(PDXGKRNL_ADAPTER a, D3DDDI_VIDEO_PRESENT_SOURCE_ID Source) { }

/* Every source but the first has a primary of its own, whose driver handle tells source and size */
static struct _PICTURE { BOOLEAN Used; DXGKVMM_ALLOCATION Allocation; DXGKVMM_RESOURCE Resource; } Pictures[8];
static ULONG LivePictures, ScannedOut, BadPictures;
static BOOLEAN NoPictures;

#define PICTURE(Source, Width) ((HANDLE)(ULONG_PTR)((Source) << 16 | (Width)))

static NTSTATUS APIENTRY DriverStandardData(IN_CONST_HANDLE Context, INOUT_PDXGKARG_GETSTANDARDALLOCATIONDRIVERDATA Args)
{
    Args->AllocationPrivateDriverDataSize = sizeof(ULONG);
    Args->ResourcePrivateDriverDataSize = 0;
    if (Args->pAllocationPrivateDriverData != NULL)
        *(PULONG)Args->pAllocationPrivateDriverData = Args->pCreateSharedPrimarySurfaceData->Width;
    return NoPictures ? STATUS_INSUFFICIENT_RESOURCES : STATUS_SUCCESS;
}

NTSTATUS
DxgkVidMmCreateAllocation(PDXGKRNL_ADAPTER a, PDXGKRNL_DEVICE Device, DXGK_ALLOCATIONINFO *Info, CONST VOID *Private, UINT PrivateSize,
                          HANDLE Resource, DXGK_CREATEALLOCATIONFLAGS Flags, D3DDDI_VIDEO_PRESENT_SOURCE_ID Source,
                          HANDLE *Allocation, HANDLE *MiniportResource)
{
    ULONG i;

    for (i = 0; Pictures[i].Used; i++);
    RtlZeroMemory(&Pictures[i], sizeof(Pictures[i]));
    Pictures[i].Used = TRUE;
    Pictures[i].Allocation.Resident = TRUE;
    Pictures[i].Allocation.MiniportHandle = PICTURE(Source, *(PULONG)Info->pPrivateDriverData);
    Pictures[i].Resource.Adapter = a;
    Pictures[i].Resource.Handle = i + 1;
    LivePictures++;
    *Allocation = &Pictures[i];
    *MiniportResource = &Pictures[i].Resource;
    return STATUS_SUCCESS;
}

NTSTATUS DxgkVidMmReferenceAllocation(HANDLE Handle, PDXGKRNL_ADAPTER a, PDXGKRNL_DEVICE Device, PDXGKVMM_ALLOCATION *Allocation)
{
    HOST_CHECK(((struct _PICTURE *)Handle)->Used);
    *Allocation = &((struct _PICTURE *)Handle)->Allocation;
    return STATUS_SUCCESS;
}
VOID DxgkVidMmDereferenceAllocation(PDXGKVMM_ALLOCATION Allocation) { }
NTSTATUS DxgkVidMmAcquireDeviceResidencyReference(PDXGKVMM_ALLOCATION Allocation, PDXGKRNL_DEVICE Device) { return STATUS_SUCCESS; }
NTSTATUS DxgkVidMmEnsureAllocationApertureMapped(PDXGKVMM_ALLOCATION Allocation) { return STATUS_SUCCESS; }
VOID DxgkVidMmDereferenceResource(PDXGKVMM_RESOURCE Resource) { }
PDXGKVMM_RESOURCE
DxgkVidMmCreateResourceWrapper(PDXGKRNL_ADAPTER a, PDXGKRNL_DEVICE Device, HANDLE MiniportResource, D3DKMT_HANDLE Share, BOOLEAN Shared,
                               CONST VOID *Runtime, UINT RuntimeSize, CONST VOID *Private, UINT PrivateSize) { return MiniportResource; }
NTSTATUS DxgkVidMmAttachAllocationToResource(PDXGKVMM_RESOURCE Resource, PDXGKVMM_ALLOCATION Allocation) { return STATUS_SUCCESS; }
NTSTATUS DxgkVidMmReferenceResource(D3DKMT_HANDLE Handle, BOOLEAN Global, PDXGKRNL_DEVICE Device, PDXGKVMM_RESOURCE *Resource)
{
    HOST_CHECK(Pictures[Handle - 1].Used);
    *Resource = &Pictures[Handle - 1].Resource;
    return STATUS_SUCCESS;
}
NTSTATUS DxgkpVidMmDestroyResourceWrapper(PDXGKRNL_ADAPTER a, PDXGKVMM_RESOURCE Resource)
{
    HOST_CHECK(Pictures[Resource->Handle - 1].Used);
    Pictures[Resource->Handle - 1].Used = FALSE;
    LivePictures--;
    return STATUS_SUCCESS;
}
NTSTATUS
DxgkPresentScanOutSourcePrimary(PDXGKRNL_ADAPTER a, PDXGKVMM_ALLOCATION Allocation, D3DDDI_VIDEO_PRESENT_SOURCE_ID Source, ULONG Width, ULONG Height)
{
    HOST_CHECK(a->MonitorsOff == 0);
    HOST_CHECK(Allocation->MiniportHandle == PICTURE(Source, Width));
    ScannedOut |= SHOWN(Source);
    return STATUS_SUCCESS;
}

static ULONG
WidthOf(PDXGKP_VIDPN v, ULONG Source)
{
    return DxgkpSourceMode(v, Source) != 0 ? (ULONG)DxgkpPinnedScanoutSize(v, Source) : 0;
}

/* The order has a digit for each commit, the source it names plus 1 */
static NTSTATUS APIENTRY DriverCommit(IN_CONST_HANDLE Context, IN_CONST_PDXGKARG_COMMITVIDPN_CONST Args)
{
    ULONG Width;

    HOST_CHECK_MSG(Args->AffectedVidPnSourceId < SOURCES, "%s: a commit names source %d", Case, (INT)Args->AffectedVidPnSourceId);
    HOST_CHECK_MSG(Made == 0, "%s: a source is shown before the last commit", Case);
    if (Commits++ == 0)
        HiddenBefore = Hidden;
    Order = Order * 10 + Args->AffectedVidPnSourceId + 1;
    Width = WidthOf((PDXGKP_VIDPN)Args->hFunctionalVidPn, Args->AffectedVidPnSourceId);
    if (Args->AffectedVidPnSourceId != 0 &&
        Args->hPrimaryAllocation != (Width != 0 && !NoPictures ? PICTURE(Args->AffectedVidPnSourceId, Width) : NULL))
    {
        BadPictures |= SHOWN(Args->AffectedVidPnSourceId);
    }
    if (Args->AffectedVidPnSourceId == 0 && Width != 0 && (Adapter.SharedPrimaryWidth == Width || Adapter.SharedPrimaryWidth == 0) &&
        Args->hPrimaryAllocation != PICTURE(0, Width))
    {
        BadPictures |= SHOWN(0);
    }
    if (Reports != 0)
    {
        Reports--;
        InterlockedIncrement64(&Adapter.HotPlugGeneration);
    }
    if (Args->Flags.PathPowerTransition)
        Transitions |= SHOWN(Args->AffectedVidPnSourceId);
    HOST_CHECK(!Args->Flags.PathPoweredOff);
    if (Args->MonitorConnectivityChecks == D3DKMDT_MCC_IGNORE)
        Unchecked |= SHOWN(Args->AffectedVidPnSourceId);
    else
        HOST_CHECK(Args->MonitorConnectivityChecks == D3DKMDT_MCC_ENFORCE);
    return Commits == Fails ? STATUS_UNSUCCESSFUL : STATUS_SUCCESS;
}

static NTSTATUS APIENTRY DriverAddress(IN_CONST_HANDLE Context, IN_CONST_PDXGKARG_SETVIDPNSOURCEADDRESS Args) { return STATUS_SUCCESS; }

static NTSTATUS APIENTRY DriverVisibility(IN_CONST_HANDLE Context, IN_CONST_PDXGKARG_SETVIDPNSOURCEVISIBILITY Args)
{
    HOST_CHECK(Args->VidPnSourceId < SOURCES);
    if (Args->Visible)
        Made |= SHOWN(Args->VidPnSourceId);
    else
    {
        Hidden |= SHOWN(Args->VidPnSourceId);
        if (Commits != 0)
            HiddenLast |= SHOWN(Args->VidPnSourceId);
    }
    return STATUS_SUCCESS;
}

/* A path from source i to target i for each width that is not 0 */
static PDXGKP_VIDPN NewVidPn(const ULONG Widths[SOURCES])
{
    PDXGKP_VIDPN v = DxgkpAllocateVidPn(&Adapter, SOURCES);
    ULONG i;

    v->NumSources = v->NumTargets = SOURCES;
    for (i = 0; i < SOURCES; i++)
    {
        D3DKMDT_VIDPN_SOURCE_MODE *Source;
        D3DKMDT_VIDPN_TARGET_MODE *Target;

        v->SourceModeSets[i] = DxgkpAllocateSourceModeSet(v, i);
        v->TargetModeSets[i] = DxgkpAllocateTargetModeSet(v, i);
        v->MonitorModeSets[i] = DxgkpAllocateMonitorModeSet(v, i);
        if (Widths[i] == 0)
            continue;
        Source = &v->SourceModeSets[i]->Modes[0];
        RtlZeroMemory(Source, sizeof(*Source));
        Source->Type = D3DKMDT_RMT_GRAPHICS;
        Source->Format.Graphics.PrimSurfSize.cx = Source->Format.Graphics.VisibleRegionSize.cx = Widths[i];
        Source->Format.Graphics.PrimSurfSize.cy = Source->Format.Graphics.VisibleRegionSize.cy = 600;
        Source->Format.Graphics.PixelFormat = D3DDDIFMT_A8R8G8B8;
        v->SourceModeSets[i]->NumModes = v->SourceModeSets[i]->NextModeId = 1;
        v->SourceModeSets[i]->PinnedModeId = 0;
        Target = &v->TargetModeSets[i]->Modes[0];
        RtlZeroMemory(Target, sizeof(*Target));
        Target->VideoSignalInfo.ActiveSize = Target->VideoSignalInfo.TotalSize = Source->Format.Graphics.PrimSurfSize;
        Target->VideoSignalInfo.VSyncFreq.Numerator = 60;
        Target->VideoSignalInfo.VSyncFreq.Denominator = 1;
        Target->VideoSignalInfo.ScanLineOrdering = D3DDDI_VSSLO_PROGRESSIVE;
        Target->Preference = D3DKMDT_MP_PREFERRED;
        v->TargetModeSets[i]->NumModes = v->TargetModeSets[i]->NextModeId = 1;
        v->TargetModeSets[i]->PinnedModeId = 0;
        v->Paths[v->NumPaths].VidPnSourceId = i;
        v->Paths[v->NumPaths].VidPnTargetId = i;
        v->Paths[v->NumPaths].ContentTransformation.Scaling = D3DKMDT_VPPS_IDENTITY;
        v->Paths[v->NumPaths].ContentTransformation.Rotation = D3DKMDT_VPPR_IDENTITY;
        v->NumPaths++;
    }
    return v;
}

static VOID
Commit(PCSTR Name, ULONG First, ULONG Second, ULONG Third, ULONG Sources, ULONG Lit, ULONG Dark, ULONG Before)
{
    const ULONG Widths[SOURCES] = { First, Second, Third };
    DXGKP_DISPLAY_COMMIT_RESULT Result;
    PDXGKP_VIDPN VidPn = NewVidPn(Widths);
    NTSTATUS Status;

    Case = Name;
    BadPictures = ScannedOut = Transitions = HiddenLast = Commits = Order = Unchecked = HiddenBefore = Pending = Hidden = Made = Committed = Applied = 0;
    Status = DxgkpDisplayCommitVidPnCandidate(&Adapter, (D3DKMDT_HVIDPN)VidPn, &Result);
    HOST_CHECK_MSG(Status == (Fails ? STATUS_UNSUCCESSFUL : STATUS_SUCCESS), "%s: 0x%08X", Case, Status);
    HOST_CHECK_MSG(Order == Sources, "%s: the commits name the sources %u, expected %u", Case, Order, Sources);
    HOST_CHECK_MSG(HiddenBefore == Before, "%s: the sources 0x%X are hidden before the commit, expected 0x%X", Case, HiddenBefore, Before);
    HOST_CHECK_MSG((Made | Pending) == Lit, "%s: the sources 0x%X are shown, expected 0x%X", Case, Made | Pending, Lit);
    HOST_CHECK_MSG((Made & Pending) == 0 && (Made & ~SHOWN(0)) == 0, "%s: the sources 0x%X are shown without a picture", Case, Made);
    HOST_CHECK_MSG(Hidden == (Before | Dark), "%s: the sources 0x%X are hidden, expected 0x%X", Case, Hidden, Before | Dark);
    HOST_CHECK_MSG(Committed == Lit, "%s: the sources 0x%X get a new mode, expected 0x%X", Case, Committed, Lit);
    HOST_CHECK_MSG((Applied & ~Lit) == 0, "%s: the scanouts of 0x%X are programmed again", Case, Applied);
    HOST_CHECK_MSG(Fails || Unchecked == (Dark | (Lit & SHOWN(2))), "%s: the monitors of 0x%X are not checked, expected 0x%X", Case, Unchecked, Dark | (Lit & SHOWN(2)));
    HOST_CHECK_MSG(BadPictures == 0, "%s: the commits of 0x%X name no picture of their size", Case, BadPictures);
    if (NT_SUCCESS(Status))
        Adapter.VidPnCommitted = TRUE;
    DxgkVidPnDestroy((D3DKMDT_HVIDPN)VidPn);
}

/* The adapter keeps its modes while its monitors have no power, and the driver sees none of them */
static VOID
Power(PCSTR Name, BOOLEAN On, ULONG Sources, ULONG Expected)
{
    NTSTATUS Status;

    Case = Name;
    BadPictures = ScannedOut = Transitions = HiddenLast = Commits = Order = Unchecked = HiddenBefore = Pending = Hidden = Made = Committed = Applied = 0;
    Status = DxgkVidPnSetMonitorPower(&Adapter, On);
    HOST_CHECK_MSG(Status == Expected, "%s: 0x%08X", Case, Status);
    HOST_CHECK_MSG(Transitions == Sources, "%s: the sources 0x%X change their power, expected 0x%X", Case, Transitions, Sources);
    HOST_CHECK_MSG(Fails || Order == (Sources == 0 ? 0 : Sources == SHOWN(0) ? 1 : 12), "%s: the commits name the sources %u", Case, Order);
    HOST_CHECK_MSG(Unchecked == 0, "%s: the monitors of 0x%X are not checked", Case, Unchecked);
    HOST_CHECK_MSG((Made | Pending) == (On ? Sources : 0), "%s: the sources 0x%X are shown", Case, Made | Pending);
    HOST_CHECK_MSG(HiddenBefore == (On ? 0 : Sources), "%s: the sources 0x%X are hidden before the commits", Case, HiddenBefore);
    HOST_CHECK_MSG(HiddenLast == (On ? 0 : Sources), "%s: the sources 0x%X are hidden after the commits", Case, HiddenLast);
    HOST_CHECK_MSG(BadPictures == 0, "%s: the commits of 0x%X name no picture of their size", Case, BadPictures);
    HOST_CHECK_MSG(ScannedOut == (On ? Sources & ~SHOWN(0) : 0), "%s: the sources 0x%X get their picture", Case, ScannedOut);
    HOST_CHECK(Adapter.VidPnCommitted);
    HOST_CHECK(Adapter.CommitsPowerTransition == FALSE);
    HOST_CHECK((Adapter.MonitorsOff == 0) == (On != FALSE));
}

/* What a mode set does after its commit */
static VOID
Publish(ULONG First, ULONG Second)
{
    const ULONG Widths[SOURCES] = { First, Second, 0 };

    if (Adapter.VidPn != NULL)
        DxgkVidPnDestroy((D3DKMDT_HVIDPN)Adapter.VidPn);
    Adapter.VidPn = NewVidPn(Widths);
    DxgkpBeginSharedSurfaceMutationLocked(&Adapter);
    DxgkpSyncSourcePrimariesLocked(&Adapter);
    DxgkpEndSharedSurfaceMutationLocked(&Adapter);
}

/* A rebuild for the monitors that are connected; Late reports come in while the driver sets the modes */
static VOID
Rebuild(PCSTR Name, ULONG Late, ULONG Sources)
{
    LONG64 Before = Adapter.HotPlugGeneration;
    NTSTATUS Status;

    Case = Name;
    Reports = Late;
    BadPictures = ScannedOut = Transitions = HiddenLast = Commits = Order = Unchecked = HiddenBefore = Pending = Hidden = Made = Committed = Applied = 0;
    Status = DxgkpVidPnRebuildForHotPlugGeneration(&Adapter, Before, NULL);
    HOST_CHECK_MSG(Status == STATUS_SUCCESS, "%s: 0x%08X", Case, Status);
    HOST_CHECK_MSG(Order == Sources, "%s: the commits name the sources %u, expected %u", Case, Order, Sources);
    HOST_CHECK_MSG(BadPictures == 0, "%s: the commits of 0x%X name no picture of their size", Case, BadPictures);
    HOST_CHECK(Adapter.HotPlugGeneration == Before + Late - Reports);
    HOST_CHECK(Adapter.VidPnCommitted);
    HOST_CHECK_MSG(((PDXGKP_VIDPN)Adapter.VidPn)->NumPaths == 2, "%s: %u paths", Case, (ULONG)((PDXGKP_VIDPN)Adapter.VidPn)->NumPaths);
    Reports = 0;
}

/* The report of a second monitor comes in while the modes of both are set */
static VOID
Arrivals(VOID)
{
    const ULONG Widths[SOURCES] = { 800, 800, 0 };

    DxgkVidPnDestroy((D3DKMDT_HVIDPN)Adapter.VidPn);
    Adapter.VidPn = NewVidPn(Widths);
    ((PDXGKP_VIDPN)Adapter.VidPn)->NumPaths = 0;
    Adapter.VidPnCommitted = FALSE;
    Adapter.ChildRelationsEnumerated = 1;
    RtlZeroMemory(Adapter.CommittedSourceMode, sizeof(Adapter.CommittedSourceMode));
    Children[0].ConnectSequence = 1;
    Children[1].ConnectSequence = 2;
    Rebuild("both monitors arrive", 1, 12);
    Rebuild("a late report of what is lit already", 0, 0);
    Children[1].ConnectSequence = 3;
    Rebuild("the second monitor was away for a moment", 0, 2);
}

int main(void)
{
    static DXGKP_COMPOSITOR_SOURCE_OWNER Compositor;
    ULONG i;

    InitializeListHead(&Adapter.ChildListHead);
    KeInitializeSpinLock(&Adapter.ChildListLock);
    for (i = 0; i < SOURCES; i++)
    {
        Children[i].Present = TRUE;
        Children[i].Connected = i != 2;
        Children[i].Descriptor.ChildDeviceType = TypeVideoOutput;
        Children[i].Descriptor.ChildUid = i;
        InsertTailList(&Adapter.ChildListHead, &Children[i].ListEntry);
    }
    Adapter.MiniportContext = &Miniport;
    Adapter.NumberOfVideoPresentSources = SOURCES;
    Adapter.State = DxgkAdapterStateStarted;
    KeInitializeMutex(&Adapter.VidPnMutex, 0);
    KeInitializeMutex(&Adapter.SharedPrimaryMutex, 0);
    KeInitializeSpinLock(&Adapter.CommittedMultisampleLock);
    Adapter.SharedPrimaryMutex.OwnerThread = KeGetCurrentThread();
    Miniport.InitData.s.DxgkDdiGetStandardAllocationDriverData = DriverStandardData;
    Miniport.InitData.s.DxgkDdiCommitVidPn = DriverCommit;
    Miniport.InitData.s.DxgkDdiSetVidPnSourceVisibility = DriverVisibility;
    Miniport.InitData.s.DxgkDdiSetVidPnSourceAddress = DriverAddress;

    Commit("the first output", 800, 0, 0, 1, SHOWN(0), 0, 0);
    Commit("a second output", 800, 1024, 0, 2, SHOWN(1), 0, 0);
    Commit("a mode of the second output", 800, 640, 0, 2, SHOWN(1), 0, SHOWN(1));
    Commit("a mode of the first output", 640, 640, 0, 1, SHOWN(0), 0, SHOWN(0));
    Commit("modes of both outputs", 800, 800, 0, 12, SHOWN(0) | SHOWN(1), 0, SHOWN(0) | SHOWN(1));
    Commit("the same modes again", 800, 800, 0, 12, SHOWN(0) | SHOWN(1), 0, SHOWN(0) | SHOWN(1));
    Commit("the second output leaves", 800, 0, 0, 2, 0, SHOWN(1), SHOWN(1));
    Commit("the same mode again", 800, 0, 0, 1, SHOWN(0), 0, SHOWN(0));
    Commit("two outputs at once", 800, 800, 800, 23, SHOWN(1) | SHOWN(2), 0, 0);
    Commit("one leaves as others change", 640, 640, 0, 312, SHOWN(0) | SHOWN(1), SHOWN(2), SHOWN(0) | SHOWN(1) | SHOWN(2));
    Commit("the first output leaves", 0, 640, 0, 1, 0, SHOWN(0), SHOWN(0));
    Commit("one output for another", 640, 0, 0, 21, SHOWN(0), SHOWN(1), SHOWN(1));

    Fails = 1;
    Commit("a refused mode", 800, 0, 0, 1, 0, 0, SHOWN(0));
    Fails = 0;
    Commit("the mode before after a refused one", 640, 0, 0, 1, SHOWN(0), 0, SHOWN(0));
    Commit("a second output is back", 640, 800, 0, 2, SHOWN(1), 0, 0);
    Fails = 2;
    Commit("the second of two modes is refused", 800, 640, 0, 12, 0, 0, SHOWN(0) | SHOWN(1));
    Fails = 0;
    Commit("the modes before after a refused one", 640, 800, 0, 12, SHOWN(0) | SHOWN(1), 0, SHOWN(0) | SHOWN(1));
    DxgkDisplayMarkLinksLost(&Adapter);
    Commit("an output leaves during a reset", 640, 0, 0, 21, SHOWN(0), SHOWN(1), SHOWN(0) | SHOWN(1));

    Commit("two outputs before the monitors lose their power", 640, 800, 0, 2, SHOWN(1), 0, 0);
    Publish(640, 800);
    Power("the monitors are on already", TRUE, 0, STATUS_SUCCESS);
    Power("the monitors lose their power", FALSE, SHOWN(0) | SHOWN(1), STATUS_SUCCESS);
    Power("the monitors are off already", FALSE, 0, STATUS_SUCCESS);
    Commit("a mode while the monitors are off", 800, 800, 0, 0, 0, 0, 0);
    Commit("an output leaves while the monitors are off", 800, 0, 0, 0, 0, 0, 0);
    Commit("the last output leaves while the monitors are off", 0, 0, 0, 0, 0, 0, 0);
    Power("the monitors have power again", TRUE, SHOWN(0) | SHOWN(1), STATUS_SUCCESS);
    Commit("the mode after that", 800, 800, 0, 1, SHOWN(0), 0, SHOWN(0));
    Publish(800, 800);
    Power("the monitors lose their power again", FALSE, SHOWN(0) | SHOWN(1), STATUS_SUCCESS);
    Publish(800, 0);
    Power("one output is left", TRUE, SHOWN(0), STATUS_SUCCESS);
    Fails = 1;
    Power("a driver refuses to give up its path", FALSE, SHOWN(0), STATUS_UNSUCCESSFUL);
    Fails = 0;
    Power("the output is back after that", TRUE, SHOWN(0), STATUS_SUCCESS);

    /* A frame of the compositor may need a vertical blank that never comes, so the source shows its primary first */
    Compositor.Generation = 1;
    InsertTailList(&g_CompositorSourceOwnerList, &Compositor.Entry);
    HOST_CHECK(DxgkVidPnGetCompositorGeneration(&Adapter, 0) == 1);
    Commit("a mode of an output the compositor owns", 640, 0, 0, 1, SHOWN(0), 0, SHOWN(0));
    HOST_CHECK_MSG(Applied == SHOWN(0), "%s: the source waits for a frame", Case);
    Publish(640, 0);
    Power("the compositor's output loses its power", FALSE, SHOWN(0), STATUS_SUCCESS);
    Power("the compositor's output has power again", TRUE, SHOWN(0), STATUS_SUCCESS);
    HOST_CHECK_MSG(Applied == SHOWN(0), "%s: the source waits for a frame", Case);
    RemoveEntryList(&Compositor.Entry);
    Commit("the mode before that", 800, 0, 0, 1, SHOWN(0), 0, SHOWN(0));
    Publish(800, 0);

    NoPictures = TRUE;
    Commit("a second output without memory for its picture", 800, 1024, 0, 2, SHOWN(1), 0, 0);
    NoPictures = FALSE;
    Arrivals();
    DxgkpBeginSharedSurfaceMutationLocked(&Adapter);
    DxgkpDestroySourcePrimariesLocked(&Adapter);
    DxgkpDestroySharedPrimaryAllocationLocked(&Adapter);
    DxgkpEndSharedSurfaceMutationLocked(&Adapter);
    HOST_CHECK_MSG(LivePictures == 0, "%u pictures are left", LivePictures);
    return HOST_CHECK_DONE();
}
