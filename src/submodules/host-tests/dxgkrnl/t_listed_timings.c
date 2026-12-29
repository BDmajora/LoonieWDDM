/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     A monitor starts at the highest refresh rate that its base block lists for its own size
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "drivers/directx/dxgkrnl/vidpn.c"
#include <hostrt.h>

#define TARGET 7

typedef enum _PLACE { BaseBlock, StandardTiming, InterlacedTiming, OtherSize, BeyondLimits, Places } PLACE;

static const PCSTR PlaceName[] = { "base block", "standard timing", "interlaced timing", "other size", "beyond the limits" };
static DXGKRNL_ADAPTER Adapter;
static UCHAR Edid[128];

static VOID Seal(UCHAR *Block)
{
    UCHAR Sum = 0;
    ULONG i;

    for (i = 0; i < 127; i++)
        Sum += Block[i];
    Block[127] = (UCHAR)-Sum;
}

static VOID Detail(UCHAR *D, ULONG Width, ULONG Height, ULONG Rate, BOOLEAN Interlaced)
{
    ULONG Clock = (Width + 160) * (Height + 41) * Rate / 10000;

    D[0] = (UCHAR)Clock;
    D[1] = (UCHAR)(Clock >> 8);
    D[2] = (UCHAR)Width;
    D[3] = 160;
    D[4] = (UCHAR)(Width >> 8 << 4);
    D[5] = (UCHAR)Height;
    D[6] = 41;
    D[7] = (UCHAR)(Height >> 8 << 4);
    D[17] = Interlaced ? 0x80 : 0;
}

/* A 1920x1080 monitor that prefers 60 Hz and lists FastRate at Place */
static VOID BuildMonitor(PLACE Place, ULONG FastRate)
{
    static const UCHAR Header[8] = { 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00 };
    static const UCHAR Limits[10] = { 0, 0, 0, 0xFD, 0, 50, 70, 30, 160, 60 };

    RtlZeroMemory(Edid, sizeof(Edid));
    RtlCopyMemory(Edid, Header, sizeof(Header));
    Detail(&Edid[54], 1920, 1080, 60, FALSE);
    if (Place == StandardTiming)
    {
        Edid[38] = 1920 / 8 - 31;
        Edid[39] = 0xC0 | (120 - 60);
    }
    else
    {
        Detail(&Edid[108], Place == OtherSize ? 1280 : 1920, Place == OtherSize ? 720 : 1080, FastRate, Place == InterlacedTiming);
    }
    if (Place == BeyondLimits)
        RtlCopyMemory(&Edid[72], Limits, sizeof(Limits));
    Seal(Edid);
}

static VOID Offer(PDXGKP_VIDPN_TARGET_MODESET Set, ULONG Width, ULONG Height, ULONG Rate, BOOLEAN Preferred)
{
    D3DKMDT_VIDPN_TARGET_MODE *Mode = &Set->Modes[Set->NumModes++];

    RtlZeroMemory(Mode, sizeof(*Mode));
    Mode->Id = Set->NextModeId++;
    Mode->VideoSignalInfo.ActiveSize.cx = Mode->VideoSignalInfo.TotalSize.cx = Width;
    Mode->VideoSignalInfo.ActiveSize.cy = Mode->VideoSignalInfo.TotalSize.cy = Height;
    Mode->VideoSignalInfo.VSyncFreq.Numerator = Rate;
    Mode->VideoSignalInfo.VSyncFreq.Denominator = 1;
    Mode->VideoSignalInfo.PixelRate = Width * Height * Rate;
    Mode->VideoSignalInfo.ScanLineOrdering = D3DDDI_VSSLO_PROGRESSIVE;
    Mode->Preference = Preferred ? D3DKMDT_MP_PREFERRED : D3DKMDT_MP_NOTPREFERRED;
}

/* The driver's own timings replace those the EDID put into the target set, as its enumeration does */
static ULONG StartRate(PDXGKP_VIDPN VidPn, const ULONG *Rates, ULONG Count)
{
    PDXGKP_VIDPN_TARGET_MODESET Set = VidPn->TargetModeSets[0];
    SIZE_T Mode = 99;
    ULONG i;

    Set->NumModes = 0;
    for (i = 0; i < Count; i++)
        Offer(Set, 1920, 1080, Rates[i], Rates[i] == 60);
    Offer(Set, 1280, 720, 144, FALSE);
    if (!DxgkVidPnFindFasterListedMode(VidPn, TARGET, &Mode))
        return 0;
    HOST_CHECK(Mode < Set->NumModes);
    HOST_CHECK(Set->Modes[Mode].VideoSignalInfo.ActiveSize.cx == 1920);
    return Set->Modes[Mode].VideoSignalInfo.VSyncFreq.Numerator;
}

int
main(void)
{
    static const ULONG Offered[] = { 60, 75, 120, 144, 165 }, Slow[] = { 60, 75 };
    PDXGKP_VIDPN VidPn = DxgkpAllocateVidPn(&Adapter, 1);
    CONST D3DKMDT_VIDEO_SIGNAL_INFO *Preferred;
    ULONG Rate, Expected;
    PLACE Place;

    VidPn->NumSources = VidPn->NumTargets = 1;
    VidPn->SourceModeSets[0] = DxgkpAllocateSourceModeSet(VidPn, 0);
    VidPn->TargetModeSets[0] = DxgkpAllocateTargetModeSet(VidPn, TARGET);
    VidPn->MonitorModeSets[0] = DxgkpAllocateMonitorModeSet(VidPn, TARGET);
    HOST_CHECK(DxgkVidPnTargetIndexFromId(VidPn, TARGET) == 0);
    for (Place = BaseBlock; Place < Places; Place++)
    {
        Expected = Place == BaseBlock ? 144 : 0;
        BuildMonitor(Place, 144);
        HOST_CHECK(DxgkpAddEdidPreferredModes(VidPn, TARGET, Edid) == STATUS_SUCCESS);
        Rate = StartRate(VidPn, Offered, RTL_NUMBER_OF(Offered));
        HOST_CHECK_MSG(Rate == Expected, "%s: starts at %u Hz", PlaceName[Place], Rate);
        Rate = StartRate(VidPn, Slow, RTL_NUMBER_OF(Slow));
        HOST_CHECK_MSG(Rate == 0, "%s: starts at %u Hz, which the monitor does not list", PlaceName[Place], Rate);
        Preferred = DxgkVidPnQueryTargetMonitorPreferredTiming(VidPn, TARGET);
        HOST_CHECK(Preferred != NULL && Preferred->ActiveSize.cx == 1920 && DxgkpRoundedRate(&Preferred->VSyncFreq) == 60);

        /* Another monitor on the same output */
        BuildMonitor(BaseBlock, 75);
        HOST_CHECK(DxgkpAddEdidPreferredModes(VidPn, TARGET, Edid) == STATUS_SUCCESS);
        Rate = StartRate(VidPn, Offered, RTL_NUMBER_OF(Offered));
        HOST_CHECK_MSG(Rate == 75, "%s: the next monitor starts at %u Hz", PlaceName[Place], Rate);
    }
    return HOST_CHECK_DONE();
}
