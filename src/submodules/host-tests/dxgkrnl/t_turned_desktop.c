/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     A turned path keeps the shape of its monitor, and what the desktop draws is turned on its way to the primary
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "drivers/directx/dxgkrnl/dxgkrnl_private.h"
#include <hostrt.h>

#include "drivers/directx/dxgkrnl/vidpn.c"
#include "drivers/directx/dxgkrnl/display_core.c"
#include "drivers/directx/dxgkrnl/present.c"

#define WIDTH 6
#define HEIGHT 4
#define PITCH 8
#define UNTOUCHED 0xEEEEEEEE

static DXGKRNL_ADAPTER Adapter;
static DXGKVMM_ALLOCATION Primary;
static ULONG Shown[HEIGHT * PITCH];

DPT_BANK g_DxgPresentTrace;
static POBJECT_TYPE EventType;
POBJECT_TYPE *ExEventObjectType = &EventType;

NTSTATUS DxgkVidMmMapAllocationCpu(PDXGKVMM_ALLOCATION Allocation, PVOID *Address)
{
    HOST_CHECK(Allocation == &Primary);
    *Address = Shown;
    return STATUS_SUCCESS;
}

static VOID CheckCopy(ULONG Turn)
{
    const ULONG Width = Turn & 1 ? HEIGHT : WIDTH, Height = Turn & 1 ? WIDTH : HEIGHT;
    DXGKRNL_SHARED_SURFACE_SNAPSHOT Surface;
    ULONG Desktop[WIDTH * WIDTH], X, Y, Column, Row, Wrong = 0;

    for (Row = 0; Row < Height; Row++)
    {
        for (Column = 0; Column < Width; Column++)
            Desktop[Row * Width + Column] = Row << 8 | Column;
    }
    RtlFillMemory(Shown, sizeof(Shown), 0xEE);
    RtlZeroMemory(&Surface, sizeof(Surface));
    Surface.PrimaryWidth = WIDTH;
    Surface.PrimaryHeight = HEIGHT;
    Surface.ShadowWidth = Width;
    Surface.ShadowHeight = Height;
    Surface.ShadowFb = Desktop;
    Surface.ShadowFbPitch = Width * sizeof(ULONG);
    Surface.ShadowFbSize = Width * Height * sizeof(ULONG);
    Surface.Turn = Turn;
    HOST_CHECK_MSG(DxgkpCopyShadowToSharedPrimary(&Adapter, &Primary, &Surface) == STATUS_SUCCESS, "turn %u is not copied", Turn);
    /* Where Windows 11 shows a desktop pixel on the monitor */
    for (Y = 0; Y < HEIGHT; Y++)
    {
        for (X = 0; X < PITCH; X++)
        {
            Column = Turn == 0 ? X : Turn == 1 ? HEIGHT - 1 - Y : Turn == 2 ? WIDTH - 1 - X : Y;
            Row = Turn == 0 ? Y : Turn == 1 ? X : Turn == 2 ? HEIGHT - 1 - Y : WIDTH - 1 - X;
            Wrong += Shown[Y * PITCH + X] != (X < WIDTH ? (Row << 8 | Column) : UNTOUCHED);
        }
    }
    HOST_CHECK_MSG(Wrong == 0, "turn %u shows %u wrong pixels", Turn, Wrong);
}

static VOID CheckPublishedTurns(VOID)
{
    PDXGKP_VIDPN VidPn = calloc(1, sizeof(*VidPn));
    D3DKMDT_VIDPN_PRESENT_PATH_TRANSFORMATION *Second;
    ULONG Turn;

    VidPn->Signature = DXGKP_VIDPN_SIGNATURE;
    VidPn->NumPaths = 3;
    VidPn->Paths[0].VidPnSourceId = 1;
    VidPn->Paths[1].VidPnSourceId = 0;
    VidPn->Paths[1].VidPnTargetId = 1;
    VidPn->Paths[2].VidPnSourceId = 1;
    VidPn->Paths[2].VidPnTargetId = 2;
    VidPn->Paths[2].ContentTransformation.Rotation = D3DKMDT_VPPR_IDENTITY;
    VidPn->Paths[1].ContentTransformation.Rotation = D3DKMDT_VPPR_UNPINNED;
    Second = &VidPn->Paths[0].ContentTransformation;
    Second->RotationSupport.Identity = Second->RotationSupport.Rotate90 = 1;
    Second->RotationSupport.Rotate180 = Second->RotationSupport.Rotate270 = 1;
    for (Turn = 0; Turn < 4; Turn++)
    {
        Second->Rotation = D3DKMDT_VPPR_IDENTITY + Turn;
        DxgkVidPnPublishVsyncTargetMap(&Adapter, (D3DKMDT_HVIDPN)VidPn);
        HOST_CHECK_MSG(DxgkVidPnSourceTurn(&Adapter, 1) == Turn, "turn %u is %u", Turn, DxgkVidPnSourceTurn(&Adapter, 1));
        HOST_CHECK_MSG(DxgkVidPnSourceTurn(&Adapter, 0) == 0, "turn %u turns the other source", Turn);
    }
    /* Its display hardware turns what the source holds */
    Second->RotationSupport.Identity = Second->RotationSupport.Rotate180 = Second->RotationSupport.Rotate270 = 0;
    Second->Rotation = D3DKMDT_VPPR_ROTATE90;
    DxgkVidPnPublishVsyncTargetMap(&Adapter, (D3DKMDT_HVIDPN)VidPn);
    HOST_CHECK(DxgkVidPnSourceTurn(&Adapter, 1) == 0);
    Second->RotationSupport.Identity = 1;
    DxgkVidPnPublishVsyncTargetMap(&Adapter, (D3DKMDT_HVIDPN)VidPn);
    HOST_CHECK(DxgkVidPnSourceTurn(&Adapter, 1) == 1);
    DxgkVidPnPublishVsyncTargetMap(&Adapter, NULL);
    HOST_CHECK(DxgkVidPnSourceTurn(&Adapter, 1) == 0);
    free(VidPn);
}

