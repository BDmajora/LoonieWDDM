/*
 * PROJECT:     LiberNT WDDM tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Each monitor's taskbar goes below a window that covers the monitor and comes back
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "gpu.h"

#define CLASS L"LiberNT taskbar test"

typedef struct _OTHER
{
    DWORD Style, ExStyle;
    BOOL Activate;
    RECT Rect;
    HWND Window;
    HANDLE Thread, Ready, Close;
} OTHER;

static HWND Main, Second;
static RECT Monitor[2];

static void PumpUntil(HANDLE Event)
{
    MSG Message;

    while (MsgWaitForMultipleObjects(1, &Event, FALSE, INFINITE, QS_ALLINPUT) != WAIT_OBJECT_0)
    {
        while (PeekMessageW(&Message, NULL, 0, 0, PM_REMOVE))
            DispatchMessageW(&Message);
    }
}

static BOOL OnTop(HWND Taskbar)
{
    return (GetWindowLongW(Taskbar, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
}

/* Only a missing change keeps this waiting */
static void Expect(const char *What, BOOL MainOnTop, BOOL SecondOnTop)
{
    MSG Message;

    printf("%s: expecting the main taskbar %s, the second one %s\n", What, MainOnTop ? "on top" : "below", SecondOnTop ? "on top" : "below");
    fflush(stdout);
    while (OnTop(Main) != MainOnTop || OnTop(Second) != SecondOnTop)
    {
        while (PeekMessageW(&Message, NULL, 0, 0, PM_REMOVE))
            DispatchMessageW(&Message);
        SwitchToThread();
    }
    ok(TRUE, "%s\n", What);
}

static HWND CreateTestWindow(DWORD ExStyle, DWORD Style, const RECT *Rect, BOOL Activate)
{
    HWND Window = CreateWindowExW(ExStyle, CLASS, NULL, Style, Rect->left, Rect->top, Rect->right - Rect->left, Rect->bottom - Rect->top,
                                  NULL, NULL, NULL, NULL);

    ok(Window != NULL, "Creating a window failed: %lu\n", GetLastError());
    ShowWindow(Window, Style & WS_MAXIMIZE ? SW_SHOWMAXIMIZED : Activate ? SW_SHOW : SW_SHOWNOACTIVATE);
    if (Activate)
        SetForegroundWindow(Window);
    return Window;
}

static DWORD WINAPI OtherThread(void *Context)
{
    OTHER *Other = Context;

    Other->Window = CreateTestWindow(Other->ExStyle, Other->Style, &Other->Rect, Other->Activate);
    SetEvent(Other->Ready);
    PumpUntil(Other->Close);
    DestroyWindow(Other->Window);
    return 0;
}

/* A window like one of another program: of a thread that covers no monitor */
static void OpenOther(OTHER *Other, ULONG Head, DWORD ExStyle, DWORD Style, BOOL Activate)
{
    ZeroMemory(Other, sizeof(*Other));
    Other->ExStyle = ExStyle;
    Other->Style = Style;
    Other->Activate = Activate;
    SetRect(&Other->Rect, 40, 40, 340, 240);
    OffsetRect(&Other->Rect, Monitor[Head].left, Monitor[Head].top);
    Other->Ready = CreateEventW(NULL, TRUE, FALSE, NULL);
    Other->Close = CreateEventW(NULL, TRUE, FALSE, NULL);
    Other->Thread = CreateThread(NULL, 0, OtherThread, Other, 0, NULL);
    PumpUntil(Other->Ready);
}

static void CloseOther(OTHER *Other)
{
    SetEvent(Other->Close);
    PumpUntil(Other->Thread);
    CloseHandle(Other->Thread);
    CloseHandle(Other->Ready);
    CloseHandle(Other->Close);
}

/* The taskbars follow the windows in order, so the main one's change shows that the window before is dealt with too */
static void ExpectStaysBelow(const char *What)
{
    HWND Window = CreateTestWindow(0, WS_POPUP, &Monitor[0], TRUE);

    Expect(What, FALSE, FALSE);
    DestroyWindow(Window);
    Expect(What, TRUE, FALSE);
}

