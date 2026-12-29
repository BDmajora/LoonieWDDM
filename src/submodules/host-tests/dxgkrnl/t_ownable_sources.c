/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Which sources a device can own, and which owners make way for another
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "drivers/directx/dxgkrnl/vidpn.c"
#include <hostrt.h>

#define SOURCES 2

static DXGKRNL_ADAPTER Adapter;
static DXGKRNL_DEVICE Device;
static BOOLEAN Removed;
static LONG DeviceReferences, Captures;

NTSTATUS DxgkReferenceOwnedDeviceByHandle(D3DKMT_HANDLE Handle, PEPROCESS Process, PDXGKRNL_ADAPTER *a, PDXGKRNL_DEVICE *d)
{
    *a = NULL;
    *d = NULL;
    if (Removed)
        return STATUS_DEVICE_REMOVED;
    *a = &Adapter;
    *d = &Device;
    DeviceReferences++;
    return STATUS_SUCCESS;
}

VOID DxgkDisplayQueueRepaint(PDXGKRNL_ADAPTER a) { }
VOID DxgkGammaOwnersChanged(PDXGKRNL_ADAPTER a, ULONG Sources) { }
VOID DxgkDereferenceDevice(PDXGKRNL_DEVICE d) { DeviceReferences--; }

NTSTATUS DxgkpCaptureUserBuffer(CONST VOID *Source, SIZE_T Length, KPROCESSOR_MODE Mode, ULONG Tag, PVOID *Captured)
{
    *Captured = ExAllocatePoolWithTag(PagedPool, Length, Tag);
    RtlCopyMemory(*Captured, Source, Length);
    Captures++;
    return STATUS_SUCCESS;
}

BOOLEAN DxgkPresentLockScanouts(PDXGKRNL_ADAPTER a) { return FALSE; }

NTSTATUS NTAPI
KeWaitForSingleObject(PVOID Object, KWAIT_REASON WaitReason, KPROCESSOR_MODE WaitMode, BOOLEAN Alertable, PLARGE_INTEGER Timeout)
{
    HOST_CHECK_MSG(g_SourceOwnerMutex.Owner == NULL, "the VidPN mutex is taken under the owner mutex");
    return STATUS_SUCCESS;
}

LONG NTAPI KeReleaseMutex(PRKMUTEX Mutex, BOOLEAN Wait) { return 0; }

static NTSTATUS Own(ULONG Source, D3DKMT_VIDPNSOURCEOWNER_TYPE Type)
{
    D3DDDI_VIDEO_PRESENT_SOURCE_ID Id = Source;
    D3DKMT_SETVIDPNSOURCEOWNER Args = { 1, &Type, &Id, 1 };

    return DxgkSetVidPnSourceOwner(&Args);
}

static VOID Expect(PCSTR Case, ULONG Source, D3DKMT_VIDPNSOURCEOWNER_TYPE Type, NTSTATUS Expected)
{
    NTSTATUS Status = Own(Source, Type);

    HOST_CHECK_MSG(Status == Expected, "%s: source %u as type %d returned 0x%08X, expected 0x%08X", Case, Source, Type, Status, Expected);
    HOST_CHECK(DeviceReferences == 0);
    if (!Removed && Source < SOURCES)
        HOST_CHECK(Own(Source, D3DKMT_VIDPNSOURCEOWNER_UNOWNED) == STATUS_SUCCESS);
}

#define SHARED      D3DKMT_VIDPNSOURCEOWNER_SHARED
#define EXCLUSIVE   D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVE
#define EMULATED    D3DKMT_VIDPNSOURCEOWNER_EMULATED
#define UNOWNED     D3DKMT_VIDPNSOURCEOWNER_UNOWNED
#define IN_USE      STATUS_GRAPHICS_VIDPN_SOURCE_IN_USE
#define INVALID     STATUS_INVALID_PARAMETER

/* Two devices, A and B, as Windows 11 answers them. A owns the source first, then A or B asks, then B asks for
 * exclusive ownership and gives back once, then A asks for exclusive ownership. */
static const struct
{
    D3DKMT_VIDPNSOURCEOWNER_TYPE First, Second;
    BOOLEAN Other;
    NTSTATUS SecondStatus, Stranger, Last;
} Sequences[] =
{
    { SHARED, SHARED, FALSE, 0, 0, 0 },
    { SHARED, SHARED, TRUE, IN_USE, 0, 0 },
    { SHARED, EXCLUSIVE, FALSE, INVALID, 0, 0 },
    { SHARED, EXCLUSIVE, TRUE, 0, 0, 0 },
    { SHARED, EMULATED, FALSE, INVALID, 0, 0 },
    { SHARED, EMULATED, TRUE, 0, INVALID, INVALID },
    { EXCLUSIVE, SHARED, FALSE, INVALID, IN_USE, 0 },
    { EXCLUSIVE, SHARED, TRUE, IN_USE, IN_USE, 0 },
    { EXCLUSIVE, EXCLUSIVE, FALSE, 0, IN_USE, 0 },
    { EXCLUSIVE, EXCLUSIVE, TRUE, IN_USE, IN_USE, 0 },
    { EXCLUSIVE, EMULATED, FALSE, INVALID, IN_USE, 0 },
    { EXCLUSIVE, EMULATED, TRUE, IN_USE, IN_USE, 0 },
    { EMULATED, SHARED, FALSE, 0, IN_USE, INVALID },
    { EMULATED, SHARED, TRUE, 0, INVALID, 0 },
    { EMULATED, EXCLUSIVE, FALSE, 0, IN_USE, 0 },
    { EMULATED, EXCLUSIVE, TRUE, 0, 0, 0 },
    { EMULATED, EMULATED, FALSE, 0, 0, 0 },
    { EMULATED, EMULATED, TRUE, 0, 0, IN_USE },
};

