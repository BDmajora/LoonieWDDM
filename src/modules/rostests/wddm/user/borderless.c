/*
 * PROJECT:     LiberNT WDDM tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tests how the frames of a Direct3D game reach the test GPU in a window and in full screen
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#define COBJMACROS
#include "gpu.h"
#include <initguid.h>
#include <d3d11.h>
#include <dxgi1_6.h>

#define BUFFERS 3

typedef struct _GAME
{
    const GPU *Gpu;
    ULONG Head;
    HWND Window;
    DEVMODEW Mode;
    ID3D11Device *Device;
    ID3D11DeviceContext *Context;
    IDXGISwapChain3 *Chain;
    ULONG Frame;
} GAME;

static void Pump(void)
{
    MSG Message;

    while (PeekMessageW(&Message, NULL, 0, 0, PM_REMOVE))
        DispatchMessageW(&Message);
}

static IDXGIAdapter1 *FindAdapter(IDXGIFactory2 *Factory, const GPU *Gpu)
{
    DXGI_ADAPTER_DESC1 Desc;
    IDXGIAdapter1 *Adapter;
    ULONG Index;

    for (Index = 0; IDXGIFactory2_EnumAdapters1(Factory, Index, &Adapter) == S_OK; Index++)
    {
        IDXGIAdapter1_GetDesc1(Adapter, &Desc);
        if (!memcmp(&Desc.AdapterLuid, &Gpu->Luid, sizeof(LUID)))
            return Adapter;
        IDXGIAdapter1_Release(Adapter);
    }
    return NULL;
}

static BOOL CreateChain(GAME *Game, UINT Width, UINT Height, DXGI_FORMAT Format)
{
    static const D3D_FEATURE_LEVEL Levels[] = {D3D_FEATURE_LEVEL_11_0};
    DXGI_SWAP_CHAIN_DESC1 Desc = {0};
    IDXGISwapChain1 *Chain = NULL;
    IDXGIFactory2 *Factory;
    IDXGIAdapter1 *Adapter;
    HRESULT Result;

    Result = CreateDXGIFactory1(&IID_IDXGIFactory2, (void **)&Factory);
    ok(Result == S_OK, "Creating the factory returned %08lx\n", Result);
    Adapter = FindAdapter(Factory, Game->Gpu);
    ok(Adapter != NULL, "The test GPU has no DXGI adapter\n");
    if (!Adapter)
        return FALSE;
    Result = D3D11CreateDevice((IDXGIAdapter *)Adapter, D3D_DRIVER_TYPE_UNKNOWN, NULL, 0, Levels, ARRAYSIZE(Levels), D3D11_SDK_VERSION,
                               &Game->Device, NULL, &Game->Context);
    ok(Result == S_OK, "Creating the device returned %08lx\n", Result);
    IDXGIAdapter1_Release(Adapter);
    if (Result != S_OK)
        return FALSE;
    Desc.Width = Width;
    Desc.Height = Height;
    Desc.Format = Format;
    Desc.SampleDesc.Count = 1;
    Desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    Desc.BufferCount = BUFFERS;
    Desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    Desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    Desc.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
    Result = IDXGIFactory2_CreateSwapChainForHwnd(Factory, (IUnknown *)Game->Device, Game->Window, &Desc, NULL, NULL, &Chain);
    ok(Result == S_OK, "Creating the swap chain returned %08lx\n", Result);
    IDXGIFactory2_Release(Factory);
    if (Result != S_OK)
        return FALSE;
    Result = IDXGISwapChain1_QueryInterface(Chain, &IID_IDXGISwapChain3, (void **)&Game->Chain);
    ok(Result == S_OK, "The swap chain has no third version: %08lx\n", Result);
    IDXGISwapChain1_Release(Chain);
    return Result == S_OK;
}

static BOOL CreateGame(GAME *Game, const GPU *Gpu, ULONG Head, const COLORREF *Color)
{
    ZeroMemory(Game, sizeof(*Game));
    Game->Gpu = Gpu;
    Game->Head = Head;
    Game->Window = CoverMonitor(Gpu, Head, Color, &Game->Mode);
    return CreateChain(Game, Game->Mode.dmPelsWidth, Game->Mode.dmPelsHeight, DXGI_FORMAT_B8G8R8A8_UNORM);
}

static void DestroyGame(GAME *Game)
{
    if (Game->Chain)
        IDXGISwapChain3_Release(Game->Chain);
    if (Game->Context)
        ID3D11DeviceContext_Release(Game->Context);
    if (Game->Device)
        ID3D11Device_Release(Game->Device);
    DestroyWindow(Game->Window);
}

static void Draw(GAME *Game, UINT Interval, UINT Flags)
{
    ID3D11RenderTargetView *View;
    ID3D11Texture2D *Buffer;
    float Color[4] = {0, 0, 0, 1};
    HRESULT Result;

    Game->Frame++;
    Color[0] = (Game->Frame & 0xFF) / 255.0f;
    Color[1] = 0.5f;
    Result = IDXGISwapChain3_GetBuffer(Game->Chain, 0, &IID_ID3D11Texture2D, (void **)&Buffer);
    ok(Result == S_OK, "Frame %lu has no buffer: %08lx\n", Game->Frame, Result);
    Result = ID3D11Device_CreateRenderTargetView(Game->Device, (ID3D11Resource *)Buffer, NULL, &View);
    ok(Result == S_OK, "Frame %lu has no view: %08lx\n", Game->Frame, Result);
    ID3D11DeviceContext_ClearRenderTargetView(Game->Context, View, Color);
    ID3D11RenderTargetView_Release(View);
    ID3D11Texture2D_Release(Buffer);
    Result = IDXGISwapChain3_Present(Game->Chain, Interval, Flags);
    ok(Result == S_OK, "Presenting frame %lu returned %08lx\n", Game->Frame, Result);
    Pump();
}

typedef struct _FLIPS
{
    ULONG Total;
    ULONG Immediate;
    ULONG Elsewhere;
    ULONG Buffers;
    ULONG Blanks;
    ULONG Commits;
    ULONG Hidden;
    ULONG64 Seen[8];
} FLIPS;

static BOOL Shows(const FLIPS *Flips, ULONG64 Address)
{
    ULONG Index;

    for (Index = 0; Index < Flips->Buffers; Index++)
        if (Flips->Seen[Index] == Address)
            return TRUE;
    return FALSE;
}

static ULONG Shared(const FLIPS *A, const FLIPS *B)
{
    ULONG Index, Count = 0;

    for (Index = 0; Index < A->Buffers; Index++)
        Count += Shows(B, A->Seen[Index]);
    return Count;
}

static FLIPS Run(GAME *Game, UINT Interval, UINT Flags, ULONG Frames)
{
    LONG64 First = GpuMark(Game->Gpu);
    FLIPS Flips = {0};
    ULONG Index;
    CALLS Calls;

    for (Index = 0; Index < Frames; Index++)
        Draw(Game, Interval, Flags);
    Calls = GpuCalls(Game->Gpu, First);
    for (Index = 0; Index < Calls.Count; Index++)
    {
        const TESTGPU_TRACE_RECORD *Record = &Calls.Records[Index];

        if (Record->Ddi == TestGpuNotifyVSync && Record->Arguments[0] == Game->Head)
            Flips.Blanks++;
        if (Record->Ddi == TestGpuCommitVidPn)
            Flips.Commits++;
        if (Record->Ddi == TestGpuSetVidPnSourceVisibility && Record->Arguments[0] == Game->Head && !Record->Arguments[1])
            Flips.Hidden++;
        if (Record->Ddi != TestGpuSetVidPnSourceAddressMpo3)
            continue;
        if (Record->Arguments[0] != Game->Head)
        {
            Flips.Elsewhere++;
            continue;
        }
        Flips.Total++;
        if (Record->Arguments[4] & 2)
            Flips.Immediate++;
        if (!Shows(&Flips, Record->Arguments[6]) && Flips.Buffers < ARRAYSIZE(Flips.Seen))
            Flips.Seen[Flips.Buffers++] = Record->Arguments[6];
    }
    FreeCalls(&Calls);
    trace("%lu frames at interval %u flags %x: %lu flips, %lu immediate, %lu elsewhere, %lu buffers, %lu blanks\n", Frames, Interval, Flags,
          Flips.Total, Flips.Immediate, Flips.Elsewhere, Flips.Buffers, Flips.Blanks);
    return Flips;
}

static void SetFullScreen(GAME *Game, BOOL Wanted)
{
    BOOL FullScreen = !Wanted;
    HRESULT Result;
    ULONG Index;

    Result = IDXGISwapChain3_SetFullscreenState(Game->Chain, Wanted, NULL);
    ok(Result == S_OK, "Setting full screen %d returned %08lx\n", Wanted, Result);
    Pump();
    Result = IDXGISwapChain3_ResizeBuffers(Game->Chain, BUFFERS, 0, 0, DXGI_FORMAT_UNKNOWN, DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING);
    ok(Result == S_OK, "Resizing the buffers in full screen %d returned %08lx\n", Wanted, Result);
    Result = IDXGISwapChain3_GetFullscreenState(Game->Chain, &FullScreen, NULL);
    ok(Result == S_OK && FullScreen == Wanted, "Full screen is %d instead of %d: %08lx\n", FullScreen, Wanted, Result);
    /* A mode change makes more driver calls than the trace holds */
    for (Index = 0; Index < 20; Index++)
        Draw(Game, 1, 0);
}