static DXGKP_DISPLAY_MODE_CACHE List(ULONG Count, UINT Support)
{
    DXGKP_DISPLAY_MODE_CACHE Cache;
    ULONG Index;

    RtlZeroMemory(&Cache, sizeof(Cache));
    Cache.Count = Cache.Capacity = Count;
    Cache.Entries = ExAllocatePoolWithTag(PagedPool, Count * sizeof(*Cache.Entries), TAG_DXGK_MODE);
    RtlZeroMemory(Cache.Entries, Count * sizeof(*Cache.Entries));
    for (Index = 0; Index < Count; Index++)
    {
        Cache.Entries[Index].Mode.Width = 1000 + Index;
        Cache.Entries[Index].Mode.Height = 700;
        Cache.Entries[Index].Mode.DisplayOrientation = D3DDDI_ROTATION_IDENTITY;
        Cache.Entries[Index].RotationSupport.Identity = Support & 1;
        Cache.Entries[Index].RotationSupport.Rotate90 = Support >> 1 & 1;
        Cache.Entries[Index].RotationSupport.Rotate180 = Support >> 2 & 1;
        Cache.Entries[Index].RotationSupport.Rotate270 = Support >> 3 & 1;
    }
    return Cache;
}

static VOID CheckList(ULONG Count, UINT Support, D3DKMDT_VIDPN_PRESENT_PATH_ROTATION Committed, PCSTR Expected)
{
    DXGKP_DISPLAY_MODE_CACHE Cache = List(Count, Support);
    ULONG Index, Per = (ULONG)strlen(Expected) / 2;

    HOST_CHECK(DxgkpListTurnedModes(&Cache, Committed) == STATUS_SUCCESS);
    HOST_CHECK_MSG(Cache.Count == Count * Per, "support %x: %u modes", Support, Cache.Count);
    for (Index = 0; Index < Cache.Count && Cache.Count == Count * Per; Index++)
    {
        CONST DXGKP_DISPLAY_MODE_ENTRY *Entry = &Cache.Entries[Index];

        HOST_CHECK_MSG(Entry->Mode.Width == 1000 + Index / Per && Entry->Mode.Height == 700, "support %x: mode %u is %ux%u", Support, Index,
                       Entry->Mode.Width, Entry->Mode.Height);
        HOST_CHECK_MSG(Entry->Rotation == Expected[Index % Per * 2] - '0' && Entry->Mode.DisplayOrientation == Expected[Index % Per * 2 + 1] - '0',
                       "support %x: mode %u has rotation %u and orientation %u", Support, Index, Entry->Rotation, Entry->Mode.DisplayOrientation);
    }
    ExFreePoolWithTag(Cache.Entries, TAG_DXGK_MODE);
}

static VOID CheckFullList(VOID)
{
    DXGKP_DISPLAY_MODE_CACHE Cache = List(2000, 0xF);
    ULONG Index, Sizes = 0;

    HOST_CHECK(DxgkpListTurnedModes(&Cache, D3DKMDT_VPPR_IDENTITY) == STATUS_SUCCESS);
    HOST_CHECK_MSG(Cache.Count <= DXGKP_DISPLAY_MODE_INDEX_MASK + 1, "%u modes have no index", Cache.Count);
    for (Index = 0; Index < Cache.Count; Index++)
        Sizes += Cache.Entries[Index].Rotation == D3DKMDT_VPPR_IDENTITY;
    HOST_CHECK_MSG(Sizes == 2000, "%u sizes are left", Sizes);
    ExFreePoolWithTag(Cache.Entries, TAG_DXGK_MODE);
}

int
main(void)
{
    ULONG Turn;

    Primary.Size = sizeof(Shown);
    for (Turn = 0; Turn < 4; Turn++)
        CheckCopy(Turn);
    CheckPublishedTurns();
    CheckList(3, 0xF, D3DKMDT_VPPR_IDENTITY, "11223344");
    CheckList(3, 0xF, D3DKMDT_VPPR_ROTATE90, "11223344");
    CheckList(3, 0x5, D3DKMDT_VPPR_IDENTITY, "1133");
    CheckList(3, 0x1, D3DKMDT_VPPR_IDENTITY, "11");
    CheckList(3, 0x0, D3DKMDT_VPPR_IDENTITY, "11");
    CheckList(3, 0x4, D3DKMDT_VPPR_ROTATE180, "33");
    CheckList(3, 0x1, D3DKMDT_VPPR_ROTATE270, "1144");
    /* A driver that turns the scanout shows an upright desktop through its own rotation */
    CheckList(3, 0x2, D3DKMDT_VPPR_ROTATE90, "21");
    CheckList(3, 0x8, D3DKMDT_VPPR_ROTATE270, "41");
    CheckFullList();
    return HOST_CHECK_DONE();
}
