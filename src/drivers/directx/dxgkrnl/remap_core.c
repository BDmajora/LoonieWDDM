/*
 * PROJECT:     LiberNT DirectX Graphics Kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Hands out the logical pages of a card behind an IOMMU
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "remap_core.h"

VOID
DxgkRemapCoreInitialize(
    _Out_ PDXGK_REMAP_SPACE Space,
    _In_ ULONG64 HighestAddress)
{
    ASSERT(Space != NULL);

    InitializeListHead(&Space->Ranges);
    Space->LimitPage = HighestAddress == MAXULONG64 ? 1ULL << (64 - PAGE_SHIFT) : (HighestAddress + 1) >> PAGE_SHIFT;
    Space->Interrupts.FirstPage = DXGK_REMAP_INTERRUPT_PAGE;
    Space->Interrupts.PageCount = DXGK_REMAP_INTERRUPT_PAGES;
    InsertHeadList(&Space->Ranges, &Space->Interrupts.Link);
}

BOOLEAN
DxgkRemapCoreAllocate(
    _Inout_ PDXGK_REMAP_SPACE Space,
    _Out_ PDXGK_REMAP_RANGE Range,
    _In_ ULONG64 PageCount)
{
    ULONG64 Alignment = 1, End = Space->LimitPage, First;
    PLIST_ENTRY Next = Space->Ranges.Flink;
    PDXGK_REMAP_RANGE Below = NULL;

    ASSERT(PageCount != 0);

    while (Alignment < PageCount && Alignment < DXGK_REMAP_MAXIMUM_ALIGNMENT)
        Alignment <<= 1;

    for (;;)
    {
        Below = Next != &Space->Ranges ? CONTAINING_RECORD(Next, DXGK_REMAP_RANGE, Link) : NULL;
        ASSERT(Below == NULL || Below->PageCount != 0);
        if (End > PageCount)
        {
            First = (End - PageCount) & ~(Alignment - 1);
            if (First != 0 && (Below == NULL || First >= Below->FirstPage + Below->PageCount))
                break;
        }
        if (Below == NULL)
            return FALSE;
        ASSERT(End >= Below->FirstPage + Below->PageCount || End == Space->LimitPage);
        End = min(End, Below->FirstPage);
        Next = Next->Flink;
    }

    Range->FirstPage = First;
    Range->PageCount = PageCount;
    ASSERT(Range->FirstPage + Range->PageCount <= Space->LimitPage);
    InsertTailList(Next, &Range->Link);
    return TRUE;
}

VOID
DxgkRemapCoreFree(
    _Inout_ PDXGK_REMAP_SPACE Space,
    _Inout_ PDXGK_REMAP_RANGE Range)
{
    ASSERT(Range != &Space->Interrupts);
    ASSERT(!IsListEmpty(&Space->Ranges));
    DBG_UNREFERENCED_PARAMETER(Space);

    RemoveEntryList(&Range->Link);
    Range->PageCount = 0;
}