static void test_covered(void)
{
    static const struct
    {
        const char *Name;
        DWORD ExStyle;
        BOOL Activate;
    } Kinds[] =
    {
        {"active", 0, TRUE},
        {"never active", 0, FALSE},
        {"always on top", WS_EX_TOPMOST, TRUE},
        {"tool window", WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, FALSE},
    };
    HWND Window;
    ULONG Index;
    RECT Both;

    for (Index = 0; Index < ARRAYSIZE(Kinds); Index++)
    {
        Window = CreateTestWindow(Kinds[Index].ExStyle, WS_POPUP, &Monitor[1], Kinds[Index].Activate);
        Expect(Kinds[Index].Name, TRUE, FALSE);
        ShowWindow(Window, SW_HIDE);
        Expect("hidden", TRUE, TRUE);
        DestroyWindow(Window);
        Window = CreateTestWindow(Kinds[Index].ExStyle, WS_POPUP, &Monitor[0], Kinds[Index].Activate);
        Expect(Kinds[Index].Name, FALSE, TRUE);
        DestroyWindow(Window);
        Expect("destroyed", TRUE, TRUE);
    }

    Window = CreateTestWindow(0, WS_POPUP, &Monitor[1], TRUE);
    Expect("covered again", TRUE, FALSE);
    SetWindowPos(Window, NULL, Monitor[1].left, Monitor[1].top, Monitor[1].right - Monitor[1].left, Monitor[1].bottom - Monitor[1].top - 1,
                 SWP_NOZORDER | SWP_NOACTIVATE);
    Expect("one line short", TRUE, TRUE);
    SetWindowPos(Window, NULL, Monitor[1].left - 5, Monitor[1].top - 5, Monitor[1].right - Monitor[1].left + 10,
                 Monitor[1].bottom - Monitor[1].top + 10, SWP_NOZORDER | SWP_NOACTIVATE);
    Expect("larger than the monitor", TRUE, FALSE);
    UnionRect(&Both, &Monitor[0], &Monitor[1]);
    SetWindowPos(Window, NULL, Both.left, Both.top, Both.right - Both.left, Both.bottom - Both.top, SWP_NOZORDER | SWP_NOACTIVATE);
    Expect("over both monitors", FALSE, FALSE);
    SetWindowPos(Window, NULL, Monitor[0].left, Monitor[0].top, Monitor[0].right - Monitor[0].left, Monitor[0].bottom - Monitor[0].top,
                 SWP_NOZORDER | SWP_NOACTIVATE);
    Expect("moved to the main monitor", FALSE, TRUE);
    SetWindowPos(Window, NULL, Monitor[1].left, Monitor[1].top, Monitor[1].right - Monitor[1].left, Monitor[1].bottom - Monitor[1].top,
                 SWP_NOZORDER | SWP_NOACTIVATE);
    Expect("moved to the second monitor", TRUE, FALSE);
    ShowWindow(Window, SW_MINIMIZE);
    Expect("minimized", TRUE, TRUE);
    ShowWindow(Window, SW_RESTORE);
    Expect("restored", TRUE, FALSE);
    DestroyWindow(Window);
    Expect("destroyed", TRUE, TRUE);
}

