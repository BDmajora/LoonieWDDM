/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     A display is enabled again when its mode left the mode list, and a refusal that can pass is tried again
 * COPYRIGHT:   Copyright 2026 Eitan Hadar <eitanhadar4@gmail.com>
 */

#include <ntifs.h>
#include "subsystems/win/win32k/gdi/eng/pdevobj.c"
#include "subsystems/win/win32k/drivers/displays/cdd/screen.c"
#include <hostrt.h>

#define MODE 0x2000

PMDEVOBJ gpmdev;

static VIDEO_MODE_INFORMATION List[2];
static ULONG ListCount, ValidMode, Refusals, FailedQuery, Committed, Presents, Remaps, Asserts;
static LONG Held;
static BOOL NoMemory, ResetFails;

VOID APIENTRY EngAcquireSemaphore(HSEMAPHORE Semaphore) { Held++; }
VOID APIENTRY EngReleaseSemaphore(HSEMAPHORE Semaphore) { Held--; }
VOID APIENTRY EngFreeMem(PVOID Memory) { ExFreePool(Memory); }
VOID RcddPresent(PRCDD_PDEV ppdev, const RECTL *Rect) { Presents++; }
VOID RcddRemapSurface(PRCDD_PDEV ppdev) { Remaps++; }
BOOL RcddInitHardwarePointer(PRCDD_PDEV ppdev) { return FALSE; }
PVOID NTAPI PsGetCurrentProcessWin32Process(VOID) { return NULL; }
const VOID *NTAPI RosWddmHandOverEngineInterface(VOID) { return NULL; }

PVOID APIENTRY
EngAllocMem(ULONG Flags, ULONG Size, ULONG Tag)
{
    if (NoMemory)
    {
        NoMemory = FALSE;
        return NULL;
    }
    return ExAllocatePoolZero(PagedPool, Size, Tag);
}

DWORD APIENTRY
EngDeviceIoControl(HANDLE Driver, DWORD Code, LPVOID In, DWORD InSize, LPVOID Out, DWORD OutSize, LPDWORD Returned)
{
    *Returned = 0;
    if (Code == IOCTL_VIDEO_QUERY_COLOR_CAPABILITIES)
        return ERROR_INVALID_FUNCTION;
    if (Code == FailedQuery)
    {
        FailedQuery = 0;
        return ERROR_INVALID_PARAMETER;
    }
    switch (Code)
    {
        case IOCTL_VIDEO_RESET_DEVICE:
            return ResetFails ? ERROR_INVALID_PARAMETER : ERROR_SUCCESS;

        case IOCTL_VIDEO_QUERY_NUM_AVAIL_MODES:
            ((PVIDEO_NUM_MODES)Out)->NumModes = ListCount;
            ((PVIDEO_NUM_MODES)Out)->ModeInformationLength = sizeof(List[0]);
            *Returned = sizeof(VIDEO_NUM_MODES);
            return ERROR_SUCCESS;

        case IOCTL_VIDEO_QUERY_AVAIL_MODES:
            HOST_CHECK(OutSize == ListCount * sizeof(List[0]));
            RtlCopyMemory(Out, List, OutSize);
            *Returned = OutSize;
            return ERROR_SUCCESS;
    }
    HOST_CHECK(Code == IOCTL_VIDEO_SET_CURRENT_MODE && InSize == sizeof(ULONG));
    if (*(PULONG)In != ValidMode)
        return ERROR_INVALID_PARAMETER;
    if (Refusals != 0)
    {
        Refusals--;
        return ERROR_INVALID_PARAMETER;
    }
    Committed = *(PULONG)In;
    return ERROR_SUCCESS;
}

static BOOL APIENTRY
AssertMode(DHPDEV dhpdev, BOOL Enable)
{
    BOOL Result = RcddAssertMode(dhpdev, Enable);

    if (++Asserts == 3 && !Result)
        HostFail("enabling the display is tried without end");
    return Result;
}