static HWND CreateCover(GAME *Game)
{
    HWND Cover;

    Cover = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"Static", NULL, WS_POPUP | WS_VISIBLE,
                            Game->Mode.dmPosition.x + 50, Game->Mode.dmPosition.y + 50, 200, 100, NULL, NULL, NULL, NULL);
    ok(Cover != NULL, "Creating the covering window failed: %lu\n", GetLastError());
    return Cover;
}

static void CheckSteady(GAME *Game, const FLIPS *Flips, const char *When)
{
    BOOL FullScreen = TRUE;
    HRESULT Result;

    ok(Flips->Commits == 0, "%s: %lu mode changes\n", When, Flips->Commits);
    ok(Flips->Hidden == 0, "%s: the monitor goes dark %lu times\n", When, Flips->Hidden);
    ok(Flips->Elsewhere == 0, "%s: %lu flips on other monitors\n", When, Flips->Elsewhere);
    Result = IDXGISwapChain3_GetFullscreenState(Game->Chain, &FullScreen, NULL);
    ok(Result == S_OK && !FullScreen, "%s: full screen is %d: %08lx\n", When, FullScreen, Result);
    Result = ID3D11Device_GetDeviceRemovedReason(Game->Device);
    ok(Result == S_OK, "%s: the device is lost: %08lx\n", When, Result);
}