static VOID TestSequences(VOID)
{
    static DXGKRNL_DEVICE A, B;
    NTSTATUS First, Second, Stranger, Last;
    ULONG i;

    for (i = 0; i < RTL_NUMBER_OF(Sequences); i++)
    {
        DXGKP_VIDPN_SOURCE_OWNER Owners[DXGKP_MAX_SOURCES] = { 0 };

        First = DxgkpApplySourceOwnerOperation(Owners, &A, 0, Sequences[i].First, 0);
        Second = DxgkpApplySourceOwnerOperation(Owners, Sequences[i].Other ? &B : &A, 0, Sequences[i].Second, 0);
        Stranger = DxgkpApplySourceOwnerOperation(Owners, &B, 0, EXCLUSIVE, 0);
        HOST_CHECK(DxgkpApplySourceOwnerOperation(Owners, &B, 0, UNOWNED, 0) == STATUS_SUCCESS);
        Last = DxgkpApplySourceOwnerOperation(Owners, &A, 0, EXCLUSIVE, 0);
        HOST_CHECK_MSG(First == STATUS_SUCCESS && Second == Sequences[i].SecondStatus && Stranger == Sequences[i].Stranger &&
                       Last == Sequences[i].Last,
                       "A as %d, %s as %d: 0x%08X, 0x%08X, B 0x%08X, A 0x%08X; expected 0, 0x%08X, B 0x%08X, A 0x%08X",
                       Sequences[i].First, Sequences[i].Other ? "B" : "A", Sequences[i].Second, First, Second, Stranger, Last,
                       Sequences[i].SecondStatus, Sequences[i].Stranger, Sequences[i].Last);
    }
}

int main(void)
{
    PDXGKP_VIDPN VidPn;

    TestSequences();
    Adapter.NumberOfVideoPresentSources = SOURCES;
    Adapter.State = DxgkAdapterStateStarted;
    Device.Adapter = &Adapter;
    Device.ExecutionState = D3DKMT_DEVICEEXECUTION_ACTIVE;
    VidPn = DxgkpAllocateVidPn(&Adapter, SOURCES);
    VidPn->NumSources = VidPn->NumTargets = SOURCES;
    Adapter.VidPn = VidPn;
    Adapter.HeadlessDesktop = TRUE;

    Expect("no monitor yet", 0, D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVE, STATUS_GRAPHICS_CLIENTVIDPN_NOT_SET);
    Expect("no monitor yet", 0, D3DKMT_VIDPNSOURCEOWNER_SHARED, STATUS_GRAPHICS_CLIENTVIDPN_NOT_SET);
    Expect("no monitor yet", 1, D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVE, STATUS_GRAPHICS_CLIENTVIDPN_NOT_SET);
    Expect("no monitor yet", SOURCES, D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVE, STATUS_INVALID_PARAMETER);

    VidPn->Paths[0].VidPnSourceId = 0;
    VidPn->NumPaths = 1;
    Adapter.VidPnCommitted = Adapter.ClientVidPnSet = TRUE;
    Adapter.HeadlessDesktop = FALSE;
    Expect("one monitor", 0, D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVE, STATUS_SUCCESS);
    Expect("one monitor", 0, D3DKMT_VIDPNSOURCEOWNER_SHARED, STATUS_SUCCESS);
    Expect("one monitor", 0, D3DKMT_VIDPNSOURCEOWNER_EMULATED, STATUS_SUCCESS);
    Expect("one monitor", 1, D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVE, STATUS_GRAPHICS_SOURCE_NOT_IN_TOPOLOGY);

    VidPn->NumPaths = 0;
    Adapter.VidPnCommitted = FALSE;
    Adapter.HeadlessDesktop = TRUE;
    Expect("the monitor is gone", 0, D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVE, STATUS_GRAPHICS_SOURCE_NOT_IN_TOPOLOGY);
    Expect("the monitor is gone", 1, D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVE, STATUS_GRAPHICS_SOURCE_NOT_IN_TOPOLOGY);

    Removed = TRUE;
    Expect("the adapter is gone", 0, D3DKMT_VIDPNSOURCEOWNER_UNOWNED, STATUS_DEVICE_REMOVED);
    Expect("the adapter is gone", 0, D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVE, STATUS_GRAPHICS_VIDPN_SOURCE_IN_USE);
    HOST_CHECK(Captures != 0 && g_SourceOwnerMutex.Owner == NULL);
    return HOST_CHECK_DONE();
}
