/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Displays change one layout after the other, and a display that returns takes its remembered layout
 * COPYRIGHT:   Copyright 2026 Eitan Hadar <eitanhadar4@gmail.com>
 */

#include <ntifs.h>
#include "subsystems/win/win32k/user/ntuser/display.c"
#include <hostrt.h>
#include "win32k_displays.h"

static LONG SecondResult;
static BOOL SecondStartedLate;

NTSTATUS NTAPI RegOpenKey(LPCWSTR Name, PHKEY Key) { return STATUS_OBJECT_NAME_NOT_FOUND; }

static VOID Store(STORED_DISPLAY *Stored, ULONG Index, LONG x, LONG y, ULONG Width, ULONG Height)
{
    RtlZeroMemory(Stored, sizeof(*Stored));
    Stored->pGraphicsDevice = &Devices[Index];
    Stored->bAttach = TRUE;
    Stored->dm.dmSize = sizeof(Stored->dm);
    Stored->dm.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_POSITION;
    Stored->dm.dmPelsWidth = Width;
    Stored->dm.dmPelsHeight = Height;
    Stored->dm.dmPosition.x = x;
    Stored->dm.dmPosition.y = y;
}

static VOID SecondChange(VOID)
{
    STORED_DISPLAY Stored[2];

    Unlocked = NULL;
    SecondStartedLate = gpmdev->cDev == 2 && DesktopDisplay(0)->pdmwDev->dmPelsWidth == 1024;
    Store(&Stored[0], 0, 0, 0, 1280, 800);
    Store(&Stored[1], 1, 1280, 0, 1024, 768);
    SecondResult = UserApplyDisplaySettings(Stored, 2, 0, NULL);
}

static VOID TestChangeOrder(VOID)
{
    STORED_DISPLAY Stored[2];

    StartDesktop(1);
    Store(&Stored[0], 0, 0, 0, 1024, 768);
    Store(&Stored[1], 1, 1024, 0, 1024, 768);
    HOST_CHECK(UserApplyDisplaySettings(Stored, 2, 0, NULL) == DISP_CHANGE_SUCCESSFUL);
    HOST_CHECK(gpmdev->cDev == 2);
    HOST_CHECK_MSG(Broadcasts == 1, "a display joins and another changes with %u WM_DISPLAYCHANGE, not one", Broadcasts);
    CheckNothingHeld();

    StartDesktop(1);
    SecondResult = DISP_CHANGE_FAILED;
    Unlocked = SecondChange;
    HOST_CHECK(UserApplyDisplaySettings(Stored, 2, 0, NULL) == DISP_CHANGE_SUCCESSFUL);
    HOST_CHECK(Unlocked == NULL);
    HOST_CHECK(SecondResult == DISP_CHANGE_SUCCESSFUL);
    HOST_CHECK_MSG(SecondStartedLate, "the second change started before the first one had changed all its displays");
    HOST_CHECK_MSG(Broadcasts == 2, "two changes sent WM_DISPLAYCHANGE %u times", Broadcasts);
    HOST_CHECK(DesktopDisplay(0)->pdmwDev->dmPelsWidth == 1280 && DesktopDisplay(1)->pdmwDev->dmPosition.x == 1280);
    CheckNothingHeld();
}

static LONG SupplyLayout(ULONG Width, ULONG Height)
{
    DISPLAYCONFIG_PATH_INFO Paths[2] = { 0 };
    DISPLAYCONFIG_MODE_INFO ModeInfos[2] = { 0 };
    ULONG i;

    for (i = 0; i < 2; i++)
    {
        Paths[i].flags = DISPLAYCONFIG_PATH_ACTIVE;
        Paths[i].sourceInfo.adapterId.LowPart = 7;
        Paths[i].sourceInfo.id = i;
        Paths[i].sourceInfo.modeInfoIdx = i;
        ModeInfos[i].infoType = DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE;
        ModeInfos[i].sourceMode.width = i == 0 ? Width : 1024;
        ModeInfos[i].sourceMode.height = i == 0 ? Height : 768;
        ModeInfos[i].sourceMode.position.x = i == 0 ? 0 : (LONG)Width;
        ModeInfos[i].sourceMode.pixelFormat = DISPLAYCONFIG_PIXELFORMAT_32BPP;
    }
    return UserSetSuppliedDisplayConfig(2, Paths, 2, ModeInfos, SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG);
}