static void test_window(GAME *Game)
{
    /* DWM of Windows 11 flips no window directly to the test GPU, whose driver reports no direct flip support there */
    BOOL Direct = is_reactos();
    FLIPS Composed, Synced, Tearing, Newest;
    LONG64 First;
    ULONG Turn, Flip;
    HWND Cover, Taskbar;
    CALLS Calls;

    /* The taskbar of the new monitor goes below the game */
    while ((Taskbar = FindTaskbar(Game->Mode.dmPosition)) == NULL || (GetWindowLongW(Taskbar, GWL_EXSTYLE) & WS_EX_TOPMOST))
        Pump();
    Cover = CreateCover(Game);
    Run(Game, 1, 0, 20);
    Composed = Run(Game, 0, DXGI_PRESENT_ALLOW_TEARING, 40);
    CheckSteady(Game, &Composed, "covered");
    ok(Composed.Immediate == 0, "%lu of %lu flips of a covered game are immediate\n", Composed.Immediate, Composed.Total);
    for (Turn = 0; Turn < 3; Turn++)
    {
        DestroyWindow(Cover);
        Synced = Run(Game, 1, 0, 30);
        CheckSteady(Game, &Synced, "uncovered");
        Synced = Run(Game, 1, 0, 20);
        CheckSteady(Game, &Synced, "interval 1");
        ok(Synced.Immediate == 0, "%lu of %lu flips at interval 1 are immediate\n", Synced.Immediate, Synced.Total);
        Newest = Run(Game, 0, 0, 40);
        CheckSteady(Game, &Newest, "interval 0");
        ok(Newest.Immediate == 0, "%lu of %lu flips without tearing are immediate\n", Newest.Immediate, Newest.Total);
        ok(Newest.Blanks < 10, "40 frames that wait for no blank take %lu\n", Newest.Blanks);
        Tearing = Run(Game, 0, DXGI_PRESENT_ALLOW_TEARING, 40);
        CheckSteady(Game, &Tearing, "tearing after interval 0");
        Tearing = Run(Game, 0, DXGI_PRESENT_ALLOW_TEARING, 40);
        CheckSteady(Game, &Tearing, "tearing");
        if (Direct)
        {
            ok(Synced.Buffers == BUFFERS, "The monitor shows %lu buffers of the game\n", Synced.Buffers);
            ok(Shared(&Synced, &Composed) == 0, "%lu surfaces of the compositor at interval 1\n", Shared(&Synced, &Composed));
            ok(Shared(&Tearing, &Composed) == 0, "%lu surfaces of the compositor with tearing\n", Shared(&Tearing, &Composed));
            ok(Tearing.Immediate >= 38, "%lu of 40 frames with tearing are immediate flips\n", Tearing.Immediate);
        }

        /* The covering window appears although the game presents nothing */
        First = GpuMark(Game->Gpu);
        Cover = CreateCover(Game);
        if (Direct)
        {
            /* Flips of the game that were on their way come first; without an answer of the compositor this waits forever */
            for (Flip = 0; Shows(&Tearing, WaitForCall(Game->Gpu, &Calls, First, TestGpuSetVidPnSourceAddressMpo3, Flip)->Arguments[6]); Flip++)
                FreeCalls(&Calls);
            FreeCalls(&Calls);
            ok(TRUE, "The monitor shows the covering window\n");
        }
        Composed = Run(Game, 0, DXGI_PRESENT_ALLOW_TEARING, 40);
        CheckSteady(Game, &Composed, "covered again");
        ok(Composed.Immediate == 0, "%lu of %lu flips of a covered game are immediate\n", Composed.Immediate, Composed.Total);
    }
    DestroyWindow(Cover);
}

