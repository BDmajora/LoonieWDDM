/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     A source that the compositor lends to a window's device and takes back
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "drivers/directx/dxgkrnl/vidpn.c"
#include <hostrt.h>

#define CLAIM 7

static DXGKRNL_ADAPTER Adapter;
static DXGKRNL_DEVICE Game, Rival;
static DXGKP_COMPOSITOR_SOURCE_OWNER Compositor;
static ULONG Somebody;
static LONG DeviceReferences;
static PCSTR Case;

NTSTATUS DxgkReferenceOwnedDeviceByHandle(D3DKMT_HANDLE Handle, PEPROCESS Process, PDXGKRNL_ADAPTER *OutAdapter, PDXGKRNL_DEVICE *Device)
{
    if (Handle != Game.Handle && Handle != Rival.Handle)
        return STATUS_INVALID_HANDLE;
    *OutAdapter = &Adapter;
    *Device = Handle == Game.Handle ? &Game : &Rival;
    DeviceReferences++;
    return STATUS_SUCCESS;
}

VOID DxgkDereferenceDevice(PDXGKRNL_DEVICE Device) { DeviceReferences--; }
BOOLEAN DxgkReferenceDevice(PDXGKRNL_DEVICE Device) { DeviceReferences++; return TRUE; }

NTSTATUS DxgkReferenceAdapterByHandle(D3DKMT_HANDLE Handle, PEPROCESS Process, PDXGKRNL_ADAPTER *OutAdapter)
{
    *OutAdapter = &Adapter;
    return STATUS_SUCCESS;
}

static BOOLEAN Hdr;
BOOLEAN DxgkAdvancedColorSourceActive(PDXGKRNL_ADAPTER a, D3DDDI_VIDEO_PRESENT_SOURCE_ID s) { HOST_CHECK(a == &Adapter && s < 2); return Hdr; }
VOID DxgkDereferenceAdapter(PDXGKRNL_ADAPTER a) { HOST_CHECK(a == &Adapter); }

NTSTATUS NTAPI
KeWaitForSingleObject(PVOID Object, KWAIT_REASON Reason, KPROCESSOR_MODE Mode, BOOLEAN Alertable, PLARGE_INTEGER Timeout)
{
    return STATUS_SUCCESS;
}

LONG NTAPI KeReleaseMutex(PRKMUTEX Mutex, BOOLEAN Wait) { return 0; }

NTSTATUS DxgkpCaptureUserBuffer(CONST VOID *Source, SIZE_T Length, KPROCESSOR_MODE Mode, ULONG Tag, PVOID *Captured)
{
    *Captured = malloc(Length);
    memcpy(*Captured, Source, Length);
    return STATUS_SUCCESS;
}

static NTSTATUS Lend(D3DKMT_HANDLE Device, ULONG Source, ULONGLONG Claim)
{
    RXGK_LENDSOURCE_PACKET Packet = {sizeof(Packet), RXGK_WDDM_PACKET_VERSION_1};

    Packet.Action = Device != 0 ? RXGK_LENDSOURCE_LEND : RXGK_LENDSOURCE_TAKE_BACK;
    Packet.VidPnSourceId = Source;
    Packet.AdapterLuidLowPart = Adapter.AdapterLuid.LowPart;
    Packet.AdapterLuidHighPart = Adapter.AdapterLuid.HighPart;
    Packet.Generation = Claim;
    Packet.Device = Device;
    return DxgkpLendSource(&Packet);
}

static NTSTATUS Take(ULONGLONG Claim)
{
    RXGK_LENDSOURCE_PACKET Packet = {sizeof(Packet), RXGK_WDDM_PACKET_VERSION_1, RXGK_LENDSOURCE_TAKE, 0,
                                     Adapter.AdapterLuid.LowPart, Adapter.AdapterLuid.HighPart, Claim, 0};

    return DxgkpTakeSource(&Packet);
}

static ULONG GammaChanges;
VOID DxgkGammaOwnersChanged(PDXGKRNL_ADAPTER a, ULONG Sources) { HOST_CHECK(a == &Adapter); GammaChanges |= Sources; }
BOOLEAN DxgkPresentLockScanouts(PDXGKRNL_ADAPTER a) { return FALSE; }
VOID DxgkDisplayQueueRepaint(PDXGKRNL_ADAPTER a) { }