static VOID TestSuppliedLayout(VOID)
{
    StartDesktop(2);
    HOST_CHECK(SupplyLayout(1024, 768) == ERROR_SUCCESS);
    HOST_CHECK(DesktopDisplay(0)->pdmwDev->dmPelsWidth == 1024 && DesktopDisplay(1)->pdmwDev->dmPosition.x == 1024);
    HOST_CHECK_MSG(SupplyLayout(999, 777) == ERROR_BAD_CONFIGURATION, "a layout with a mode no display lists");
    FailSwitch = TRUE;
    HOST_CHECK_MSG(SupplyLayout(1280, 800) == ERROR_GEN_FAILURE, "a layout whose switch failed");
    FailSwitch = FALSE;
    HOST_CHECK(DesktopDisplay(0)->pdmwDev->dmPelsWidth == 1024);
    CheckNothingHeld();
}

static VOID TestRecall(ULONG Width, ULONG Height, BOOL Recalled)
{
    STORED_DISPLAY Stored[2];
    PUSER_DISPLAY_LAYOUT Layout = ExAllocatePoolZero(PagedPool, sizeof(*Layout), USERTAG_DISPLAYINFO);
    PGRAPHICS_DEVICE Main;

    StartDesktop(1);
    Layout->cDisplays = 2;
    Layout->iMain = 1;
    wcscpy(Layout->aDisplay[0].szWinDeviceName, Devices[0].szWinDeviceName);
    wcscpy(Layout->aDisplay[1].szWinDeviceName, Devices[1].szWinDeviceName);
    Store(&Stored[0], 0, -1280, 40, 1280, 800);
    Layout->aDisplay[0].dm = Stored[0].dm;
    Store(&Stored[1], 1, 0, 0, Width, Height);
    Layout->aDisplay[1].dm = Stored[1].dm;
    gapDisplayLayouts[3] = Layout;

    Store(&Stored[0], 0, 0, 0, 1280, 800);
    Store(&Stored[1], 1, 1280, 0, 1024, 768);
    Main = UserRecallDisplayLayout(Stored, 2);
    gapDisplayLayouts[3] = NULL;
    ExFreePoolWithTag(Layout, USERTAG_DISPLAYINFO);
    if (Recalled)
    {
        HOST_CHECK_MSG(Main == &Devices[1], "the display that was the main one is main again");
        HOST_CHECK(Stored[1].dm.dmPelsWidth == Width && Stored[1].dm.dmPelsHeight == Height);
        HOST_CHECK(Stored[0].dm.dmPosition.x == -1280 && Stored[0].dm.dmPosition.y == 40);
    }
    else
    {
        HOST_CHECK_MSG(Main == NULL, "a monitor without the mode gets no remembered layout");
        HOST_CHECK(Stored[1].dm.dmPelsWidth == 1024 && Stored[1].dm.dmPelsHeight == 768);
        HOST_CHECK(Stored[0].dm.dmPosition.x == 0 && Stored[0].dm.dmPosition.y == 0);
    }
    CheckNothingHeld();
}

static VOID AddRate(ULONG Index, ULONG Width, ULONG Height, ULONG Rate)
{
    AddMode(Index, Width, Height);
    Modes[Index][ModeCounts[Index] - 1].dmDisplayFrequency = Rate;
}