static void test_full_screen(GAME *Game)
{
    BOOL Composed;
    ULONG Leaving;
    HRESULT Result;
    FLIPS Flips;

    /* The second time the game leaves with frames still waiting for a blank */
    for (Leaving = 0; Leaving < 2; Leaving++)
    {
        SetFullScreen(Game, TRUE);
        Flips = Run(Game, 1, 0, 20);
        ok(Flips.Immediate == 0, "%lu of %lu flips at interval 1 are immediate\n", Flips.Immediate, Flips.Total);
        ok(Flips.Buffers == BUFFERS, "the monitor shows %lu buffers\n", Flips.Buffers);
        ok(Flips.Elsewhere == 0, "%lu flips on other monitors\n", Flips.Elsewhere);
        if (Leaving == 0)
        {
            Flips = Run(Game, 0, 0, 200);
            /* From WDDM 2.4 on Windows 11 composes the full-screen game as if it were borderless */
            Composed = !is_reactos() && Game->Gpu->DriverVersion >= KMT_DRIVERVERSION_WDDM_2_4;
            ok(Composed ? Flips.Immediate == 0 : Flips.Immediate >= 190, "%lu of 200 frames at interval 0 are immediate flips\n", Flips.Immediate);
            ok(Composed || Flips.Blanks < Flips.Immediate / 2, "%lu blanks pass during %lu immediate flips\n", Flips.Blanks, Flips.Immediate);
            Result = IDXGISwapChain3_Present(Game->Chain, 0, DXGI_PRESENT_ALLOW_TEARING);
            ok(Result == DXGI_ERROR_INVALID_CALL, "A tearing present in full screen returned %08lx\n", Result);
        }
        SetFullScreen(Game, FALSE);
        Result = ID3D11Device_GetDeviceRemovedReason(Game->Device);
        ok(Result == S_OK, "The device is lost after full screen %lu: %08lx\n", Leaving, Result);
    }
}

START_TEST(borderless)
{
    static const COLORREF Color = RGB(20, 40, 20);
    GAME Game;
    GPU Gpu;

    if (!OpenHead(&Gpu))
        return;
    Connect(&Gpu, 0);
    WaitForPicture(&Gpu, 0);
    if (GpuMap(&Gpu) && CreateGame(&Game, &Gpu, 0, &Color))
    {
        test_window(&Game);
        test_full_screen(&Game);
        DestroyGame(&Game);
    }
    GpuClose(&Gpu);
}