static NTSTATUS ShowGamma(D3DKMT_HANDLE Device, ULONGLONG Claim)
{
    RXGK_LENDSOURCE_PACKET Packet = {sizeof(Packet), RXGK_WDDM_PACKET_VERSION_1, RXGK_LENDSOURCE_SHOW_GAMMA, 0,
                                     Adapter.AdapterLuid.LowPart, Adapter.AdapterLuid.HighPart, Claim, Device};

    return DxgkpLendSource(&Packet);
}

static NTSTATUS Flip(PDXGKRNL_DEVICE Device)
{
    BOOLEAN Program;
    NTSTATUS Status = Device == NULL ? DxgkVidPnAcquireScanoutLease(&Adapter, &Rival, 0, 1, CLAIM, &Program) :
                                       DxgkVidPnAcquireScanoutLease(&Adapter, Device, 0, 2, 0, &Program);

    HOST_CHECK_MSG(Program == (Status == STATUS_SUCCESS), "%s: programs %d with 0x%08X", Case, Program, Status);
    if (Program)
        DxgkVidPnReleaseScanoutLease();
    return Status;
}

static VOID Check(PCSTR Name, NTSTATUS GameFlip, NTSTATUS CompositorFlip, NTSTATUS CompositorSees, NTSTATUS OthersSee, BOOLEAN Exclusive)
{
    D3DKMT_CHECKVIDPNEXCLUSIVEOWNERSHIP Query = {1, 0};
    PEPROCESS Process = Compositor.Process;
    NTSTATUS Status;

    Case = Name;
    Status = Flip(&Game);
    HOST_CHECK_MSG(Status == GameFlip, "%s: a flip of the game returned 0x%08X", Name, Status);
    Status = Flip(NULL);
    HOST_CHECK_MSG(Status == CompositorFlip, "%s: a flip of the compositor returned 0x%08X", Name, Status);
    Compositor.Process = PsGetCurrentProcess();
    Status = DxgkCheckVidPnExclusiveOwnership(&Query);
    HOST_CHECK_MSG(Status == CompositorSees, "%s: the compositor sees 0x%08X", Name, Status);
    Compositor.Process = (PEPROCESS)&Somebody;
    Status = DxgkCheckVidPnExclusiveOwnership(&Query);
    HOST_CHECK_MSG(Status == OthersSee, "%s: others see 0x%08X", Name, Status);
    Compositor.Process = Process;
    HOST_CHECK_MSG(DxgkVidPnSourceExclusivelyOwned(NULL, D3DDDI_ID_ALL) == Exclusive, "%s: exclusively owned is %d", Name, !Exclusive);
    HOST_CHECK_MSG((DxgkVidPnQuerySourceOwner(&Adapter, 0, NULL) != NULL) == Exclusive, "%s: the owner's gamma", Name);
    HOST_CHECK_MSG(DeviceReferences == 0, "%s: %d device references", Name, DeviceReferences);
}

#define FREE(Name) Check(Name, STATUS_GRAPHICS_NOT_EXCLUSIVE_MODE_OWNER, STATUS_SUCCESS, STATUS_SUCCESS, STATUS_SUCCESS, FALSE)
#define LENT(Name) Check(Name, STATUS_SUCCESS, STATUS_GRAPHICS_PRESENT_OCCLUDED, STATUS_GRAPHICS_PRESENT_OCCLUDED, STATUS_SUCCESS, FALSE)

static NTSTATUS Apply(PDXGKRNL_DEVICE Device, D3DKMT_VIDPNSOURCEOWNER_TYPE Type)
{
    PDXGKP_SOURCE_OWNER_ADAPTER_STATE State = DxgkpFindSourceOwnerAdapterLocked(&Adapter);

    return DxgkpApplySourceOwnerOperation(State->Owners, Device, 0, Type, 0);
}

static NTSTATUS Own(PDXGKRNL_DEVICE Device, D3DKMT_VIDPNSOURCEOWNER_TYPE Type)
{
    D3DDDI_VIDEO_PRESENT_SOURCE_ID Source = 0;
    D3DKMT_SETVIDPNSOURCEOWNER Args = {Device->Handle, &Type, &Source, 1};

    return DxgkSetVidPnSourceOwner(&Args);
}

