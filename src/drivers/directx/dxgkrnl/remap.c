/*
 * PROJECT:     LiberNT DirectX Graphics Kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Gives a card that cannot reach all memory its own addresses through the IOMMU
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "dxgkrnl_private.h"
#include "remap_core.h"
#include <debug.h>

#define TAG_DXGK_REMAP 'pmRD'

/* Every mapping holds a reference, so memory that outlives a stopped device still leaves its domain */
struct _DXGK_REMAP_DOMAIN
{
    LONG References;
    PIOMMU_DMA_DOMAIN Domain;
    PIOMMU_DMA_DEVICE Device;
    DXGK_REMAP_SPACE Space;
};

typedef struct _DXGK_REMAP_MAPPING
{
    PUCHAR Start;
    SIZE_T Bytes;
    PDXGK_REMAP_DOMAIN Domain;
    PDXGK_REMAP_RANGE Range;
} DXGK_REMAP_MAPPING, *PDXGK_REMAP_MAPPING;

static DMA_IOMMU_INTERFACE_EX DxgkpRemapInterface;
/* The domains and their spaces; taken before the lock of the table */
static FAST_MUTEX DxgkpRemapMutex;
/* Kernel addresses are unique, so one table serves all adapters */
static RTL_AVL_TABLE DxgkpRemapTable;
static KSPIN_LOCK DxgkpRemapTableLock;
static volatile LONG DxgkpRemapCount;

static RTL_AVL_COMPARE_ROUTINE DxgkpRemapCompare;
static RTL_AVL_ALLOCATE_ROUTINE DxgkpRemapAllocateNode;
static RTL_AVL_FREE_ROUTINE DxgkpRemapFreeNode;

static
RTL_GENERIC_COMPARE_RESULTS
NTAPI
DxgkpRemapCompare(
    _In_ PRTL_AVL_TABLE Table,
    _In_ PVOID First,
    _In_ PVOID Second)
{
    PDXGK_REMAP_MAPPING A = First, B = Second;

    UNREFERENCED_PARAMETER(Table);
    if (A->Start + A->Bytes <= B->Start)
        return GenericLessThan;
    if (B->Start + B->Bytes <= A->Start)
        return GenericGreaterThan;
    return GenericEqual;
}

static
PVOID
NTAPI
DxgkpRemapAllocateNode(
    _In_ PRTL_AVL_TABLE Table,
    _In_ CLONG Bytes)
{
    UNREFERENCED_PARAMETER(Table);
    return ExAllocatePoolWithTag(NonPagedPoolNx, Bytes, TAG_DXGK_REMAP);
}

static
VOID
NTAPI
DxgkpRemapFreeNode(
    _In_ PRTL_AVL_TABLE Table,
    _In_ PVOID Buffer)
{
    UNREFERENCED_PARAMETER(Table);
    ExFreePoolWithTag(Buffer, TAG_DXGK_REMAP);
}

VOID
DxgkRemapInitialize(VOID)
{
    PAGED_CODE();

    if (!NT_SUCCESS(IoGetIommuInterfaceEx(DMA_IOMMU_INTERFACE_EX_VERSION_2, 0, &DxgkpRemapInterface)))
        DxgkpRemapInterface.Version = 0;
    ExInitializeFastMutex(&DxgkpRemapMutex);
    KeInitializeSpinLock(&DxgkpRemapTableLock);
    RtlInitializeGenericTableAvl(&DxgkpRemapTable, DxgkpRemapCompare, DxgkpRemapAllocateNode, DxgkpRemapFreeNode, NULL);
}

static
VOID
DxgkpRemapDereference(
    _In_ PDXGK_REMAP_DOMAIN Remap)
{
    LONG References = InterlockedDecrement(&Remap->References);
    NTSTATUS Status;

    ASSERT(References >= 0);
    if (References != 0)
        return;
    ASSERT(Remap->Device == NULL);
    Status = DxgkpRemapInterface.V2.DeleteDomain(Remap->Domain);
    ASSERT(NT_SUCCESS(Status));
    if (!NT_SUCCESS(Status))
        DPRINT1("DxgkRemap: the domain of a stopped card was not deleted, 0x%08lx\n", Status);
    ExFreePoolWithTag(Remap, TAG_DXGK_REMAP);
}