static void SetMainMonitor(const WCHAR *Name)
{
    DISPLAYCONFIG_PATH_INFO Paths[16];
    DISPLAYCONFIG_MODE_INFO Modes[48];
    DISPLAYCONFIG_SOURCE_DEVICE_NAME Source;
    UINT32 PathCount = ARRAYSIZE(Paths), ModeCount = ARRAYSIZE(Modes), Index;
    POINTL Origin = {0};
    LONG Error;

    Error = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &PathCount, Paths, &ModeCount, Modes, NULL);
    ok(Error == ERROR_SUCCESS, "QueryDisplayConfig returned %ld\n", Error);
    for (Index = 0; Index < PathCount; Index++)
    {
        ZeroMemory(&Source, sizeof(Source));
        Source.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        Source.header.size = sizeof(Source);
        Source.header.adapterId = Paths[Index].sourceInfo.adapterId;
        Source.header.id = Paths[Index].sourceInfo.id;
        Error = DisplayConfigGetDeviceInfo(&Source.header);
        ok(Error == ERROR_SUCCESS, "Source %u has no name: %ld\n", Index, Error);
        if (!lstrcmpiW(Source.viewGdiDeviceName, Name))
            Origin = Modes[Paths[Index].sourceInfo.modeInfoIdx].sourceMode.position;
    }
    for (Index = 0; Index < ModeCount; Index++)
    {
        if (Modes[Index].infoType == DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE)
        {
            Modes[Index].sourceMode.position.x -= Origin.x;
            Modes[Index].sourceMode.position.y -= Origin.y;
        }
    }
    Error = SetDisplayConfig(PathCount, Paths, ModeCount, Modes, SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG);
    ok(Error == ERROR_SUCCESS, "Making %ls the main monitor returned %ld\n", Name, Error);
    Pump();
}

/* A window on another monitor goes on although a game has the main one to itself */
START_TEST(neighbours)
{
    static const COLORREF Color = RGB(20, 40, 20);
    MONITORINFOEXW Info = {sizeof(Info)}, Old = {sizeof(Old)};
    const TESTGPU_TRACE_RECORD *Record;
    GAME Game, Neighbour = {0};
    ULONG Frame, Flip;
    LONG64 First, Blanks;
    DEVMODEW Mode;
    CALLS Calls;
    FLIPS Flips;
    POINT Corner = {0, 0};
    HWND Window;
    GPU Gpu;

    if (!OpenHead(&Gpu))
        return;
    Connect(&Gpu, 0);
    Connect(&Gpu, 1);
    WaitForPicture(&Gpu, 0);
    WaitForPicture(&Gpu, 1);
    GetMonitorInfoW(MonitorFromPoint(Corner, MONITOR_DEFAULTTOPRIMARY), (MONITORINFO *)&Old);
    Window = CoverMonitor(&Gpu, 0, &Color, &Mode);
    GetMonitorInfoW(MonitorFromWindow(Window, MONITOR_DEFAULTTONEAREST), (MONITORINFO *)&Info);
    DestroyWindow(Window);
    SetMainMonitor(Info.szDevice);
    if (GpuMap(&Gpu) && CreateGame(&Game, &Gpu, 0, &Color))
    {
        ok(Game.Mode.dmPosition.x == 0 && Game.Mode.dmPosition.y == 0, "The game is at %ld,%ld\n", Game.Mode.dmPosition.x, Game.Mode.dmPosition.y);
        Window = CoverMonitor(&Gpu, 1, &Color, &Mode);
        DestroyWindow(Window);
        Neighbour.Gpu = &Gpu;
        Neighbour.Head = 1;
        Neighbour.Mode = Mode;
        Neighbour.Window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"Static", NULL, WS_POPUP | WS_VISIBLE,
                                           Mode.dmPosition.x + 50, Mode.dmPosition.y + 50, 320, 240, NULL, NULL, NULL, NULL);
        while (GetWindowLongW(FindWindowW(L"Shell_TrayWnd", NULL), GWL_EXSTYLE) & WS_EX_TOPMOST)
            Pump();
        if (CreateChain(&Neighbour, 320, 240, DXGI_FORMAT_B8G8R8A8_UNORM))
        {
            Run(&Game, 1, 0, 30);
            Flips = Run(&Game, 1, 0, 20);
            if (is_reactos())
                ok(Flips.Buffers == BUFFERS, "The main monitor shows %lu buffers of the game\n", Flips.Buffers);
            Blanks = GpuMark(&Gpu);
            for (Frame = 0; Frame < 20; Frame++)
            {
                Draw(&Game, 1, 0);
                First = GpuMark(&Gpu);
                Draw(&Neighbour, 1, 0);
                for (Flip = 0;; Flip++)
                {
                    Record = WaitForCall(&Gpu, &Calls, First, TestGpuSetVidPnSourceAddressMpo3, Flip);
                    if (Record->Arguments[0] == Neighbour.Head)
                        break;
                    FreeCalls(&Calls);
                }
                FreeCalls(&Calls);
                ok(TRUE, "Frame %lu reaches the other monitor\n", Frame);
            }
            Calls = GpuCalls(&Gpu, Blanks);
            for (Flip = Frame = 0; Flip < Calls.Count; Flip++)
                Frame += Calls.Records[Flip].Ddi == TestGpuNotifyVSync && Calls.Records[Flip].Arguments[0] == Neighbour.Head;
            FreeCalls(&Calls);
            trace("20 frames on the other monitor take %lu of its blanks\n", Frame);
        }
        DestroyGame(&Neighbour);
        DestroyGame(&Game);
    }
    SetMainMonitor(Old.szDevice);
    GpuClose(&Gpu);
}

