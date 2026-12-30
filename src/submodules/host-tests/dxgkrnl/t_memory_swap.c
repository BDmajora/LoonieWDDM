/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Two devices that each fit in video memory, but not together, both get their memory and keep its content
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "drivers/directx/dxgkrnl/vidmm.c"
#include "drivers/directx/dxgkrnl/vidmm_worker_drain_core.c"
#include <hostrt.h>
#include "no_remap_no_components.h"
#include "drivers/directx/dxgmms2/vidmm_core.c"

#define PIECE       0x10000
#define VRAM_PIECES 4
#define WINDOW      0x400000000LL

static DECLSPEC_ALIGN(4096) UCHAR Window[PIECE * VRAM_PIECES];
static UCHAR Contents[2][3][PIECE];
static DXGMMS2_VIDMM_CORE Core;
static DXGMMS2_VIDMM_RANGE Ranges[16];
static DXGKRNL_MINIPORT_CONTEXT Miniport;
static DXGKRNL_ADAPTER Adapter;
static DXGKRNL_SEGMENT Segment;
static DXGKRNL_DEVICE Devices[2];
static DXGKRNL_CONTEXT Contexts[2];
static DXGKVMM_ALLOCATION Allocations[2][3];
static LONG AdapterReferences;
static ULONG Wakes[2];

static NTSTATUS NTAPI Reserve(DXGMMS2_VIDMM_HANDLE h, ULONG i, const DXGMMS2_VIDMM_RESERVE_INFO_V1 *Info, PULONGLONG Offset) { return Dxgmms2VidMmCoreReserve(&Core, i, Info, Offset); }
static NTSTATUS NTAPI Release(DXGMMS2_VIDMM_HANDLE h, ULONG i, ULONGLONG Cookie) { return Dxgmms2VidMmCoreRelease(&Core, i, Cookie); }
static NTSTATUS NTAPI SetState(DXGMMS2_VIDMM_HANDLE h, ULONG i, ULONGLONG Cookie, LONG Priority, ULONG Flags) { return Dxgmms2VidMmCoreSetRangeState(&Core, i, Cookie, Priority, Flags); }
static BOOLEAN NTAPI FindVictim(DXGMMS2_VIDMM_HANDLE h, ULONG i, ULONG Exclude, PULONGLONG Cookie) { return Dxgmms2VidMmCoreFindEvictionCandidate(&Core, i, Exclude, Cookie); }

PVOID NTAPI
MmMapIoSpace(PHYSICAL_ADDRESS Address, SIZE_T Bytes, MEMORY_CACHING_TYPE CacheType)
{
    HOST_CHECK(Address.QuadPart >= WINDOW);
    HOST_CHECK(Address.QuadPart - WINDOW + (LONGLONG)Bytes <= (LONGLONG)sizeof(Window));
    return Window + (Address.QuadPart - WINDOW);
}

VOID NTAPI MmUnmapIoSpace(PVOID BaseAddress, SIZE_T NumberOfBytes) { HOST_CHECK(BaseAddress != NULL); }
PHYSICAL_ADDRESS NTAPI MmGetPhysicalAddress(PVOID Address) { PHYSICAL_ADDRESS Physical; Physical.QuadPart = (LONGLONG)(ULONG_PTR)Address; return Physical; }
VOID FASTCALL KeInvalidateRangeAllCaches(PVOID BaseAddress, ULONG Length) { HOST_CHECK(BaseAddress != NULL && Length != 0); }
BOOLEAN NTAPI DxgkReferenceAdapter(PDXGKRNL_ADAPTER Referenced) { AdapterReferences++; return TRUE; }
VOID NTAPI DxgkDereferenceAdapter(PDXGKRNL_ADAPTER Referenced) { AdapterReferences--; }
BOOLEAN DxgkReferenceDevice(PDXGKRNL_DEVICE Device) { Device->ReferenceCount++; return TRUE; }
VOID DxgkDereferenceDevice(PDXGKRNL_DEVICE Device) { Device->ReferenceCount--; }
VOID DxgkDereferenceContext(PDXGKRNL_CONTEXT Context) { Context->ReferenceCount--; }
VOID DxgkContextOrderScheduleReferenced(PDXGKRNL_CONTEXT Context) { Wakes[Context - Contexts]++; }
VOID DxgkRefreshAllocationMappings(PDXGKRNL_ADAPTER a, PDXGKVMM_ALLOCATION Allocation, BOOLEAN Flush) { HOST_CHECK(Flush); }
VOID DxgkGpuVaRecordEvent(CHAR Op, ULONGLONG Address, ULONGLONG Size, ULONG Handle) { }