#define SHARED      D3DKMT_VIDPNSOURCEOWNER_SHARED
#define EXCLUSIVE   D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVE
#define EMULATED    D3DKMT_VIDPNSOURCEOWNER_EMULATED
#define UNOWNED     D3DKMT_VIDPNSOURCEOWNER_UNOWNED
#define IN_USE      STATUS_GRAPHICS_VIDPN_SOURCE_IN_USE
#define INVALID     STATUS_INVALID_PARAMETER

/* What Windows 11 answers while the compositor shows the source; the last column is A asking after B gave back */
static const struct
{
    D3DKMT_VIDPNSOURCEOWNER_TYPE First, Second;
    BOOLEAN Other;
    NTSTATUS FirstStatus, SecondStatus, Last;
} Composed[] =
{
    { SHARED, SHARED, FALSE, IN_USE, IN_USE, 0 },
    { SHARED, SHARED, TRUE, IN_USE, IN_USE, 0 },
    { SHARED, EXCLUSIVE, FALSE, IN_USE, 0, 0 },
    { SHARED, EXCLUSIVE, TRUE, IN_USE, 0, 0 },
    { SHARED, EMULATED, FALSE, IN_USE, 0, INVALID },
    { SHARED, EMULATED, TRUE, IN_USE, 0, 0 },
    { EXCLUSIVE, SHARED, FALSE, 0, INVALID, 0 },
    { EXCLUSIVE, SHARED, TRUE, 0, IN_USE, 0 },
    { EXCLUSIVE, EXCLUSIVE, FALSE, 0, 0, 0 },
    { EXCLUSIVE, EXCLUSIVE, TRUE, 0, IN_USE, 0 },
    { EXCLUSIVE, EMULATED, FALSE, 0, INVALID, 0 },
    { EXCLUSIVE, EMULATED, TRUE, 0, IN_USE, 0 },
    { EMULATED, SHARED, FALSE, 0, IN_USE, INVALID },
    { EMULATED, SHARED, TRUE, 0, IN_USE, INVALID },
    { EMULATED, EXCLUSIVE, FALSE, 0, INVALID, INVALID },
    { EMULATED, EXCLUSIVE, TRUE, 0, IN_USE, INVALID },
    { EMULATED, EMULATED, FALSE, 0, 0, INVALID },
    { EMULATED, EMULATED, TRUE, 0, IN_USE, INVALID },
};

static VOID TestComposedOwners(VOID)
{
    NTSTATUS First, Second, Last;
    ULONG i;

    for (i = 0; i < RTL_NUMBER_OF(Composed); i++)
    {
        First = Own(&Game, Composed[i].First);
        Second = Own(Composed[i].Other ? &Rival : &Game, Composed[i].Second);
        HOST_CHECK(Own(&Rival, UNOWNED) == STATUS_SUCCESS);
        Last = Own(&Game, EXCLUSIVE);
        HOST_CHECK_MSG(First == Composed[i].FirstStatus && Second == Composed[i].SecondStatus && Last == Composed[i].Last,
                       "A as %d, %s as %d: 0x%08X, 0x%08X, A 0x%08X; expected 0x%08X, 0x%08X, A 0x%08X", Composed[i].First,
                       Composed[i].Other ? "B" : "A", Composed[i].Second, First, Second, Last, Composed[i].FirstStatus,
                       Composed[i].SecondStatus, Composed[i].Last);
        DxgkVidPnCleanupDeviceOwners(&Game);
        DxgkVidPnCleanupDeviceOwners(&Rival);
        HOST_CHECK(IsListEmpty(&g_SourceOwnerAdapterList));
    }
}