static void test_in_front(void)
{
    static const struct
    {
        const char *Name;
        DWORD ExStyle;
        BOOL Activate;
    } Ignored[] =
    {
        {"small always-on-top window", WS_EX_TOPMOST, FALSE},
        {"small tool window always on top", WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, FALSE},
        {"small tool window", WS_EX_TOOLWINDOW, FALSE},
        {"active small tool window", WS_EX_TOOLWINDOW, TRUE},
    };
    HWND Window, Small;
    OTHER Other;
    ULONG Index;

    Window = CreateTestWindow(0, WS_POPUP, &Monitor[1], TRUE);
    Expect("covered", TRUE, FALSE);
    ExpectStaysBelow("both monitors covered");

    OpenOther(&Other, 0, 0, WS_OVERLAPPEDWINDOW | WS_MAXIMIZE, TRUE);
    ExpectStaysBelow("another window active on the main monitor");
    CloseOther(&Other);

    for (Index = 0; Index < ARRAYSIZE(Ignored); Index++)
    {
        OpenOther(&Other, 1, Ignored[Index].ExStyle, WS_POPUP, Ignored[Index].Activate);
        ExpectStaysBelow(Ignored[Index].Name);
        CloseOther(&Other);
    }

    Small = CreateTestWindow(0, WS_OVERLAPPEDWINDOW, &Other.Rect, TRUE);
    ExpectStaysBelow("small window of the same thread");
    DestroyWindow(Small);

    OpenOther(&Other, 1, 0, WS_OVERLAPPEDWINDOW | WS_MAXIMIZE, TRUE);
    Expect("maximized window in front", TRUE, TRUE);
    CloseOther(&Other);
    Expect("maximized window closed", TRUE, FALSE);

    OpenOther(&Other, 1, 0, WS_OVERLAPPEDWINDOW, FALSE);
    Expect("small window in front, not active", TRUE, TRUE);
    SetForegroundWindow(Other.Window);
    SetForegroundWindow(Window);
    Expect("covering window active", TRUE, FALSE);
    SetForegroundWindow(Other.Window);
    Expect("small window active", TRUE, TRUE);
    ShowWindow(Other.Window, SW_MINIMIZE);
    Expect("small window minimized", TRUE, FALSE);
    ShowWindow(Other.Window, SW_RESTORE);
    Expect("small window restored", TRUE, TRUE);
    SetWindowPos(Other.Window, NULL, Monitor[0].left + 40, Monitor[0].top + 40, 0, 0, SWP_NOZORDER | SWP_NOSIZE | SWP_NOACTIVATE);
    Expect("small window on the main monitor", TRUE, FALSE);
    SetWindowPos(Other.Window, NULL, Monitor[1].left + 40, Monitor[1].top + 40, 0, 0, SWP_NOZORDER | SWP_NOSIZE | SWP_NOACTIVATE);
    Expect("small window back on the second monitor", TRUE, TRUE);
    CloseOther(&Other);
    Expect("small window closed", TRUE, FALSE);

    DestroyWindow(Window);
    Expect("no window", TRUE, TRUE);
}

static BOOL CALLBACK CheckListedWindow(HWND Window, LPARAM Param)
{
    DWORD Process = 0, Shell = 0;
    BOOL Covers;
    RECT Rect, Both;

    GetWindowThreadProcessId(Window, &Process);
    GetWindowThreadProcessId(GetShellWindow(), &Shell);
    GetWindowRect(Window, &Rect);
    UnionRect(&Both, &Rect, &Monitor[Param]);
    Covers = IsWindowVisible(Window) && EqualRect(&Both, &Rect);
    ok(!Covers || Process == Shell, "Window %p of process %lu covers monitor %ld\n", Window, Process, (LONG)Param);
    return TRUE;
}

START_TEST(taskbars)
{
    static const COLORREF Color = RGB(20, 40, 20);
    WNDCLASSW Class = {0};
    DEVMODEW Mode;
    HWND Window;
    GPU Gpu;

    if (!OpenHead(&Gpu))
        return;
    Connect(&Gpu, 0);
    WaitForPicture(&Gpu, 0);
    Window = CoverMonitor(&Gpu, 0, &Color, &Mode);
    DestroyWindow(Window);
    SetRect(&Monitor[1], 0, 0, Mode.dmPelsWidth, Mode.dmPelsHeight);
    OffsetRect(&Monitor[1], Mode.dmPosition.x, Mode.dmPosition.y);
    SetRect(&Monitor[0], 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));
    Class.lpfnWndProc = DefWindowProcW;
    Class.lpszClassName = CLASS;
    RegisterClassW(&Class);
    Main = FindWindowW(L"Shell_TrayWnd", NULL);
    ok(Main != NULL, "No taskbar is running\n");
    while ((Second = FindTaskbar(Mode.dmPosition)) == NULL)
        SwitchToThread();
    Expect("at the start", TRUE, TRUE);
    EnumWindows(CheckListedWindow, 0);
    EnumWindows(CheckListedWindow, 1);
    test_covered();
    test_in_front();
    UnregisterClassW(CLASS, NULL);
    GpuClose(&Gpu);
}
