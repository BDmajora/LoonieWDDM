/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     A driver with GPU page tables maps only physically accessed allocations into an aperture
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "drivers/directx/dxgkrnl/vidmm.c"
#include "drivers/directx/dxgkrnl/residency_core.c"
#include <hostrt.h>

#define SIZE 0x4000

static DECLSPEC_ALIGN(4096) UCHAR System[SIZE];
static DXGKRNL_SEGMENT Segment;
static DXGKRNL_ADAPTER Adapter;
static DXGKVMM_ALLOCATION Allocation;
static ULONG Maps;
static NTSTATUS DriverStatus;

VOID NTAPI MmBuildMdlForNonPagedPool(PMDL Mdl) { HOST_CHECK(Mdl != NULL); }

NTSTATUS
DxgkPagingExecuteSynchronous(PDXGKRNL_ADAPTER CallAdapter, PDXGKRNL_DEVICE Device, const DXGKRNL_PAGING_OP *Op)
{
    HOST_CHECK(CallAdapter == &Adapter && Device == NULL);
    HOST_CHECK(Op->Type == DxgkPagingOpMapAperture && Op->DestinationSegmentId == 1);
    HOST_CHECK(Op->NumberOfPages == SIZE / PAGE_SIZE && Op->SourceMdl != NULL);
    Maps++;
    return DriverStatus;
}

static VOID
Check(PCSTR What, BOOLEAN PageTables, BOOLEAN Physical, NTSTATUS MapStatus, ULONG ExpectedMaps, NTSTATUS Expected)
{
    PVOID Address = NULL;
    NTSTATUS Status;

    RtlZeroMemory(&Segment, sizeof(Segment));
    RtlZeroMemory(&Adapter, sizeof(Adapter));
    RtlZeroMemory(&Allocation, sizeof(Allocation));
    Segment.SegmentId = 1;
    Segment.Size = SIZE;
    Segment.Flags.CpuVisible = 1;
    Segment.Flags.Aperture = 1;
    Adapter.Segments = &Segment;
    Adapter.SegmentCount = 1;
    Adapter.GpuMmuCapsValid = PageTables;
    Allocation.Adapter = &Adapter;
    Allocation.Size = SIZE;
    Allocation.SegmentId = 1;
    Allocation.Resident = TRUE;
    Allocation.CpuVisible = TRUE;
    Allocation.AccessedPhysically = Physical;
    Allocation.SystemMemory = System;
    KeInitializeMutex(&Allocation.ResidencyLock, 0);
    KeInitializeEvent(&Allocation.ResidencyTransactionEvent, NotificationEvent, TRUE);
    DriverStatus = MapStatus;
    Maps = 0;

    Status = DxgkVidMmMapAllocationCpu(&Allocation, &Address);
    HOST_CHECK_MSG(Status == Expected, "%s: the CPU mapping returned %#x", What, (unsigned)Status);
    HOST_CHECK_MSG(Address == (NT_SUCCESS(Expected) ? System : NULL), "%s: the CPU address is %p", What, Address);
    HOST_CHECK_MSG(Maps == ExpectedMaps, "%s: the driver maps the aperture %u times", What, (unsigned)Maps);
    HOST_CHECK_MSG(Allocation.ApertureMapped == (ExpectedMaps != 0 && NT_SUCCESS(MapStatus)), "%s: aperture state %u", What,
                   Allocation.ApertureMapped);
    HOST_CHECK_MSG((Allocation.ApertureMdl != NULL) == (ExpectedMaps != 0), "%s: aperture pages %p", What, Allocation.ApertureMdl);
    HOST_CHECK(Allocation.ResidencyTransactionOwner == NULL);
    if (Allocation.ApertureMdl != NULL)
        IoFreeMdl(Allocation.ApertureMdl);
}

int main(void)
{
    Check("no page tables", FALSE, FALSE, STATUS_SUCCESS, 1, STATUS_SUCCESS);
    Check("no page tables, refused", FALSE, FALSE, STATUS_NOT_SUPPORTED, 1, STATUS_NOT_SUPPORTED);
    Check("page tables", TRUE, FALSE, STATUS_NOT_SUPPORTED, 0, STATUS_SUCCESS);
    Check("page tables, accessed physically", TRUE, TRUE, STATUS_SUCCESS, 1, STATUS_SUCCESS);
    Check("page tables, accessed physically, refused", TRUE, TRUE, STATUS_NOT_SUPPORTED, 1, STATUS_NOT_SUPPORTED);
    return HOST_CHECK_DONE();
}