static
ULONG64
DxgkpRemapHighestMemory(VOID)
{
    PPHYSICAL_MEMORY_RANGE Ranges = MmGetPhysicalMemoryRanges();
    ULONG64 Highest = 0;
    ULONG Index;

    if (Ranges == NULL)
        return MAXULONG64;
    for (Index = 0; Ranges[Index].NumberOfBytes.QuadPart != 0; Index++)
        Highest = max(Highest, (ULONG64)(Ranges[Index].BaseAddress.QuadPart + Ranges[Index].NumberOfBytes.QuadPart - 1));
    ExFreePool(Ranges);
    ASSERT(Highest != 0);
    return Highest;
}

static
NTSTATUS
DxgkpRemapAttach(
    _In_ PDXGKRNL_ADAPTER Adapter,
    _In_ ULONG64 HighestVisible)
{
    IOMMU_DMA_DOMAIN_CREATION_FLAGS Flags = { 0 };
    PDXGK_REMAP_DOMAIN Remap;
    NTSTATUS Status, Undone;

    if (DxgkpRemapInterface.Version == 0)
        return STATUS_NOT_SUPPORTED;
    Remap = ExAllocatePoolWithTag(NonPagedPoolNx, sizeof(*Remap), TAG_DXGK_REMAP);
    if (Remap == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    RtlZeroMemory(Remap, sizeof(*Remap));
    Remap->References = 1;
    DxgkRemapCoreInitialize(&Remap->Space, HighestVisible);
    Status = DxgkpRemapInterface.V2.CreateDevice(Adapter->PhysicalDeviceObject, NULL, &Remap->Device);
    if (!NT_SUCCESS(Status))
        goto FreeRemap;
    Status = DxgkpRemapInterface.V2.CreateDomainEx(DomainTypeTranslate, Flags, NULL, NULL, &Remap->Domain);
    if (!NT_SUCCESS(Status))
        goto DeleteDevice;
    Status = DxgkpRemapInterface.V2.AttachDeviceEx(Remap->Domain, Remap->Device);
    if (!NT_SUCCESS(Status))
        goto DeleteDomain;
    Adapter->Remap = Remap;
    return STATUS_SUCCESS;

DeleteDomain:
    Undone = DxgkpRemapInterface.V2.DeleteDomain(Remap->Domain);
    ASSERT(NT_SUCCESS(Undone));
    DBG_UNREFERENCED_LOCAL_VARIABLE(Undone);
DeleteDevice:
    Undone = DxgkpRemapInterface.V2.DeleteDevice(Remap->Device);
    ASSERT(NT_SUCCESS(Undone));
FreeRemap:
    ExFreePoolWithTag(Remap, TAG_DXGK_REMAP);
    return Status;
}

/* learn.microsoft.com, "IOMMU DMA remapping": a card that cannot reach all memory uses logical addresses or does not start */
NTSTATUS
DxgkRemapStart(
    _In_ PDXGKRNL_ADAPTER Adapter)
{
    DXGK_PHYSICAL_MEMORY_CAPS Memory;
    DXGKARG_QUERYADAPTERINFO Query;
    DXGK_IOMMU_CAPS Iommu;
    ULONG64 HighestMemory;
    NTSTATUS Status;

    PAGED_CODE();
    ASSERT(Adapter->Remap == NULL);

    if (Adapter->MiniportContext->IsDisplayOnlyDriver || Adapter->MiniportContext->IsBasicDisplayFallback ||
        Adapter->MiniportContext->InitData.s.Version < DXGKDDI_INTERFACE_VERSION_WDDM2_9 ||
        DXGK_CB_FULL(Adapter, DxgkDdiQueryAdapterInfo) == NULL)
    {
        return STATUS_SUCCESS;
    }

    RtlZeroMemory(&Query, sizeof(Query));
    RtlZeroMemory(&Memory, sizeof(Memory));
    RtlZeroMemory(&Iommu, sizeof(Iommu));
    Query.Type = DXGKQAITYPE_PHYSICAL_MEMORY_CAPS;
    Query.pOutputData = &Memory;
    Query.OutputDataSize = sizeof(Memory);
    Status = DXGK_CB_FULL(Adapter, DxgkDdiQueryAdapterInfo)(Adapter->MiniportDeviceContext, &Query);
    if (!NT_SUCCESS(Status))
        return STATUS_SUCCESS;
    Query.Type = DXGKQAITYPE_IOMMU_CAPS;
    Query.pOutputData = &Iommu;
    Query.OutputDataSize = sizeof(Iommu);
    Status = DXGK_CB_FULL(Adapter, DxgkDdiQueryAdapterInfo)(Adapter->MiniportDeviceContext, &Query);
    if (!NT_SUCCESS(Status))
        Iommu.Value = 0;

    HighestMemory = DxgkpRemapHighestMemory();
    if ((ULONG64)Memory.HighestVisibleAddress.QuadPart >= HighestMemory)
        return STATUS_SUCCESS;
    if (Iommu.DmaRemappingSupported)
        Status = DxgkpRemapAttach(Adapter, (ULONG64)Memory.HighestVisibleAddress.QuadPart);
    else
        Status = STATUS_NOT_SUPPORTED;
    DPRINT1("DxgkRemap: adapter %p reaches 0x%I64x of 0x%I64x, IOMMU caps 0x%x, remapping 0x%08lx\n", Adapter,
            Memory.HighestVisibleAddress.QuadPart, HighestMemory, Iommu.Value, Status);
    return Status;
}

/* The device is stopped or was never started */
VOID
DxgkRemapStop(
    _In_ PDXGKRNL_ADAPTER Adapter)
{
    PDXGK_REMAP_DOMAIN Remap = Adapter->Remap;
    NTSTATUS Status;

    PAGED_CODE();
    if (Remap == NULL)
        return;
    Adapter->Remap = NULL;
    Status = DxgkpRemapInterface.V2.DetachDeviceEx(Remap->Device);
    ASSERT(NT_SUCCESS(Status));
    Status = DxgkpRemapInterface.V2.DeleteDevice(Remap->Device);
    ASSERT(NT_SUCCESS(Status));
    DBG_UNREFERENCED_LOCAL_VARIABLE(Status);
    Remap->Device = NULL;
    DxgkpRemapDereference(Remap);
}

static
NTSTATUS
DxgkpRemapMap(
    _In_ PDXGK_REMAP_DOMAIN Remap,
    _In_ PVOID Start,
    _In_ SIZE_T Bytes,
    _In_ PIOMMU_MAP_PHYSICAL_ADDRESS Memory,
    _In_ SIZE_T PageCount)
{
    IOMMU_DMA_LOGICAL_ADDRESS Logical, Mapped;
    DXGK_REMAP_MAPPING Mapping;
    BOOLEAN New = FALSE;
    NTSTATUS Status, Undone;
    PVOID Node;
    KIRQL Irql;

    ASSERT(KeGetCurrentIrql() <= APC_LEVEL);
    ASSERT(Bytes != 0);
    ASSERT(PageCount != 0);

    Mapping.Start = Start;
    Mapping.Bytes = Bytes;
    Mapping.Domain = Remap;
    Mapping.Range = ExAllocatePoolWithTag(NonPagedPoolNx, sizeof(*Mapping.Range), TAG_DXGK_REMAP);
    if (Mapping.Range == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    ExAcquireFastMutex(&DxgkpRemapMutex);
    if (!DxgkRemapCoreAllocate(&Remap->Space, Mapping.Range, PageCount))
    {
        ExReleaseFastMutex(&DxgkpRemapMutex);
        ExFreePoolWithTag(Mapping.Range, TAG_DXGK_REMAP);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    Logical = Mapping.Range->FirstPage << PAGE_SHIFT;
    Status = DxgkpRemapInterface.V2.MapLogicalRangeEx(Remap->Domain, IOMMU_ACCESS_READ | IOMMU_ACCESS_WRITE, Memory, &Logical, NULL, NULL,
                                                      &Mapped);
    if (NT_SUCCESS(Status))
    {
        ASSERT(Mapped == Logical);
        KeAcquireSpinLock(&DxgkpRemapTableLock, &Irql);
        Node = RtlInsertElementGenericTableAvl(&DxgkpRemapTable, &Mapping, sizeof(Mapping), &New);
        KeReleaseSpinLock(&DxgkpRemapTableLock, Irql);
        ASSERT(Node == NULL || New);
        if (Node == NULL || !New)
        {
            Undone = DxgkpRemapInterface.V2.UnmapLogicalRange(Remap->Domain, Logical, PageCount);
            ASSERT(NT_SUCCESS(Undone));
            DBG_UNREFERENCED_LOCAL_VARIABLE(Undone);
            Status = Node == NULL ? STATUS_INSUFFICIENT_RESOURCES : STATUS_INVALID_ADDRESS;
        }
    }
    if (NT_SUCCESS(Status))
    {
        InterlockedIncrement(&Remap->References);
        InterlockedIncrement(&DxgkpRemapCount);
    }
    else
    {
        DxgkRemapCoreFree(&Remap->Space, Mapping.Range);
    }
    ExReleaseFastMutex(&DxgkpRemapMutex);
    if (!NT_SUCCESS(Status))
        ExFreePoolWithTag(Mapping.Range, TAG_DXGK_REMAP);
    return Status;
}

NTSTATUS
DxgkRemapMemory(
    _In_ PDXGKRNL_ADAPTER Adapter,
    _In_ PVOID VirtualAddress,
    _In_ SIZE_T Bytes)
{
    PUCHAR Start = PAGE_ALIGN(VirtualAddress);
    IOMMU_MAP_PHYSICAL_ADDRESS Memory;
    SIZE_T Index, PageCount;
    PPFN_NUMBER Pages;
    NTSTATUS Status;

    if (Adapter->Remap == NULL)
        return STATUS_SUCCESS;

    PageCount = ADDRESS_AND_SIZE_TO_SPAN_PAGES(VirtualAddress, Bytes);
    Pages = ExAllocatePoolWithTag(NonPagedPoolNx, PageCount * sizeof(*Pages), TAG_DXGK_REMAP);
    if (Pages == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    for (Index = 0; Index < PageCount; Index++)
    {
        Pages[Index] = (PFN_NUMBER)(MmGetPhysicalAddress(Start + (Index << PAGE_SHIFT)).QuadPart >> PAGE_SHIFT);
        ASSERT(Pages[Index] != 0);
    }
    Memory.MapType = MapPhysicalAddressTypePfn;
    Memory.PfnArray.PageFrame = Pages;
    Memory.PfnArray.NumberOfPages = PageCount;
    Status = DxgkpRemapMap(Adapter->Remap, Start, PageCount << PAGE_SHIFT, &Memory, PageCount);
    ExFreePoolWithTag(Pages, TAG_DXGK_REMAP);
    return Status;
}

NTSTATUS
DxgkRemapPages(
    _In_ PDXGKRNL_ADAPTER Adapter,
    _In_ PVOID Owner,
    _In_reads_opt_(PageCount) PPFN_NUMBER Pages,
    _In_ PFN_NUMBER FirstPage,
    _In_ SIZE_T PageCount)
{
    IOMMU_MAP_PHYSICAL_ADDRESS Memory;

    ASSERT(Adapter->Remap != NULL);
    if (Pages != NULL)
    {
        Memory.MapType = MapPhysicalAddressTypePfn;
        Memory.PfnArray.PageFrame = Pages;
        Memory.PfnArray.NumberOfPages = PageCount;
    }
    else
    {
        Memory.MapType = MapPhysicalAddressTypeContiguousRange;
        Memory.ContiguousRange.Base.QuadPart = (LONGLONG)FirstPage << PAGE_SHIFT;
        Memory.ContiguousRange.Size = PageCount << PAGE_SHIFT;
    }
    return DxgkpRemapMap(Adapter->Remap, Owner, 1, &Memory, PageCount);
}

static
BOOLEAN
DxgkpRemapFind(
    _In_ PVOID VirtualAddress,
    _In_ BOOLEAN Remove,
    _Out_ PDXGK_REMAP_MAPPING Found)
{
    DXGK_REMAP_MAPPING Key = { VirtualAddress, 1, NULL, NULL };
    PDXGK_REMAP_MAPPING Mapping;
    BOOLEAN Removed;
    KIRQL Irql;

    KeAcquireSpinLock(&DxgkpRemapTableLock, &Irql);
    Mapping = RtlLookupElementGenericTableAvl(&DxgkpRemapTable, &Key);
    if (Mapping != NULL)
    {
        *Found = *Mapping;
        if (Remove)
        {
            Removed = RtlDeleteElementGenericTableAvl(&DxgkpRemapTable, &Key);
            ASSERT(Removed);
            DBG_UNREFERENCED_LOCAL_VARIABLE(Removed);
        }
    }
    KeReleaseSpinLock(&DxgkpRemapTableLock, Irql);
    return Mapping != NULL;
}

/* Before the memory is freed. Does nothing for memory of a card that uses physical addresses. */
VOID
DxgkRemapRelease(
    _In_opt_ PVOID VirtualAddress)
{
    DXGK_REMAP_MAPPING Mapping;
    NTSTATUS Status;

    if (VirtualAddress == NULL || ReadAcquire(&DxgkpRemapCount) == 0 || !DxgkpRemapFind(VirtualAddress, TRUE, &Mapping))
        return;

    ASSERT(KeGetCurrentIrql() <= APC_LEVEL);
    ASSERT(Mapping.Domain->References > 0);
    ExAcquireFastMutex(&DxgkpRemapMutex);
    Status = DxgkpRemapInterface.V2.UnmapLogicalRange(Mapping.Domain->Domain, Mapping.Range->FirstPage << PAGE_SHIFT, Mapping.Range->PageCount);
    ASSERT(NT_SUCCESS(Status));
    DBG_UNREFERENCED_LOCAL_VARIABLE(Status);
    DxgkRemapCoreFree(&Mapping.Domain->Space, Mapping.Range);
    ExReleaseFastMutex(&DxgkpRemapMutex);
    ExFreePoolWithTag(Mapping.Range, TAG_DXGK_REMAP);
    InterlockedDecrement(&DxgkpRemapCount);
    DxgkpRemapDereference(Mapping.Domain);
}

/* The address at which the card finds system memory */
PHYSICAL_ADDRESS
DxgkGetDeviceAddress(
    _In_opt_ PDXGKRNL_ADAPTER Adapter,
    _In_ PVOID VirtualAddress)
{
    DXGK_REMAP_MAPPING Mapping;
    PHYSICAL_ADDRESS Address;
    BOOLEAN Found;

    if (Adapter == NULL || Adapter->Remap == NULL)
        return MmGetPhysicalAddress(VirtualAddress);

    Address.QuadPart = 0;
    Found = DxgkpRemapFind(VirtualAddress, FALSE, &Mapping);
    ASSERT(Found);
    if (Found)
    {
        ASSERT(Mapping.Domain == Adapter->Remap);
        Address.QuadPart = (LONGLONG)(Mapping.Range->FirstPage << PAGE_SHIFT) + ((PUCHAR)VirtualAddress - Mapping.Start);
    }
    return Address;
}
