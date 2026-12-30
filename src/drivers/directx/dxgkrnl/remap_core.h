/*
 * PROJECT:     LiberNT DirectX Graphics Kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Hands out the logical pages of a card behind an IOMMU
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#pragma once

#include <ntddk.h>

/* Writes to these addresses are interrupts and never reach the IOMMU's tables */
#define DXGK_REMAP_INTERRUPT_PAGE   0xFEE00ULL
#define DXGK_REMAP_INTERRUPT_PAGES  0x100ULL

/* Ranges start at a multiple of their size, up to the size of a large page */
#define DXGK_REMAP_MAXIMUM_ALIGNMENT 0x200ULL

typedef struct _DXGK_REMAP_RANGE
{
    LIST_ENTRY Link;
    ULONG64 FirstPage;
    ULONG64 PageCount;
} DXGK_REMAP_RANGE, *PDXGK_REMAP_RANGE;

typedef struct _DXGK_REMAP_SPACE
{
    /* From the highest range to the lowest */
    LIST_ENTRY Ranges;
    ULONG64 LimitPage;
    DXGK_REMAP_RANGE Interrupts;
} DXGK_REMAP_SPACE, *PDXGK_REMAP_SPACE;

VOID
DxgkRemapCoreInitialize(
    _Out_ PDXGK_REMAP_SPACE Space,
    _In_ ULONG64 HighestAddress);

/* Takes the highest free pages. Page 0 is never handed out. */
BOOLEAN
DxgkRemapCoreAllocate(
    _Inout_ PDXGK_REMAP_SPACE Space,
    _Out_ PDXGK_REMAP_RANGE Range,
    _In_ ULONG64 PageCount);

VOID
DxgkRemapCoreFree(
    _Inout_ PDXGK_REMAP_SPACE Space,
    _Inout_ PDXGK_REMAP_RANGE Range);
