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

/* What flips of the game and the compositor, and the query for an exclusive owner, return */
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

int main(void)
{
    PDXGKP_SOURCE_OWNER_ADAPTER_STATE State;
    NTSTATUS Status;

    Adapter.AdapterLuid.LowPart = 5;
    Adapter.State = DxgkAdapterStateStarted;
    Adapter.NumberOfVideoPresentSources = 2;
    Adapter.VidPnCommitted = TRUE;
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
    return HOST_CHECK_DONE();
}