static LONG SupplyDuplicate(ULONG Rate)
{
    DISPLAYCONFIG_PATH_INFO Paths[2] = { 0 };
    DISPLAYCONFIG_MODE_INFO ModeInfos[4] = { 0 };
    ULONG i;

    for (i = 0; i < 2; i++)
    {
        Paths[i].flags = DISPLAYCONFIG_PATH_ACTIVE;
        Paths[i].sourceInfo.adapterId.LowPart = 7;
        Paths[i].sourceInfo.id = i;
        Paths[i].sourceInfo.modeInfoIdx = i;
        Paths[i].targetInfo.modeInfoIdx = i + 2;
        ModeInfos[i].infoType = DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE;
        ModeInfos[i].sourceMode.width = 1024;
        ModeInfos[i].sourceMode.height = 768;
        ModeInfos[i].sourceMode.pixelFormat = DISPLAYCONFIG_PIXELFORMAT_32BPP;
        ModeInfos[i + 2].infoType = DISPLAYCONFIG_MODE_INFO_TYPE_TARGET;
        ModeInfos[i + 2].targetMode.targetVideoSignalInfo.vSyncFreq.Numerator = (i == 0 ? Rate : 60) * 1000;
        ModeInfos[i + 2].targetMode.targetVideoSignalInfo.vSyncFreq.Denominator = 1000;
    }
    return UserSetSuppliedDisplayConfig(2, Paths, 4, ModeInfos, SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG);
}

/* The faster monitor keeps its rate and is the only display; the other one shows it from a source that left the desktop */
static VOID CheckCloned(const char *When, BOOL Cloned)
{
    HOST_CHECK_MSG((DesktopDisplay(1) == NULL) == Cloned, "%s: the clone has a display: %u", When, DesktopDisplay(1) != NULL);
    HOST_CHECK_MSG(CloneOf[1] == (Cloned ? 0 : DXGK_SOURCE_CLONES_NONE), "%s: source 1 clones %u", When, CloneOf[1]);
    HOST_CHECK(Devices[1].ulCloneOf == Cloned);
    HOST_CHECK(SourceOn[1] == !Cloned);
    HOST_CHECK_MSG(DesktopDisplay(0)->pdmwDev->dmDisplayFrequency == 144, "%s: the display runs at %u Hz", When,
                   DesktopDisplay(0)->pdmwDev->dmDisplayFrequency);
    CheckNothingHeld();
}

static VOID StartRates(VOID)
{
    StartDesktop(2);
    SetMode(&Pdevs[0], &Modes[0][2]);
    Pdevs[0].pdmwDev->dmFields |= DM_POSITION;
    Pdevs[1].pdmwDev->dmPosition.x = 1024;
}

static VOID TestClone(VOID)
{
    ClonedDisplays = 2;
    StartRates();
    HOST_CHECK(SupplyDuplicate(144) == ERROR_SUCCESS);
    CheckCloned("supplied", TRUE);
    HOST_CHECK(SupplyDuplicate(144) == ERROR_SUCCESS);
    CheckCloned("supplied again", TRUE);
    HOST_CHECK(UserSetSpanningTopology(SDC_TOPOLOGY_EXTEND, TRUE, FALSE) == ERROR_SUCCESS);
    CheckCloned("extended", FALSE);
    HOST_CHECK(UserSetSpanningTopology(SDC_TOPOLOGY_CLONE, TRUE, FALSE) == ERROR_SUCCESS);
    CheckCloned("the clone topology", TRUE);
    HOST_CHECK(UserSetSpanningTopology(SDC_TOPOLOGY_INTERNAL, TRUE, FALSE) == ERROR_SUCCESS);
    HOST_CHECK_MSG(gpmdev->cDev == 1 && Devices[1].ulCloneOf == 0 && CloneOf[1] == DXGK_SOURCE_CLONES_NONE, "the first monitor alone: a clone stays");

    ClonedDisplays = 0;
    StartRates();
    HOST_CHECK(SupplyDuplicate(144) == ERROR_SUCCESS);
    CheckCloned("an adapter that cannot clone", FALSE);
    HOST_CHECK(DesktopDisplay(1)->pdmwDev->dmPosition.x == 0);
}

int main(void)
{
    AddMode(0, 1280, 800);
    AddMode(0, 1024, 768);
    AddMode(1, 1024, 768);
    AddMode(1, 1152, 864);
    AddRate(0, 1024, 768, 144);

    TestChangeOrder();
    TestSuppliedLayout();
    TestRecall(1152, 864, TRUE);
    TestRecall(800, 600, FALSE);
    TestClone();
    return HOST_CHECK_DONE();
}
