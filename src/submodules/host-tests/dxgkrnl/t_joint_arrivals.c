/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Monitors that arrive together are lit in the order of their outputs, and each is identified once
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "drivers/directx/dxgkrnl/vidpn.c"
#include "drivers/directx/dxgkrnl/display_core.c"
#include <hostrt.h>

#define OUTPUTS 3

static DXGKRNL_ADAPTER Adapter;
static DXGK_CHILD_PDO_EXTENSION Children[OUTPUTS];

static DXGKRNL_MINIPORT_CONTEXT Miniport;
static LONG Transactions;
static ULONG Reads;
static BOOLEAN OtherReader;

/* Another thread that held the driver first has identified the monitor by now */
NTSTATUS DxgkBeginKmdTransactionWithin(PDXGKRNL_ADAPTER a, ULONG Milliseconds)
{
    Transactions++;
    a->KmdTransactionOwnerThread = PsGetCurrentThread();
    if (OtherReader)
        Children[0].EdidValid = TRUE;
    return STATUS_SUCCESS;
}
VOID DxgkEndKmdTransaction(PDXGKRNL_ADAPTER a)
{
    HOST_CHECK_MSG(Children[0].EdidValid, "the driver is given back before the monitor counts as identified");
    if (--Transactions == 0)
        a->KmdTransactionOwnerThread = NULL;
}
UCHAR DxgkPnpReadEdidExtensions(PDXGKRNL_ADAPTER a, ULONG Uid, const UCHAR *Edid, UCHAR (*Extensions)[128]) { return 0; }

static NTSTATUS APIENTRY DriverDescriptor(IN_CONST_HANDLE Context, IN_ULONG Uid, INOUT_PDXGK_DEVICE_DESCRIPTOR Descriptor)
{
    Reads++;
    return STATUS_SUCCESS;
}

static VOID
Identify(PCSTR Case, BOOLEAN Other, ULONG Expected)
{
    Children[0].Connected = TRUE;
    Children[0].EdidValid = FALSE;
    Children[1].EdidValid = Children[2].EdidValid = TRUE;
    OtherReader = Other;
    Reads = 0;
    DxgkVidPnRefreshConnectedChildEdids(&Adapter);
    HOST_CHECK_MSG(Reads == Expected, "%s: the monitor is read %u times, expected %u", Case, Reads, Expected);
    HOST_CHECK(Children[0].EdidValid);
    HOST_CHECK(Transactions == 0);
}

static VOID
Arrive(PCSTR Case, ULONG First, ULONG Second, ULONG Driven, ULONG Main)
{
    PDXGKP_VIDPN VidPn = DxgkpAllocateVidPn(&Adapter, OUTPUTS);
    DXGKP_HOTPLUG_MONITOR_SNAPSHOT Snapshot;
    NTSTATUS Status;
    ULONG i;

    VidPn->NumSources = VidPn->NumTargets = OUTPUTS;
    for (i = 0; i < OUTPUTS; i++)
    {
        VidPn->SourceModeSets[i] = DxgkpAllocateSourceModeSet(VidPn, i);
        VidPn->TargetModeSets[i] = DxgkpAllocateTargetModeSet(VidPn, i);
        VidPn->MonitorModeSets[i] = DxgkpAllocateMonitorModeSet(VidPn, i);
        Children[i].Connected = i == First || i == Second;
        Children[i].ConnectSequence = i == First ? 1 : 2;
    }
    if (Driven != MAXULONG)
    {
        VidPn->Paths[0].VidPnSourceId = 0;
        VidPn->Paths[0].VidPnTargetId = Driven;
        VidPn->NumPaths = 1;
    }
    Status = DxgkpSnapshotHotPlugMonitor(&Adapter, VidPn, 0, &Snapshot);
    HOST_CHECK_MSG(Status == STATUS_SUCCESS, "%s: 0x%08X", Case, Status);
    HOST_CHECK_MSG(Snapshot.Connected && Snapshot.ChildUid == Main, "%s: output %u gets the desktop, expected %u", Case, Snapshot.ChildUid, Main);
    HOST_CHECK_MSG(Snapshot.ExtraCount == 1 && Snapshot.Extra[0].ChildUid == First + Second - Main, "%s: %u further outputs", Case, Snapshot.ExtraCount);
    DxgkVidPnDestroy((D3DKMDT_HVIDPN)VidPn);
}

int main(void)
{
    ULONG i;

    InitializeListHead(&Adapter.ChildListHead);
    KeInitializeSpinLock(&Adapter.ChildListLock);
    Adapter.ChildRelationsEnumerated = 1;
    Adapter.NumberOfVideoPresentSources = OUTPUTS;
    for (i = 0; i < OUTPUTS; i++)
    {
        Children[i].Present = Children[i].EdidValid = TRUE;
        Children[i].Descriptor.ChildDeviceType = TypeVideoOutput;
        Children[i].Descriptor.ChildUid = i;
        InsertTailList(&Adapter.ChildListHead, &Children[i].ListEntry);
    }
    Arrive("the first output, then the second", 0, 1, MAXULONG, 0);
    Arrive("the second output, then the first", 1, 0, MAXULONG, 0);
    Arrive("the third output, then the second", 2, 1, MAXULONG, 1);
    Arrive("the first output joins the second", 1, 0, 1, 1);
    Arrive("the second output joins the first", 0, 1, 0, 0);
    Children[0].EdidValid = FALSE;
    Arrive("the first output has no EDID", 0, 1, MAXULONG, 1);
    Adapter.MiniportContext = &Miniport;
    Miniport.InitData.s.DxgkDdiQueryDeviceDescriptor = DriverDescriptor;
    Identify("a new monitor", FALSE, 1);
    Identify("a monitor that another thread identifies", TRUE, 0);
    return HOST_CHECK_DONE();
}
