/*
 * PROJECT:     LiberNT WDDM tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tests a card that cannot reach all memory by itself, with and without an IOMMU
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "gpu.h"
#include <cfgmgr32.h>

/* DXGKQAITYPE_PHYSICAL_MEMORY_CAPS, DXGKQAITYPE_IOMMU_CAPS and the paging operations, which only kernel headers have */
#define QUERY_VISIBLE_MEMORY 34
#define QUERY_IOMMU 35
#define OPERATION_MAP_APERTURE 5
#define OPERATION_MAP_APERTURE_2 17

#define INTERRUPT_FIRST_PAGE 0xFEE00
#define INTERRUPT_END_PAGE 0xFEF00

/* The test machine has memory above 4 GB and a card that reaches less only with this option of its driver */
static ULONG VisibleBits(void)
{
    ULONG Bits = 47, Size = sizeof(Bits);

    RegGetValueW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Services\\wddmgpu", L"VisibleBits", RRF_RT_REG_DWORD, NULL, &Bits, &Size);
    return Bits;
}

static const TESTGPU_TRACE_RECORD *FindQuery(const CALLS *Calls, ULONG Type)
{
    ULONG Index;

    for (Index = 0; Index < Calls->Count; Index++)
    {
        if (Calls->Records[Index].Ddi == TestGpuQueryAdapterInfo && Calls->Records[Index].Arguments[0] == Type)
            return &Calls->Records[Index];
    }
    return NULL;
}

static void CheckMappings(const CALLS *Calls, ULONG Bits, BOOL Remapped)
{
    ULONG Index, Maps = 0;

    for (Index = 0; Index < Calls->Count; Index++)
    {
        const TESTGPU_TRACE_RECORD *Record = &Calls->Records[Index];
        ULONG64 First = Record->Arguments[5], End = First + Record->Arguments[3];

        if (Record->Ddi != TestGpuBuildPagingBuffer)
            continue;
        ok(Record->Arguments[0] != OPERATION_MAP_APERTURE, "Call %I64d maps an MDL\n", Record->Number);
        if (Record->Arguments[0] != OPERATION_MAP_APERTURE_2)
            continue;
        Maps++;
        if (!Remapped)
            continue;
        ok(Record->Arguments[4] == 1, "Call %I64d maps with flags %I64x\n", Record->Number, Record->Arguments[4]);
        ok(End <= 1ull << (Bits - 12), "Call %I64d maps pages %I64x to %I64x\n", Record->Number, First, End);
        ok(End <= INTERRUPT_FIRST_PAGE || First >= INTERRUPT_END_PAGE, "Call %I64d maps interrupts, pages %I64x to %I64x\n",
           Record->Number, First, End);
    }
    ok(Maps != 0, "Nothing was mapped into the aperture\n");
}

/* learn.microsoft.com, "IOMMU DMA remapping" */
START_TEST(remapping)
{
    const TESTGPU_TRACE_RECORD *Visible, *Iommu, *Start;
    ULONG Bits, State = 0, Problem = 0;
    BOOL Short, Remaps;
    DEVINST Device;
    CLIENT Client;
    CALLS Calls;
    GPU Gpu;

    ok(GpuInstall(), "The test GPU's driver was not installed\n");
    if (!FindDevice(&Device))
    {
        skip("The test GPU was not found\n");
        return;
    }
    Bits = VisibleBits();
    Short = Bits <= 32;
    Remaps = GetSystemFirmwareTable('ACPI', 'RAMD', NULL, 0) != 0;
    ok(CM_Get_DevNode_Status(&State, &Problem, Device, 0) == CR_SUCCESS, "The device has no status\n");
    if (Short && !Remaps)
    {
        ok((State & DN_HAS_PROBLEM) && Problem == CM_PROB_FAILED_POST_START, "The device has status %lx, problem %lu\n", State, Problem);
        ok(!GpuOpen(&Gpu), "A card that cannot reach all memory has an adapter\n");
        return;
    }
    ok(!(State & DN_HAS_PROBLEM), "The device has status %lx, problem %lu\n", State, Problem);
    if (!GpuOpen(&Gpu))
    {
        ok(FALSE, "The test GPU has no adapter\n");
        return;
    }
    Calls = GpuCalls(&Gpu, 1);
    Visible = FindQuery(&Calls, QUERY_VISIBLE_MEMORY);
    Iommu = FindQuery(&Calls, QUERY_IOMMU);
    Start = FindCall(&Calls, TestGpuStartDevice, 0);
    ok(Visible && Visible->Arguments[1] == 8, "The driver was not asked for the memory it reaches\n");
    ok(Iommu && Iommu->Arguments[1] == 4, "The driver was not asked for its use of an IOMMU\n");
    ok(Visible && Iommu && Start && Visible->Number < Iommu->Number && Iommu->Number < Start->Number,
       "The driver was asked in another order\n");
    FreeCalls(&Calls);

    if (CreateClient(&Client, &Gpu, 0))
    {
        RenderAndCheck(&Client, "remapped");
        DestroyClient(&Client);
    }
    Calls = GpuCalls(&Gpu, 1);
    CheckMappings(&Calls, Bits, Short);
    CheckCalls(&Calls);
    FreeCalls(&Calls);
    GpuClose(&Gpu);
}
