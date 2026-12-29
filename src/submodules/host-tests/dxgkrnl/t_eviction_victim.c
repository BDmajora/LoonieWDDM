/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Memory of a WDDM 1.x driver can be evicted without an Evict call, which only WDDM 2.0 has
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "drivers/directx/dxgkrnl/vidmm.c"
#include "drivers/directx/dxgkrnl/vidmm_worker_drain_core.c"
#include <hostrt.h>

static DXGKRNL_MINIPORT_CONTEXT Miniport;
static DXGKRNL_ADAPTER Adapter;
static DXGKRNL_SEGMENT Segment;
static DXGKVMM_ALLOCATION Allocation;
static ULONG StateFlags;

static NTSTATUS NTAPI
SetState(DXGMMS2_VIDMM_HANDLE VidMm, ULONG SegmentIndex, ULONGLONG OwnerCookie, LONG Priority, ULONG Flags)
{
    HOST_CHECK(OwnerCookie == (ULONGLONG)(ULONG_PTR)&Allocation);
    StateFlags = Flags;
    return STATUS_SUCCESS;
}

static BOOLEAN NTAPI
FindVictim(DXGMMS2_VIDMM_HANDLE VidMm, ULONG SegmentIndex, ULONG ExcludeFlags, PULONGLONG OutOwnerCookie)
{
    *OutOwnerCookie = 0;
    if ((StateFlags & ExcludeFlags) != 0)
        return FALSE;
    *OutOwnerCookie = (ULONGLONG)(ULONG_PTR)&Allocation;
    return TRUE;
}

static BOOLEAN
Evictable(ULONG InterfaceVersion, ULONG CapsVersion)
{
    PDXGKVMM_ALLOCATION Victim;

    Miniport.InitData.s.Version = InterfaceVersion;
    Adapter.DriverCapsWddmVersion = CapsVersion;
    ExAcquireFastMutex(&Segment.Lock);
    Victim = VidMmFindLowestPriorityResident(&Segment, NULL);
    ExReleaseFastMutex(&Segment.Lock);
    HOST_CHECK(Victim == NULL || Victim == &Allocation);
    return Victim != NULL;
}

int
main(void)
{
    DxgkpVidMmEnsureGlobalsInitialized();
    Adapter.MiniportContext = &Miniport;
    Adapter.Mms2VidMmValid = 1;
    Adapter.Mms2VidMmInterface.SetPlacementState = SetState;
    Adapter.Mms2VidMmInterface.FindEvictionCandidate = FindVictim;
    Segment.SegmentId = 1;
    ExInitializeFastMutex(&Segment.Lock);
    InitializeListHead(&Segment.AllocationList);
    Allocation.Adapter = &Adapter;
    DxgkpVidMmInitializeAllocationLifetime(&Allocation);
    InsertTailList(&Segment.AllocationList, &Allocation.SegmentEntry);

    HOST_CHECK_MSG(Evictable(0x5023, DXGKDDI_WDDMv1_3), "a WDDM 1.3 driver's allocation stays for good");
    HOST_CHECK_MSG(Evictable(0x300E, 0), "a WDDM 1.2 driver's allocation stays for good");
    HOST_CHECK_MSG(!Evictable(0x5023, DXGKDDI_WDDMv2), "a WDDM 2.0 driver's allocation goes before its Evict call");
    Allocation.ResidencyReferenceCount = 0;
    HOST_CHECK_MSG(Evictable(0x5023, DXGKDDI_WDDMv2), "a WDDM 2.0 driver's allocation stays after its Evict call");
    Allocation.SubmissionResidencyPinCount = 1;
    HOST_CHECK_MSG(!Evictable(0x5023, DXGKDDI_WDDMv1_3), "an allocation the GPU is using goes");
    Allocation.SubmissionResidencyPinCount = 0;
    Allocation.UserModeMappingCount = 1;
    HOST_CHECK_MSG(!Evictable(0x5023, DXGKDDI_WDDMv1_3), "an allocation the CPU has mapped goes");
    Allocation.UserModeMappingCount = 0;
    Allocation.PersistentCpuMapping = TRUE;
    HOST_CHECK_MSG(!Evictable(0x5023, DXGKDDI_WDDMv1_3), "a surface CDD paints through a permanent pointer goes");
    Segment.Flags.Aperture = 1;
    HOST_CHECK_MSG(Evictable(0x5023, DXGKDDI_WDDMv1_3), "a painted surface whose pages stay in system memory keeps its aperture range");
    return HOST_CHECK_DONE();
}