VOID
DxgkDeviceSetExecutionState(PDXGKRNL_DEVICE Device, D3DKMT_DEVICEEXECUTION_STATE State)
{
    Device->ExecutionState = State;
}

/* The wait for a packet that never finishes runs into its limit. */
NTSTATUS NTAPI
KeWaitForSingleObject(PVOID Object, KWAIT_REASON Reason, KPROCESSOR_MODE Mode, BOOLEAN Alertable, PLARGE_INTEGER Timeout)
{
    if (Object == &Devices[0].MemoryGate.Idle || Object == &Devices[1].MemoryGate.Idle)
        return KeReadStateEvent(Object) != 0 ? STATUS_SUCCESS : STATUS_TIMEOUT;
    if (((PRKMUTEX)Object)->Header.Type == MutantObject)
        ((PRKMUTEX)Object)->Header.SignalState--;
    else
        HOST_CHECK(KeReadStateEvent(Object) != 0);
    return STATUS_SUCCESS;
}

static PUCHAR
Content(ULONG Device, ULONG Index)
{
    PDXGKVMM_ALLOCATION Allocation = &Allocations[Device][Index];

    return Allocation->Resident ? Window + Allocation->SegmentOffset : Allocation->SystemMemory;
}

static VOID
CheckContents(PCSTR When)
{
    ULONG Device, Index;

    for (Device = 0; Device < 2; ++Device)
    {
        for (Index = 0; Index < 3; ++Index)
        {
            PUCHAR Bytes = Content(Device, Index);
            UCHAR Expected = (UCHAR)(Device * 16 + Index + 1);

            HOST_CHECK_MSG(Bytes[0] == Expected && Bytes[PIECE - 1] == Expected, "%s: allocation %u of device %u holds %02x, not %02x",
                           When, (unsigned)Index, (unsigned)Device, Bytes[0], Expected);
        }
    }
}

static NTSTATUS
Restore(ULONG Device)
{
    NTSTATUS Status;

    KeWaitForSingleObject(&Adapter.MemorySwapMutex, Executive, KernelMode, FALSE, NULL);
    Status = DxgkpVidMmRestoreDevice(&Devices[Device]);
    KeReleaseMutex(&Adapter.MemorySwapMutex, FALSE);
    return Status;
}

static ULONG
ResidentPieces(ULONG Device)
{
    ULONG Index, Count = 0;

    for (Index = 0; Index < 3; ++Index)
        Count += Allocations[Device][Index].Resident;
    return Count;
}

static LONG
SwappedOutPieces(ULONG Device)
{
    LONG Index, Count = 0;

    for (Index = 0; Index < 3; ++Index)
        Count += Allocations[Device][Index].SwappedOut;
    return Count;
}

static VOID
CheckMissing(PCSTR When)
{
    ULONG Device;

    for (Device = 0; Device < 2; ++Device)
    {
        HOST_CHECK_MSG(Devices[Device].MemoryGate.Missing == SwappedOutPieces(Device), "%s: device %u waits for %d allocations, %d are out",
                       When, (unsigned)Device, (int)Devices[Device].MemoryGate.Missing, (int)SwappedOutPieces(Device));
        HOST_CHECK_MSG(Devices[Device].MemoryGate.Holds == 0, "%s: device %u is still held", When, (unsigned)Device);
    }
}

