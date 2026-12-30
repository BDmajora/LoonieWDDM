/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The logical pages of a card behind an IOMMU never overlap, reach too far or hit interrupts
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "drivers/directx/dxgkrnl/remap_core.c"
#include <hostrt.h>

#define RANGES 0x400

static DXGK_REMAP_RANGE Ranges[RANGES];
static BOOLEAN Used[RANGES];

static void CheckSpace(const DXGK_REMAP_SPACE *Space, ULONG Expected)
{
    ULONG64 Above = Space->LimitPage;
    PLIST_ENTRY Link;
    ULONG Count = 0;

    for (Link = Space->Ranges.Flink; Link != &Space->Ranges; Link = Link->Flink, Count++)
    {
        DXGK_REMAP_RANGE *Range = CONTAINING_RECORD(Link, DXGK_REMAP_RANGE, Link);

        HOST_CHECK(Range->PageCount != 0 && Range->FirstPage != 0);
        if (Range != &Space->Interrupts || Range->FirstPage < Space->LimitPage)
            HOST_CHECK_MSG(Range->FirstPage + Range->PageCount <= Above, "ranges overlap or pass the limit");
        Above = min(Above, Range->FirstPage);
    }
    HOST_CHECK(Count == Expected + 1);
}

int main(void)
{
    DXGK_REMAP_RANGE First, Second, Third, Fourth;
    DXGK_REMAP_SPACE Space;
    ULONG Seed = 1, Step, Index, Count = 0;

    DxgkRemapCoreInitialize(&Space, 0xFFFFFFFF);
    HOST_CHECK(Space.LimitPage == 0x100000);
    HOST_CHECK(DxgkRemapCoreAllocate(&Space, &First, 1) && First.FirstPage == 0xFFFFF);
    HOST_CHECK_MSG(DxgkRemapCoreAllocate(&Space, &Second, 0x258) && Second.FirstPage == 0xFFC00, "large ranges start at large pages");
    HOST_CHECK_MSG(DxgkRemapCoreAllocate(&Space, &Third, 0x1000) && Third.FirstPage == 0xFDE00, "interrupts are left out");
    HOST_CHECK_MSG(DxgkRemapCoreAllocate(&Space, &Fourth, 0x20) && Fourth.FirstPage == 0xFFFC0, "gaps are used");
    CheckSpace(&Space, 4);
    DxgkRemapCoreFree(&Space, &Second);
    HOST_CHECK(DxgkRemapCoreAllocate(&Space, &Second, 0x258) && Second.FirstPage == 0xFFC00);
    HOST_CHECK(!DxgkRemapCoreAllocate(&Space, &Ranges[0], 0x100000));
    HOST_CHECK(!DxgkRemapCoreAllocate(&Space, &Ranges[0], MAXULONG64));
    CheckSpace(&Space, 4);

    DxgkRemapCoreInitialize(&Space, 0x3FFF);
    HOST_CHECK(DxgkRemapCoreAllocate(&Space, &First, 2) && First.FirstPage == 2);
    HOST_CHECK(DxgkRemapCoreAllocate(&Space, &Second, 1) && Second.FirstPage == 1);
    HOST_CHECK_MSG(!DxgkRemapCoreAllocate(&Space, &Third, 1), "page 0 is no address");
    CheckSpace(&Space, 2);

    DxgkRemapCoreInitialize(&Space, MAXULONG64);
    HOST_CHECK(DxgkRemapCoreAllocate(&Space, &First, 1) && First.FirstPage == (MAXULONG64 >> PAGE_SHIFT));

    DxgkRemapCoreInitialize(&Space, 0xFFFFFFFF);
    for (Step = 0; Step < 0x4000; Step++)
    {
        Seed = Seed * 1103515245 + 12345;
        Index = (Seed >> 8) % RANGES;
        if (Used[Index])
        {
            DxgkRemapCoreFree(&Space, &Ranges[Index]);
            Used[Index] = FALSE;
            Count--;
        }
        else if (DxgkRemapCoreAllocate(&Space, &Ranges[Index], 1 + (Seed >> 20) % 0x900))
        {
            HOST_CHECK(Ranges[Index].FirstPage % min(Ranges[Index].PageCount, 0x200) == 0 || (Ranges[Index].PageCount & (Ranges[Index].PageCount - 1)) != 0);
            Used[Index] = TRUE;
            Count++;
        }
        if (Step % 0x100 == 0)
            CheckSpace(&Space, Count);
    }
    CheckSpace(&Space, Count);
    return HOST_CHECK_DONE();
}