/* Every flip of the monitor says how to read its pixels; nothing about white or the frames comes with it */
static void CheckFlipColors(GAME *Game, UINT Interval, ULONG State, ULONG Space, const char *Name, const char *When)
{
    ULONG Index, Flips = 0, Answer;
    LONG64 First;
    CALLS Calls;

    /* A composed game can present 40 frames before the monitor shows one of them */
    while (Flips == 0)
    {
        First = GpuMark(Game->Gpu);
        for (Index = 0; Index < 40; Index++)
            Draw(Game, Interval, 0);
        Calls = GpuCalls(Game->Gpu, First);
        for (Index = 0; Index < Calls.Count; Index++)
        {
            const TESTGPU_TRACE_RECORD *Record = &Calls.Records[Index];

            if (Record->Ddi != TestGpuFlipDetails || Record->Arguments[0] != Game->Head)
                continue;
            Flips++;
            ok(Record->Arguments[3] == Space, "%s, %s: a flip has color space %I64u instead of %lu\n", Name, When, Record->Arguments[3], Space);
            ok(Record->Arguments[4] == 0 && Record->Arguments[5] == 0, "%s, %s: a flip has white level %I64u, metadata %I64x\n", Name, When,
               Record->Arguments[4], Record->Arguments[5]);
        }
        FreeCalls(&Calls);
    }
    Answer = HdrState(Game->Gpu, Game->Head);
    ok(Answer == State, "%s, %s: the state of HDR is %lx instead of %lx\n", Name, When, Answer, State);
}