static VOID
Setup(VOID)
{
    DXGMMS2_VIDMM_SEGMENT_DESC_V1 Desc = {0};
    ULONG Device, Index;

    DxgkpVidMmEnsureGlobalsInitialized();
    Miniport.InitData.s.Version = 0x5023;
    Adapter.DriverCapsWddmVersion = DXGKDDI_WDDMv2;
    Adapter.GpuMmuCapsValid = TRUE;
    Adapter.MiniportContext = &Miniport;
    Adapter.Mms2VidMmValid = 1;
    Adapter.Mms2VidMmInterface.ReservePlacement = Reserve;
    Adapter.Mms2VidMmInterface.ReleasePlacement = Release;
    Adapter.Mms2VidMmInterface.SetPlacementState = SetState;
    Adapter.Mms2VidMmInterface.FindEvictionCandidate = FindVictim;
    Adapter.Segments = &Segment;
    Adapter.SegmentCount = 1;
    KeInitializeMutex(&Adapter.MemorySwapMutex, 0);
    KeInitializeSpinLock(&Adapter.MemorySwapLock);
    InitializeListHead(&Adapter.SwappedOutList);
    InitializeListHead(&Adapter.MemoryRestoreList);

    ExInitializeFastMutex(&Segment.Lock);
    InitializeListHead(&Segment.AllocationList);
    Segment.SegmentId = 1;
    Segment.Size = sizeof(Window);
    Segment.Flags.CpuVisible = 1;
    Segment.CpuTranslatedAddress.QuadPart = WINDOW;

    Dxgmms2VidMmCoreInitialize(&Core, Ranges, RTL_NUMBER_OF(Ranges));
    HOST_CHECK(NT_SUCCESS(Dxgmms2VidMmCoreStart(&Core, 1)));
    Desc.Size = sizeof(Window);
    HOST_CHECK(NT_SUCCESS(Dxgmms2VidMmCoreSetSegment(&Core, 0, &Desc)));

    for (Device = 0; Device < 2; ++Device)
    {
        Devices[Device].Adapter = &Adapter;
        Devices[Device].ReferenceCount = 1;
        Devices[Device].ExecutionState = D3DKMT_DEVICEEXECUTION_ACTIVE;
        DxgkMemoryGateInitialize(&Devices[Device].MemoryGate);
        Contexts[Device].Device = &Devices[Device];
        Contexts[Device].ReferenceCount = 1;
        for (Index = 0; Index < 3; ++Index)
        {
            PDXGKVMM_ALLOCATION Allocation = &Allocations[Device][Index];

            Allocation->Adapter = &Adapter;
            Allocation->Device = &Devices[Device];
            Allocation->Size = PIECE;
            Allocation->Alignment = PAGE_SIZE;
            Allocation->SupportedWriteSegmentSet = 1;
            Allocation->AllocationPriority = VIDMM_PRIORITY_NORMAL;
            Allocation->SystemMemory = Contents[Device][Index];
            memset(Allocation->SystemMemory, Device * 16 + Index + 1, PIECE);
            DxgkpVidMmInitializeAllocationLifetime(Allocation);
            KeInitializeMutex(&Allocation->ResidencyLock, 0);
            KeInitializeMutex(&Allocation->UserModeLock, 0);
            InitializeListHead(&Allocation->UserModeMappingList);
            InitializeListHead(&Allocation->SegmentEntry);
        }
    }
}

static NTSTATUS
MakeResident(ULONG Device, ULONG Index)
{
    PDXGKVMM_ALLOCATION Allocation = &Allocations[Device][Index];
    ULONG Owner;
    NTSTATUS Status;

    KeWaitForSingleObject(&Adapter.MemorySwapMutex, Executive, KernelMode, FALSE, NULL);
    Status = DxgkpVidMmBeginReferencedResidencyTransaction(Allocation, &Owner);
    HOST_CHECK(NT_SUCCESS(Status));
    Status = DxgkpVidMmMakeResidentOwned(Allocation, &Adapter, &Devices[Device], FALSE, NULL);
    DxgkpVidMmEndResidencyTransaction(Allocation, &Owner);
    KeReleaseMutex(&Adapter.MemorySwapMutex, FALSE);
    return Status;
}