int main(void)
{
    PDXGKP_SOURCE_OWNER_ADAPTER_STATE State;
    NTSTATUS Status;

    Adapter.AdapterLuid.LowPart = 5;
    Adapter.State = DxgkAdapterStateStarted;
    Adapter.NumberOfVideoPresentSources = 2;
    Adapter.VidPnCommitted = TRUE;
    Adapter.ClientVidPnSet = TRUE;
    Adapter.VidPn = calloc(1, sizeof(DXGKP_VIDPN));
    Game.Adapter = Rival.Adapter = &Adapter;
    Game.Handle = 1;
    Rival.Handle = 2;
    Game.ExecutionState = Rival.ExecutionState = D3DKMT_DEVICEEXECUTION_ACTIVE;
    Rival.OwnerProcess = (PEPROCESS)&Somebody;
    DxgkpEnsureSourceOwnerMutex();
    Compositor.AdapterLuid = Adapter.AdapterLuid;
    Compositor.Process = (PEPROCESS)&Somebody;
    Compositor.Window = 1;
    Compositor.Generation = CLAIM;
    InsertTailList(&g_CompositorSourceOwnerList, &Compositor.Entry);

    FREE("before the loan");
    HOST_CHECK(Lend(1, 0, CLAIM + 1) == STATUS_NOT_FOUND);
    HOST_CHECK(Lend(1, 1, CLAIM) == STATUS_NOT_FOUND);
    HOST_CHECK(Lend(1, 2, CLAIM) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Lend(3, 0, CLAIM) == STATUS_INVALID_HANDLE);
    HOST_CHECK(Lend(0, 0, CLAIM) == STATUS_NOT_FOUND);
    FREE("after refused loans");

    Hdr = TRUE;
    HOST_CHECK(Lend(1, 0, CLAIM) == STATUS_NOT_SUPPORTED);
    Hdr = FALSE;
    HOST_CHECK(Lend(1, 0, CLAIM) == STATUS_SUCCESS);
    LENT("lent");
    HOST_CHECK(Lend(1, 0, CLAIM) == STATUS_SUCCESS);
    LENT("lent again");
    HOST_CHECK(Lend(0, 0, CLAIM + 1) == STATUS_NOT_FOUND);
    LENT("another claim takes it back");
    Hdr = TRUE;
    HOST_CHECK(Lend(0, 0, CLAIM) == STATUS_SUCCESS);
    Hdr = FALSE;
    FREE("taken back");
    HOST_CHECK(IsListEmpty(&g_SourceOwnerAdapterList));

    HOST_CHECK(Lend(1, 0, CLAIM) == STATUS_SUCCESS);
    ExAcquireFastMutex(&g_SourceOwnerMutex);
    Status = Apply(&Rival, D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVE);
    State = DxgkpFindSourceOwnerAdapterLocked(&Adapter);
    HOST_CHECK_MSG(Status == STATUS_SUCCESS, "an application cannot take a lent source: 0x%08X", Status);
    HOST_CHECK(State->Owners[0].OwnerDevice == &Rival && !State->Owners[0].Lent && State->Owners[0].NeedsMode);
    ExReleaseFastMutex(&g_SourceOwnerMutex);
    HOST_CHECK(Lend(0, 0, CLAIM) == STATUS_NOT_FOUND);
    HOST_CHECK(Lend(1, 0, CLAIM) == STATUS_GRAPHICS_VIDPN_SOURCE_IN_USE);
    HOST_CHECK(DxgkVidPnSourceExclusivelyOwned(NULL, D3DDDI_ID_ALL));
    ExAcquireFastMutex(&g_SourceOwnerMutex);
    HOST_CHECK(Apply(&Rival, D3DKMT_VIDPNSOURCEOWNER_UNOWNED) == STATUS_SUCCESS);
    ExReleaseFastMutex(&g_SourceOwnerMutex);

    HOST_CHECK(Lend(1, 0, CLAIM) == STATUS_SUCCESS);
    ExAcquireFastMutex(&g_SourceOwnerMutex);
    HOST_CHECK(Apply(&Game, D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVE) == STATUS_SUCCESS);
    State = DxgkpFindSourceOwnerAdapterLocked(&Adapter);
    HOST_CHECK_MSG(State->Owners[0].OwnerDevice == &Game && !State->Owners[0].Lent && State->Owners[0].NeedsMode,
                   "the borrower itself becomes an exclusive owner that needs a mode");
    HOST_CHECK(Apply(&Game, D3DKMT_VIDPNSOURCEOWNER_UNOWNED) == STATUS_SUCCESS);
    ExReleaseFastMutex(&g_SourceOwnerMutex);
    FREE("after full screen");

    HOST_CHECK(ShowGamma(1, CLAIM + 1) == STATUS_NOT_FOUND);
    HOST_CHECK(GammaChanges == 0 && DxgkVidPnQueryGammaDevice(&Adapter, 0) == NULL);
    Hdr = TRUE;
    HOST_CHECK_MSG(ShowGamma(1, CLAIM) == STATUS_SUCCESS, "HDR refuses the gamma of a composed game");
    Hdr = FALSE;
    HOST_CHECK(GammaChanges == 1 && DxgkVidPnQueryGammaDevice(&Adapter, 0) == &Game);
    FREE("a composed game with a gamma");
    HOST_CHECK(Lend(1, 0, CLAIM) == STATUS_SUCCESS);
    HOST_CHECK(Lend(0, 0, CLAIM) == STATUS_SUCCESS);
    HOST_CHECK_MSG(DxgkVidPnQueryGammaDevice(&Adapter, 0) == &Game, "the end of a loan takes the gamma away");
    HOST_CHECK(ShowGamma(2, CLAIM) == STATUS_SUCCESS);
    HOST_CHECK(DxgkVidPnQueryGammaDevice(&Adapter, 0) == &Rival);
    GammaChanges = 0;
    DxgkVidPnCleanupDeviceOwners(&Game);
    HOST_CHECK_MSG(DxgkVidPnQueryGammaDevice(&Adapter, 0) == &Rival, "a game that went away takes the gamma of the next one with it");
    DxgkVidPnCleanupDeviceOwners(&Rival);
    HOST_CHECK(GammaChanges == 1 && DxgkVidPnQueryGammaDevice(&Adapter, 0) == NULL);
    HOST_CHECK(IsListEmpty(&g_SourceOwnerAdapterList));

    HOST_CHECK_MSG((Status = Own(&Game, D3DKMT_VIDPNSOURCEOWNER_SHARED)) == STATUS_GRAPHICS_VIDPN_SOURCE_IN_USE,
                   "sharing the compositor's source returned 0x%08X", Status);
    HOST_CHECK(IsListEmpty(&g_SourceOwnerAdapterList));
    HOST_CHECK(Lend(1, 0, CLAIM) == STATUS_SUCCESS);
    HOST_CHECK(Own(&Game, D3DKMT_VIDPNSOURCEOWNER_SHARED) == STATUS_GRAPHICS_VIDPN_SOURCE_IN_USE);
    LENT("a refused owner");
    HOST_CHECK(Lend(0, 0, CLAIM) == STATUS_SUCCESS);
    HOST_CHECK(Own(&Game, D3DKMT_VIDPNSOURCEOWNER_EMULATED) == STATUS_SUCCESS);
    HOST_CHECK(Own(&Game, D3DKMT_VIDPNSOURCEOWNER_SHARED) == STATUS_GRAPHICS_VIDPN_SOURCE_IN_USE);
    HOST_CHECK(Own(&Game, D3DKMT_VIDPNSOURCEOWNER_UNOWNED) == STATUS_SUCCESS);
    HOST_CHECK(Own(&Game, D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVE) == STATUS_SUCCESS);
    HOST_CHECK(Own(&Game, D3DKMT_VIDPNSOURCEOWNER_SHARED) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Own(&Game, D3DKMT_VIDPNSOURCEOWNER_UNOWNED) == STATUS_SUCCESS);
    HOST_CHECK(Take(CLAIM) == STATUS_NOT_FOUND);
    HOST_CHECK(Lend(1, 0, CLAIM) == STATUS_SUCCESS);
    HOST_CHECK_MSG(Take(CLAIM) == STATUS_NOT_FOUND, "a loan ends by taking it back");
    LENT("a loan that nobody took");
    HOST_CHECK(Lend(0, 0, CLAIM) == STATUS_SUCCESS);
    HOST_CHECK(Own(&Game, D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVE) == STATUS_SUCCESS);
    HOST_CHECK(Take(CLAIM + 1) == STATUS_NOT_FOUND);
    HOST_CHECK(DxgkVidPnSourceExclusivelyOwned(NULL, D3DDDI_ID_ALL));
    GammaChanges = 0;
    HOST_CHECK_MSG(Take(CLAIM) == STATUS_SUCCESS, "a full-screen game keeps the display of another desktop");
    HOST_CHECK(GammaChanges == 1);
    FREE("a source taken from a game");
    HOST_CHECK(IsListEmpty(&g_SourceOwnerAdapterList));
    HOST_CHECK(Take(CLAIM) == STATUS_NOT_FOUND);
    TestComposedOwners();
    RemoveEntryList(&Compositor.Entry);
    HOST_CHECK_MSG(Own(&Game, D3DKMT_VIDPNSOURCEOWNER_SHARED) == STATUS_SUCCESS, "a source without the compositor can't be shared");
    HOST_CHECK(Own(&Game, D3DKMT_VIDPNSOURCEOWNER_UNOWNED) == STATUS_SUCCESS);
    return HOST_CHECK_DONE();
}