/* The display has the mode MODE of 1024x600; the list now has Count modes, the first one Mode of the given width */
static VOID
Enable(const char *Case, ULONG Mode, ULONG Count, ULONG Width, ULONG Refused, ULONG Query, BOOL Memory, BOOL Restored)
{
    ULONG Tries = 1 + (Query != 0 || !Memory || Refused == 2);
    static RCDD_PDEV Cdd;
    static PDEVOBJ Pdev;
    ULONG i;

    RtlZeroMemory(&Cdd, sizeof(Cdd));
    RtlZeroMemory(&Pdev, sizeof(Pdev));
    Cdd.ModeIndex = MODE;
    Cdd.ScreenWidth = 1024;
    Cdd.ScreenHeight = 600;
    Cdd.BitsPerPixel = 32;
    Pdev.flFlags = PDEV_DISABLED;
    Pdev.dhpdev = (DHPDEV)&Cdd;
    Pdev.pfn.AssertMode = AssertMode;
    RtlZeroMemory(List, sizeof(List));
    for (i = 0; i < RTL_NUMBER_OF(List); i++)
    {
        List[i].Length = sizeof(List[i]);
        List[i].ModeIndex = Mode + i;
        List[i].VisScreenWidth = i == 0 ? Width : 640;
        List[i].VisScreenHeight = 600;
        List[i].BitsPerPlane = 32;
        List[i].NumberOfPlanes = 1;
        List[i].AttributeFlags = VIDEO_MODE_GRAPHICS;
        List[i].ScreenStride = 4096;
    }
    ListCount = Count;
    ValidMode = Restored ? Mode : 0;
    Refusals = Refused;
    FailedQuery = Query;
    NoMemory = !Memory;
    Committed = Presents = Remaps = Asserts = 0;

    PDEVOBJ_vEnableDisplay(&Pdev);
    HOST_CHECK_MSG(Asserts == Tries, "%s: %u tries, expected %u", Case, Asserts, Tries);
    HOST_CHECK_MSG(!(Pdev.flFlags & PDEV_DISABLED), "%s: the display stays disabled", Case);
    HOST_CHECK_MSG(Committed == (Restored ? Mode : 0), "%s: mode %#x is set", Case, Committed);
    HOST_CHECK_MSG(Presents == (ULONG)Restored && Remaps == (ULONG)Restored, "%s: %u frames, %u mappings of the surface", Case, Presents, Remaps);
    PDEVOBJ_vEnableDisplay(&Pdev);
    HOST_CHECK_MSG(Asserts == Tries, "%s: an enabled display is enabled again", Case);

    if (!Restored)
    {
        ListCount = 2;
        List[0].VisScreenWidth = 1024;
        ValidMode = Mode;
        Pdev.flFlags |= PDEV_DISABLED;
        PDEVOBJ_vEnableDisplay(&Pdev);
        HOST_CHECK_MSG(Committed == Mode && Presents == 1 && Remaps == 1, "%s: a mode that came back to the list is set and shows the frame", Case);
    }
    HOST_CHECK(Held == 0);
    HOST_CHECK(HostPoolAllocations == HostPoolFrees);
}