int
main(void)
{
    BOOLEAN Queued;
    BOOLEAN Zero;
    ULONGLONG Offset;
    ULONG Index;

    Setup();
    HOST_CHECK(NT_SUCCESS(DxgkVidMmReserveSegmentRange(&Adapter, 1, PAGE_SIZE, PAGE_SIZE, (ULONGLONG)(ULONG_PTR)&Offset, &Offset)));
    for (Index = 0; Index < 3; ++Index)
        HOST_CHECK_MSG(NT_SUCCESS(MakeResident(0, Index)), "the first device has the video memory to itself");
    CheckMissing("one device");

    for (Index = 0; Index < 3; ++Index)
        HOST_CHECK_MSG(NT_SUCCESS(MakeResident(1, Index)), "allocation %u of the second device does not fit next to the first device's", (unsigned)Index);
    HOST_CHECK_MSG(ResidentPieces(1) == 3, "the second device has %u of 3 allocations", (unsigned)ResidentPieces(1));
    CheckMissing("second device in");
    CheckContents("second device in");
    HOST_CHECK_MSG(Devices[0].MemoryGate.Missing == 3, "the first device lost %d allocations", (int)Devices[0].MemoryGate.Missing);

    HOST_CHECK_MSG(!DxgkMemoryGateEnter(&Devices[0].MemoryGate, &Contexts[0].MemoryGateWaiter, &Queued), "work runs without its memory");
    HOST_CHECK(Queued);
    Contexts[0].ReferenceCount++;
    HOST_CHECK_MSG(DxgkMemoryGateEnter(&Devices[1].MemoryGate, &Contexts[1].MemoryGateWaiter, &Queued), "work with all its memory waits");
    DxgkMemoryGateLeave(&Devices[1].MemoryGate);

    DxgkVidMmQueueMemoryRestore(&Devices[0]);
    HostRunWorkItems();
    HOST_CHECK_MSG(ResidentPieces(0) == 3, "%u of 3 allocations came back", (unsigned)ResidentPieces(0));
    HOST_CHECK_MSG(Wakes[0] == 1, "the waiting context was woken %u times", (unsigned)Wakes[0]);
    HOST_CHECK_MSG(Devices[0].MemoryGate.Running == 1, "a woken context may lose its memory before its packet runs");
    HOST_CHECK(Contexts[0].ReferenceCount == 1);
    HOST_CHECK_MSG(DxgkMemoryGateEnter(&Devices[0].MemoryGate, &Contexts[0].MemoryGateWaiter, &Queued), "the granted packet is refused");
    HOST_CHECK_MSG(Devices[0].MemoryGate.Running == 1, "the grant counts twice");
    CheckMissing("first device back");
    CheckContents("first device back");

    HOST_CHECK_MSG(!NT_SUCCESS(Restore(1)), "memory of a running packet is taken");
    CheckMissing("first device running");
    CheckContents("first device running");
    DxgkMemoryGateLeave(&Devices[0].MemoryGate);
    HOST_CHECK(NT_SUCCESS(Restore(1)));
    CheckMissing("second device back");
    CheckContents("second device back");

    {
        PDXGKVMM_ALLOCATION Locked = &Allocations[0][1];
        PVOID Address, Mover;

        HOST_CHECK(Locked->SwappedOut);
        HOST_CHECK_MSG(DxgkVidMmMapAllocationUser(Locked, 0, &Address) == STATUS_RETRY, "the CPU maps memory that is swapped out");
        HOST_CHECK(NT_SUCCESS(DxgkVidMmPrepareForLock(Locked, &Devices[0])));
        HOST_CHECK_MSG(Locked->Resident && !Locked->SwappedOut, "memory to lock did not come back");
        Locked->ResidencyTransactionOwner = &Mover;
        HOST_CHECK_MSG(DxgkVidMmMapAllocationUser(Locked, 0, &Address) == STATUS_RETRY, "a lock waits for a move that may wait for the lock");
        Locked->ResidencyTransactionOwner = NULL;
        CheckMissing("memory to lock back");
        CheckContents("memory to lock back");
        HOST_CHECK(NT_SUCCESS(Restore(1)));
    }

    for (Index = 0; Index < 3; ++Index)
        HOST_CHECK(DxgkVidMmReleaseDeviceResidencyReference(&Allocations[0][Index], &Devices[0], &Zero));
    HOST_CHECK_MSG(Devices[0].MemoryGate.Missing == 0, "a device waits for memory it no longer references");
    HOST_CHECK(NT_SUCCESS(DxgkVidMmAcquireDeviceResidencyReference(&Allocations[0][0], &Devices[1])));
    HOST_CHECK_MSG(Devices[1].MemoryGate.Missing == (LONG)Allocations[0][0].SwappedOut, "a new reference to swapped-out memory is not waited for");
    HOST_CHECK(DxgkVidMmReleaseDeviceResidencyReference(&Allocations[0][0], &Devices[1], &Zero));
    HOST_CHECK(Devices[1].MemoryGate.Missing == 0);

    {
        PDXGKVMM_ALLOCATION Pinned = &Allocations[1][0];
        ULONGLONG BytesToTrim;
        NTSTATUS Status;

        HOST_CHECK(Pinned->Resident);
        HOST_CHECK(NT_SUCCESS(DxgkVidMmAcquireDeviceResidencyReference(Pinned, &Devices[1])));
        Pinned->SubmissionResidencyPinCount = 1;
        Status = DxgkVidMmEvictBatch(&Adapter, &Devices[1], &Pinned, 1, FALSE, &BytesToTrim);
        HOST_CHECK_MSG(Status == STATUS_SUCCESS, "Evict while a submission still names the memory: 0x%08x", (unsigned)Status);
        HOST_CHECK_MSG(Pinned->Resident, "memory in use left");
        HOST_CHECK_MSG(Pinned->ResidencyReferenceCount == 0, "%d references left", (int)Pinned->ResidencyReferenceCount);
        Pinned->SubmissionResidencyPinCount = 0;
    }
    HOST_CHECK_MSG(AdapterReferences == 0, "%d adapter references left", (int)AdapterReferences);
    HOST_CHECK(Devices[0].ReferenceCount == 1 && Devices[1].ReferenceCount == 1);
    return HOST_CHECK_DONE();
}