START_TEST(hdrgame)
{
    static const struct {const char *Name; DXGI_FORMAT Format; DXGI_COLOR_SPACE_TYPE Space; BOOL Metadata;} Kinds[] =
    {
        {"8 bits", DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709, FALSE},
        {"10 bits", DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709, FALSE},
        {"HDR10", DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020, FALSE},
        {"HDR10 with metadata", DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020, TRUE},
        {"FP16", DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709, FALSE},
        {"FP16 with metadata", DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709, TRUE},
    };
    const ULONG Unorm = 1 << 0 | 1 << 2 | 1 << 3 | 1 << 12 | 1 << 14 | 1 << 17 | 1 << 20 | 1 << 21;
    DXGI_HDR_METADATA_HDR10 Metadata = {{34000, 16000}, {13250, 34500}, {7500, 3000}, {15635, 16450}, 1000, 10, 900, 300};
    static const COLORREF Color = RGB(20, 40, 60);
    ULONG Kind, Space, Hdr, Index, Spaces, State, FullState, FullSpace, LastState;
    IDXGISwapChain4 *Chain;
    BOOL Linear;
    HRESULT Result;
    UINT Support;
    LONG Error;
    GAME Game;
    GPU Gpu;

    if (!OpenHead(&Gpu))
        return;
    Connect(&Gpu, 0);
    WaitForPicture(&Gpu, 0);
    ShowColorMonitor(&Gpu, TRUE, TRUE, 10, 0);
    for (Hdr = 0; Hdr < 2; Hdr++)
    {
        for (Kind = 0; Kind < ARRAYSIZE(Kinds); Kind++)
        {
            const char *Name = Kinds[Kind].Name;

            Error = SetHdr(&Gpu, 1, Hdr);
            ok(Error == ERROR_SUCCESS, "%s: setting HDR to %lu returned %ld\n", Name, Hdr, Error);
            ZeroMemory(&Game, sizeof(Game));
            Game.Gpu = &Gpu;
            Game.Head = 1;
            Game.Window = CoverMonitor(&Gpu, 1, &Color, &Game.Mode);
            if (!CreateChain(&Game, Game.Mode.dmPelsWidth, Game.Mode.dmPelsHeight, Kinds[Kind].Format))
                break;
            Linear = Kinds[Kind].Format == DXGI_FORMAT_R16G16B16A16_FLOAT;
            for (Space = Spaces = 0; Space < 32; Space++)
            {
                Support = 0;
                Result = IDXGISwapChain3_CheckColorSpaceSupport(Game.Chain, (DXGI_COLOR_SPACE_TYPE)Space, &Support);
                ok(Result == S_OK, "%s: asking for color space %lu returned %08lx\n", Name, Space, Result);
                if (Support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT)
                    Spaces |= 1ul << Space;
            }
            ok(Spaces == (Linear ? 1 << 1 : Unorm), "%s: color spaces %lx with HDR %lu\n", Name, Spaces, Hdr);
            Result = IDXGISwapChain3_SetColorSpace1(Game.Chain, Kinds[Kind].Space);
            ok(Result == S_OK, "%s: setting the color space returned %08lx\n", Name, Result);
            Result = IDXGISwapChain3_QueryInterface(Game.Chain, &IID_IDXGISwapChain4, (void **)&Chain);
            ok(Result == S_OK, "%s: the swap chain has no fourth version: %08lx\n", Name, Result);
            if (Result == S_OK)
            {
                if (Kinds[Kind].Metadata)
                    Result = IDXGISwapChain4_SetHDRMetaData(Chain, DXGI_HDR_METADATA_TYPE_HDR10, sizeof(Metadata), &Metadata);
                ok(Result == S_OK, "%s: setting the metadata returned %08lx\n", Name, Result);
                IDXGISwapChain4_Release(Chain);
            }

            State = LastState = Hdr ? 0x33 : 0x11;
            FullState = Hdr && !Linear ? 0x31 : State;
            FullSpace = Linear;
            if (Gpu.DriverVersion >= KMT_DRIVERVERSION_WDDM_2_4)
            {
                /* A game of a newer driver leaves the monitor as it is */
                FullState = State;
                FullSpace = Hdr;
            }
            else if (is_reactos())
            {
                /* The compositor of LiberNT shows HDR10 games, which Windows shows as if they were sRGB */
                if (Kinds[Kind].Space == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020)
                {
                    FullState = State;
                    FullSpace = Hdr;
                }
            }
            else if (Hdr && Kind != 0)
            {
                /* Windows does not return to HDR after a full-screen game of more than 8 bits; LiberNT does */
                LastState = 0x31;
            }
            for (Index = 0; Index < 20; Index++)
                Draw(&Game, 1, 0);
            CheckFlipColors(&Game, 1, State, Hdr, Name, "in a window");
            SetFullScreen(&Game, TRUE);
            CheckFlipColors(&Game, 1, FullState, FullSpace, Name, "in full screen");
            CheckFlipColors(&Game, 0, FullState, FullSpace, Name, "in full screen at interval 0");
            SetFullScreen(&Game, FALSE);
            CheckFlipColors(&Game, 1, LastState, LastState == 0x33, Name, "in a window again");
            DestroyGame(&Game);
        }
    }
    Error = SetHdr(&Gpu, 1, FALSE);
    ok(Error == ERROR_SUCCESS, "Turning HDR off returned %ld\n", Error);
    GpuClose(&Gpu);
}