/* The display starts at the listed rate Start, then the list has the rates First and Second */
static VOID
KeepRate(const char *Case, ULONG Start, ULONG Attributes, ULONG First, ULONG Second, ULONG SecondAttributes, ULONG Expected)
{
    static RCDD_PDEV Cdd;
    DEVMODEW Mode;
    GDIINFO Gdi;
    DEVINFO Dev;
    ULONG i;

    RtlZeroMemory(&Cdd, sizeof(Cdd));
    RtlZeroMemory(&Mode, sizeof(Mode));
    RtlZeroMemory(List, sizeof(List));
    for (i = 0; i < RTL_NUMBER_OF(List); i++)
    {
        List[i].Length = sizeof(List[i]);
        List[i].ModeIndex = MODE + i;
        List[i].VisScreenWidth = 1920;
        List[i].VisScreenHeight = 1080;
        List[i].BitsPerPlane = 32;
        List[i].NumberOfPlanes = 1;
        List[i].AttributeFlags = VIDEO_MODE_GRAPHICS | Attributes;
        List[i].ScreenStride = 7680;
        List[i].Frequency = Start;
    }
    ListCount = 1;
    Mode.dmSize = sizeof(Mode);
    Mode.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL | DM_DISPLAYFREQUENCY | DM_DISPLAYFLAGS;
    Mode.dmPelsWidth = 1920;
    Mode.dmPelsHeight = 1080;
    Mode.dmBitsPerPel = 32;
    Mode.dmDisplayFrequency = Start;
    Mode.dmDisplayFlags = (Attributes & VIDEO_MODE_INTERLACED) ? DM_INTERLACED : 0;
    NoMemory = FALSE;
    FailedQuery = Refusals = Committed = 0;
    HOST_CHECK_MSG(RcddInitScreenInfo(&Cdd, &Mode, &Gdi, &Dev), "%s: the mode is selected", Case);
    HOST_CHECK_MSG(Cdd.ModeIndex == MODE, "%s: mode %#x is selected", Case, Cdd.ModeIndex);

    ListCount = 2;
    List[0].ModeIndex = 0x3000;
    List[0].Frequency = First;
    List[0].AttributeFlags = VIDEO_MODE_GRAPHICS;
    List[1].ModeIndex = 0x3001;
    List[1].Frequency = Second;
    List[1].AttributeFlags = VIDEO_MODE_GRAPHICS | SecondAttributes;
    ValidMode = Expected;
    HOST_CHECK_MSG(RcddAssertMode((DHPDEV)&Cdd, TRUE), "%s: the display is enabled", Case);
    HOST_CHECK_MSG(Committed == Expected, "%s: mode %#x is set, expected %#x", Case, Committed, Expected);
}

int
main(void)
{
    static RCDD_PDEV Cdd;

    Enable("same list", MODE, 2, 1024, 0, 0, TRUE, TRUE);
    Enable("new list with the size", 0x3000, 2, 1024, 0, 0, TRUE, TRUE);
    Enable("same list, refused once", MODE, 2, 1024, 1, 0, TRUE, TRUE);
    Enable("same list, refused for a whole try", MODE, 2, 1024, 2, 0, TRUE, TRUE);
    Enable("refused, the number of modes is not read", MODE, 2, 1024, 1, IOCTL_VIDEO_QUERY_NUM_AVAIL_MODES, TRUE, TRUE);
    Enable("refused, the modes are not read", MODE, 2, 1024, 1, IOCTL_VIDEO_QUERY_AVAIL_MODES, TRUE, TRUE);
    Enable("refused, no memory for the modes", MODE, 2, 1024, 1, 0, FALSE, TRUE);
    Enable("new list without the size", 0x3000, 2, 1920, 0, 0, TRUE, FALSE);
    Enable("new list without the size, not read at first", 0x3000, 2, 1920, 0, IOCTL_VIDEO_QUERY_AVAIL_MODES, TRUE, FALSE);
    Enable("empty list", 0x3000, 0, 1920, 0, 0, TRUE, FALSE);

    KeepRate("a slower rate comes first", 144, 0, 60, 144, 0, 0x3001);
    KeepRate("the rate comes first", 144, 0, 144, 60, 0, 0x3000);
    KeepRate("a progressive mode comes first", 60, VIDEO_MODE_INTERLACED, 60, 60, VIDEO_MODE_INTERLACED, 0x3001);
    KeepRate("the rate left the list", 144, 0, 60, 120, 0, 0x3000);

    HOST_CHECK_MSG(RcddAssertMode((DHPDEV)&Cdd, FALSE), "the display is disabled");
    ResetFails = TRUE;
    HOST_CHECK_MSG(!RcddAssertMode((DHPDEV)&Cdd, FALSE), "a display that was not disabled is reported");
    return HOST_CHECK_DONE();
}
