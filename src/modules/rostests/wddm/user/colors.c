/*
 * PROJECT:     LiberNT WDDM tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tests which monitors get HDR, and what the driver and programs see of it
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#define COBJMACROS
#include "gpu.h"
#include <dwmapi.h>
#include <dxgi1_6.h>
#include <math.h>

typedef struct _COLORS
{
    LONG Errors[3];
    UINT32 Value, Value2, Encoding, Encoding2, Bits, Bits2, Mode, White;
} COLORS;

static BOOL FindTarget(const WCHAR *Name, DISPLAYCONFIG_PATH_TARGET_INFO *Target)
{
    DISPLAYCONFIG_PATH_INFO Paths[16];
    DISPLAYCONFIG_MODE_INFO Modes[48];
    DISPLAYCONFIG_SOURCE_DEVICE_NAME Source;
    UINT32 PathCount = ARRAYSIZE(Paths), ModeCount = ARRAYSIZE(Modes), Index;

    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &PathCount, Paths, &ModeCount, Modes, NULL) != ERROR_SUCCESS)
        return FALSE;
    for (Index = 0; Index < PathCount; Index++)
    {
        ZeroMemory(&Source, sizeof(Source));
        Source.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        Source.header.size = sizeof(Source);
        Source.header.adapterId = Paths[Index].sourceInfo.adapterId;
        Source.header.id = Paths[Index].sourceInfo.id;
        if (DisplayConfigGetDeviceInfo(&Source.header) == ERROR_SUCCESS && !lstrcmpiW(Source.viewGdiDeviceName, Name))
        {
            *Target = Paths[Index].targetInfo;
            return TRUE;
        }
    }
    return FALSE;
}

static void FillHeader(DISPLAYCONFIG_DEVICE_INFO_HEADER *Header, const DISPLAYCONFIG_PATH_TARGET_INFO *Target,
                       DISPLAYCONFIG_DEVICE_INFO_TYPE Type, UINT32 Size)
{
    ZeroMemory(Header, Size);
    Header->type = Type;
    Header->size = Size;
    Header->adapterId = Target->adapterId;
    Header->id = Target->id;
}

static COLORS GetColors(const DISPLAYCONFIG_PATH_TARGET_INFO *Target)
{
    DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO Info;
    DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO_2 Info2;
    DISPLAYCONFIG_SDR_WHITE_LEVEL White;
    COLORS Colors;

    FillHeader(&Info.header, Target, DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO, sizeof(Info));
    FillHeader(&Info2.header, Target, DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO_2, sizeof(Info2));
    FillHeader(&White.header, Target, DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL, sizeof(White));
    Colors.Errors[0] = DisplayConfigGetDeviceInfo(&Info.header);
    Colors.Errors[1] = DisplayConfigGetDeviceInfo(&Info2.header);
    Colors.Errors[2] = DisplayConfigGetDeviceInfo(&White.header);
    Colors.Value = Info.value;
    Colors.Encoding = Info.colorEncoding;
    Colors.Bits = Info.bitsPerColorChannel;
    Colors.Value2 = Info2.value;
    Colors.Encoding2 = Info2.colorEncoding;
    Colors.Bits2 = Info2.bitsPerColorChannel;
    Colors.Mode = Info2.activeColorMode;
    Colors.White = White.SDRWhiteLevel;
    return Colors;
}

static void CheckColors(const DISPLAYCONFIG_PATH_TARGET_INFO *Target, BOOL Supported, BOOL Hdr, const char *Name, const char *When)
{
    COLORS Colors = GetColors(Target);

    ok(Colors.Errors[0] == ERROR_SUCCESS && Colors.Errors[1] == ERROR_SUCCESS && Colors.Errors[2] == ERROR_SUCCESS,
       "%s, %s: the queries returned %ld, %ld, %ld\n", Name, When, Colors.Errors[0], Colors.Errors[1], Colors.Errors[2]);
    ok(Colors.Value == (Supported ? Hdr ? 3 : 1 : 0), "%s, %s: advanced color is %x\n", Name, When, Colors.Value);
    ok(Colors.Value2 == (Supported ? Hdr ? 0x33 : 0x11 : 0), "%s, %s: the second query says %x\n", Name, When, Colors.Value2);
    ok(Colors.Encoding == DISPLAYCONFIG_COLOR_ENCODING_RGB && Colors.Encoding2 == DISPLAYCONFIG_COLOR_ENCODING_RGB,
       "%s, %s: encodings %u and %u\n", Name, When, Colors.Encoding, Colors.Encoding2);
    ok(Colors.Bits == (Hdr ? 10 : 8) && Colors.Bits2 == Colors.Bits, "%s, %s: %u and %u bits\n", Name, When, Colors.Bits, Colors.Bits2);
    ok(Colors.Mode == (Hdr ? DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR : DISPLAYCONFIG_ADVANCED_COLOR_MODE_SDR), "%s, %s: color mode %u\n",
       Name, When, Colors.Mode);
    ok(Colors.White == (Hdr ? 3000 : 1000), "%s, %s: white level %u\n", Name, When, Colors.White);
}

static void CheckOutput(const WCHAR *Device, BOOL Pq, BOOL Hdr, const char *Name, const char *When)
{
    DXGI_OUTPUT_DESC1 Desc = {0};
    IDXGIFactory1 *Factory;
    IDXGIAdapter1 *Adapter;
    IDXGIOutput6 *Output6;
    IDXGIOutput *Output;
    BOOL Found = FALSE;
    ULONG Index, Nth;

    if (CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&Factory) != S_OK)
        return;
    for (Index = 0; !Found && IDXGIFactory1_EnumAdapters1(Factory, Index, &Adapter) == S_OK; Index++)
    {
        for (Nth = 0; !Found && IDXGIAdapter1_EnumOutputs(Adapter, Nth, &Output) == S_OK; Nth++)
        {
            if (IDXGIOutput_QueryInterface(Output, &IID_IDXGIOutput6, (void **)&Output6) == S_OK)
            {
                Found = IDXGIOutput6_GetDesc1(Output6, &Desc) == S_OK && !lstrcmpiW(Desc.DeviceName, Device);
                IDXGIOutput6_Release(Output6);
            }
            IDXGIOutput_Release(Output);
        }
        IDXGIAdapter1_Release(Adapter);
    }
    IDXGIFactory1_Release(Factory);
    ok(Found, "%s, %s: DXGI does not list the monitor\n", Name, When);
    if (!Found)
        return;
    ok(Desc.ColorSpace == (Hdr ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709), "%s, %s: color space %d\n",
       Name, When, Desc.ColorSpace);
    ok(Desc.BitsPerColor == (Hdr ? 10 : 8), "%s, %s: DXGI says %u bits\n", Name, When, Desc.BitsPerColor);
    ok(Desc.RedPrimary[0] == 655 / 1024.0f && Desc.RedPrimary[1] == 338 / 1024.0f, "%s, %s: red is at %f, %f\n", Name, When, Desc.RedPrimary[0],
       Desc.RedPrimary[1]);
    ok(Desc.GreenPrimary[0] == 307 / 1024.0f && Desc.GreenPrimary[1] == 614 / 1024.0f, "%s, %s: green is at %f, %f\n", Name, When,
       Desc.GreenPrimary[0], Desc.GreenPrimary[1]);
    ok(Desc.BluePrimary[0] == 154 / 1024.0f && Desc.BluePrimary[1] == 61 / 1024.0f, "%s, %s: blue is at %f, %f\n", Name, When, Desc.BluePrimary[0],
       Desc.BluePrimary[1]);
    ok(Desc.WhitePoint[0] == 320 / 1024.0f && Desc.WhitePoint[1] == 337 / 1024.0f, "%s, %s: white is at %f, %f\n", Name, When, Desc.WhitePoint[0],
       Desc.WhitePoint[1]);
    ok(fabs(Desc.MinLuminance - (Pq ? 0.039 : 0.5)) < 0.0001 && fabs(Desc.MaxLuminance - (Pq ? 993.51 : 270)) < 0.01 &&
       fabs(Desc.MaxFullFrameLuminance - (Pq ? 400 : 270)) < 0.01, "%s, %s: luminance is %f to %f, %f for a full frame\n", Name, When,
       Desc.MinLuminance, Desc.MaxLuminance, Desc.MaxFullFrameLuminance);
}

static double HalfToDouble(ULONG Half)
{
    ULONG Exponent = (Half >> 10) & 0x1F;
    double Value = Exponent ? ldexp(1024 + (Half & 0x3FF), (int)Exponent - 25) : ldexp(Half & 0x3FF, -24);

    return Half & 0x8000 ? -Value : Value;
}

/* A color channel of the desktop in units of 80 cd/m2: white of an HDR monitor is at 240 cd/m2 */
static double LinearChannel(ULONG Value)
{
    double Channel = Value / 255.0;

    return 3 * (Channel <= 0.04045 ? Channel / 12.92 : pow((Channel + 0.055) / 1.055, 2.4));
}

/* Until the middle of the second monitor has the color of the window that covers it */
static void WaitForPixel(const GPU *Gpu, HWND Window, const COLORREF *Wanted, BOOL Hdr, const char *Name)
{
    ULONG Low, High, LastLow = 0, LastHigh = 0;
    const COLORREF Color = *Wanted;
    double Red, Green, Blue;
    BOOL Reached;

    do
    {
        InvalidateRect(Window, NULL, TRUE);
        UpdateWindow(Window);
        DwmFlush();
        Low = GpuRead(Gpu, TESTGPU_HEAD(1, TESTGPU_HEAD_PIXEL_LOW));
        High = GpuRead(Gpu, TESTGPU_HEAD(1, TESTGPU_HEAD_PIXEL_HIGH));
        Red = HalfToDouble(Low & 0xFFFF);
        Green = HalfToDouble(Low >> 16);
        Blue = HalfToDouble(High & 0xFFFF);
        if (Hdr)
            Reached = fabs(Red / LinearChannel(GetRValue(Color)) - 1) < 0.01 && fabs(Green / LinearChannel(GetGValue(Color)) - 1) < 0.01 &&
                      fabs(Blue / LinearChannel(GetBValue(Color)) - 1) < 0.01;
        else
            Reached = High == 0 && (Low & 0xFFFFFF) == (ULONG)(GetRValue(Color) << 16 | GetGValue(Color) << 8 | GetBValue(Color));
        if (!Reached && (Low != LastLow || High != LastHigh))
            trace("%s: the monitor shows %08lx%08lx: %f, %f, %f\n", Name, High, Low, Red, Green, Blue);
        LastLow = Low;
        LastHigh = High;
    } while (!Reached);
    ok(Reached, "%s: the monitor has another color\n", Name);
}

/* The driver gets one mode set with the color space and depth of the link, and then frames in linear colors */
static void CheckDriver(const GPU *Gpu, HWND Window, LONG64 First, BOOL Hdr, const char *Name)
{
    const TESTGPU_TRACE_RECORD *Record;
    ULONG Index, Timings = 0, Space = MAXDWORD, Wire = 0;
    CALLS Calls;

    /* The record after a flip has the colors of its first plane */
    for (Index = 0;; Index++)
    {
        InvalidateRect(Window, NULL, TRUE);
        UpdateWindow(Window);
        Record = WaitForCall(Gpu, &Calls, First, TestGpuSetVidPnSourceAddressMpo3, Index);
        while (Record < &Calls.Records[Calls.Count] && Record->Ddi != TestGpuFlipDetails)
            Record++;
        /* The driver writes the record of the flip after the one of the call */
        if (Record == &Calls.Records[Calls.Count])
        {
            Index--;
            FreeCalls(&Calls);
            continue;
        }
        if (Record->Arguments[0] == 1 && Record->Arguments[3] == (Hdr ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709 : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709))
            break;
        FreeCalls(&Calls);
    }
    ok(Record->Arguments[4] == 0 && Record->Arguments[5] == 0, "%s: the flip has white level %I64u, metadata %I64x\n", Name, Record->Arguments[4],
       Record->Arguments[5]);
    for (Index = 0; Index < Calls.Count; Index++)
    {
        Record = &Calls.Records[Index];
        if (Record->Ddi != TestGpuTimingPath)
            continue;
        if (Record->Arguments[0] == 0)
        {
            ok(Record->Arguments[1] == 0 && Record->Arguments[2] == 8, "%s: the first monitor gets color space %I64u, wire format %I64x\n", Name,
               Record->Arguments[1], Record->Arguments[2]);
            continue;
        }
        Timings++;
        Space = (ULONG)Record->Arguments[1];
        Wire = (ULONG)Record->Arguments[2];
    }
    ok(Timings == 1, "%s: %lu mode sets\n", Name, Timings);
    ok(Space == (Hdr ? D3DDDI_OUTPUT_WIRE_COLOR_SPACE_G2084_P2020 : D3DDDI_OUTPUT_WIRE_COLOR_SPACE_G22_P709), "%s: color space %lu\n", Name, Space);
    ok(Wire == (Hdr ? 0x10 : 8), "%s: wire format %lx\n", Name, Wire);
    FreeCalls(&Calls);
}

/*
 * The driver learns the colors of a new monitor before it is asked about the link. A driver of WDDM 2.5 or later hears
 * the colors of every active monitor again after each mode set; Windows 11 repeats itself there.
 */
static void CheckArrival(const GPU *Gpu, LONG64 First, BOOL Pq, const char *Name)
{
    BOOL Again = Gpu->DriverVersion >= KMT_DRIVERVERSION_WDDM_2_5;
    const TESTGPU_TRACE_RECORD *Record;
    CALLS Calls = GpuCalls(Gpu, First);
    ULONG Index, Count = 0, Told = 0;
    BOOL Asked = FALSE, Bright;

    for (Index = 0; Index < Calls.Count; Index++)
    {
        Record = &Calls.Records[Index];
        if (Record->Ddi == TestGpuUpdateMonitorLinkInfo)
        {
            ok(Count == 1, "%s: the driver knows the colors %lu times when it is asked about the link\n", Name, Count);
            Asked = TRUE;
        }
        if (Record->Ddi == TestGpuSetTimings)
            Told = 0;
        if (Record->Ddi != TestGpuSetTargetColorimetry)
            continue;
        ok(Record->Arguments[0] < 2, "%s: the colors are of monitor %I64u\n", Name, Record->Arguments[0]);
        if (Record->Arguments[0] == 1)
            Count++;
        if (Asked || Record->Arguments[0] != 1)
            ok(Again, "%s: the colors of monitor %I64u come again\n", Name, Record->Arguments[0]);
        Told |= 1 << Record->Arguments[0];
        Bright = Pq && Record->Arguments[0] == 1;
        ok(Record->Arguments[1] == (Bright ? 390 : 5000) && Record->Arguments[2] == (Bright ? 9935145 : 2700000) &&
           Record->Arguments[3] == (Bright ? 4000000 : 2700000), "%s: luminance from %I64u to %I64u, %I64u for a full frame\n", Name,
           Record->Arguments[1], Record->Arguments[2], Record->Arguments[3]);
        ok(Record->Arguments[4] == 0 && Record->Arguments[5] == 0, "%s: depths %I64x, standard colors %I64x\n", Name, Record->Arguments[4],
           Record->Arguments[5]);
        ok(Record->Arguments[6] == 0x28F00000152, "%s: red is at %I64x\n", Name, Record->Arguments[6]);
    }
    ok(Again ? Count > 1 : Count == 1, "%s: the driver learns the colors %lu times\n", Name, Count);
    ok(Told == (Again ? 3 : 0), "%s: after the mode set the driver hears the colors of monitors %lx\n", Name, Told);
    FreeCalls(&Calls);
}

static LONG SetColors(const DISPLAYCONFIG_PATH_TARGET_INFO *Target, DISPLAYCONFIG_DEVICE_INFO_TYPE Type, UINT32 Value)
{
    DISPLAYCONFIG_SET_HDR_STATE State;

    FillHeader(&State.header, Target, Type, sizeof(State));
    State.value = Value;
    return DisplayConfigSetDeviceInfo(&State.header);
}

START_TEST(colors)
{
    static const struct
    {
        const char *Name;
        BOOL WideColors, Pq;
        ULONG Bits;
        UCHAR HdmiDepths;
        BOOL Supported;
    } Monitors[] =
    {
        {"a plain monitor", FALSE, FALSE, 0, 0, FALSE},
        {"10 bits", FALSE, FALSE, 10, 0, FALSE},
        {"BT.2020 colors and 10 bits", TRUE, FALSE, 10, 0, FALSE},
        {"PQ without a depth", TRUE, TRUE, 0, 0, FALSE},
        {"PQ and 8 bits", TRUE, TRUE, 8, 0, FALSE},
        {"PQ and 10 bits", TRUE, TRUE, 10, 0, TRUE},
        {"PQ and 12 bits", TRUE, TRUE, 12, 0, TRUE},
        {"PQ and HDMI", TRUE, TRUE, 0, 0x80, FALSE},
        {"PQ and HDMI with 30 bits", TRUE, TRUE, 0, 0x90, TRUE},
        {"PQ and HDMI with 36 bits", TRUE, TRUE, 0, 0xA0, TRUE},
    };
    static const COLORREF Color = RGB(20, 40, 60);
    static const DISPLAYCONFIG_DEVICE_INFO_TYPE Types[] = {DISPLAYCONFIG_DEVICE_INFO_SET_HDR_STATE, DISPLAYCONFIG_DEVICE_INFO_SET_ADVANCED_COLOR_STATE};
    DISPLAYCONFIG_PATH_TARGET_INFO Target;
    ULONG Monitor, Type, On;
    WCHAR Name[32];
    HWND Window = NULL;
    LONG64 First;
    LONG Error;
    DEVMODEW Mode;
    GPU Gpu;

    if (!OpenHead(&Gpu))
        return;
    Connect(&Gpu, 0);
    WaitForPicture(&Gpu, 0);
    for (Monitor = 0; Monitor < ARRAYSIZE(Monitors); Monitor++)
    {
        First = GpuMark(&Gpu);
        ShowColorMonitor(&Gpu, Monitors[Monitor].WideColors, Monitors[Monitor].Pq, Monitors[Monitor].Bits,
                         Monitors[Monitor].HdmiDepths);
        CheckArrival(&Gpu, First, Monitors[Monitor].Pq, Monitors[Monitor].Name);
        if (!FindOutput(&Gpu, 1, Name) || !FindTarget(Name, &Target))
        {
            ok(FALSE, "%s: no path\n", Monitors[Monitor].Name);
            continue;
        }
        if (Monitors[Monitor].Supported)
            Window = CoverMonitor(&Gpu, 1, &Color, &Mode);
        CheckColors(&Target, Monitors[Monitor].Supported, FALSE, Monitors[Monitor].Name, "at first");
        CheckOutput(Name, Monitors[Monitor].Pq, FALSE, Monitors[Monitor].Name, "at first");
        for (Type = 0; Type < ARRAYSIZE(Types); Type++)
        {
            for (On = 1; On < 2; On--)
            {
                First = GpuMark(&Gpu);
                Error = SetColors(&Target, Types[Type], On);
                ok(Error == (Monitors[Monitor].Supported ? ERROR_SUCCESS : ERROR_NOT_SUPPORTED), "%s: setting type %d to %lu returned %ld\n",
                   Monitors[Monitor].Name, Types[Type], On, Error);
                if (Monitors[Monitor].Supported)
                    CheckDriver(&Gpu, Window, First, On, Monitors[Monitor].Name);
                CheckColors(&Target, Monitors[Monitor].Supported, On && Monitors[Monitor].Supported, Monitors[Monitor].Name, On ? "on" : "off");
                CheckOutput(Name, Monitors[Monitor].Pq, On && Monitors[Monitor].Supported, Monitors[Monitor].Name, On ? "on" : "off");
            }
        }
        Error = SetColors(&Target, DISPLAYCONFIG_DEVICE_INFO_SET_WCG_STATE, 1);
        ok(Error == ERROR_NOT_SUPPORTED, "%s: wide color without HDR returned %ld\n", Monitors[Monitor].Name, Error);
        CheckColors(&Target, Monitors[Monitor].Supported, FALSE, Monitors[Monitor].Name, "after wide color");
        if (Window)
            DestroyWindow(Window);
        Window = NULL;
    }
    GpuClose(&Gpu);
}

/* The answer about advanced color, version 2: 0x11 for HDR that is off, 0x33 when it is on */
ULONG HdrState(const GPU *Gpu, ULONG Head)
{
    DISPLAYCONFIG_PATH_TARGET_INFO Target;
    WCHAR Name[CCHDEVICENAME];

    return FindOutput(Gpu, Head, Name) && FindTarget(Name, &Target) ? GetColors(&Target).Value2 : ~0u;
}

LONG SetHdr(const GPU *Gpu, ULONG Head, BOOL On)
{
    DISPLAYCONFIG_PATH_TARGET_INFO Target;
    WCHAR Name[CCHDEVICENAME];

    if (!FindOutput(Gpu, Head, Name) || !FindTarget(Name, &Target))
        return ERROR_NOT_FOUND;
    return SetColors(&Target, DISPLAYCONFIG_DEVICE_INFO_SET_HDR_STATE, On);
}

/* The panel of the machine is there from the start. The system asks for it once, and takes what its link can do from that answer */
START_TEST(panel)
{
    const TESTGPU_TRACE_RECORD *Start;
    ULONG Index, Asked = 0;
    CALLS Calls;
    GPU Gpu;

    if (!GpuOpen(&Gpu))
        return;
    Calls = GpuCalls(&Gpu, 0);
    Start = FindCall(&Calls, TestGpuStartDevice, 0);
    ok(Start != NULL, "The start of the driver is not recorded\n");
    if (!Start || !(Start->Arguments[5] & TESTGPU_OPTION_PANEL))
    {
        skip("The driver has no panel\n");
        FreeCalls(&Calls);
        GpuClose(&Gpu);
        return;
    }
    FreeCalls(&Calls);
    WaitForPicture(&Gpu, TESTGPU_PANEL);
    Calls = GpuCalls(&Gpu, 0);
    for (Index = 0; Index < Calls.Count; Index++)
    {
        const TESTGPU_TRACE_RECORD *Record = &Calls.Records[Index];

        if (Record->Ddi == TestGpuQueryAdapterInfo && (Record->Arguments[0] == TESTGPU_QUERY_PANEL ||
                                                       Record->Arguments[0] == TESTGPU_QUERY_PANEL2))
        {
            ok(Record->Arguments[3] == TESTGPU_PANEL, "Monitor %I64u is asked about as a panel\n", Record->Arguments[3]);
            ok(Record->Arguments[0] == TESTGPU_QUERY_PANEL2, "The panel is asked with type %I64u\n", Record->Arguments[0]);
            Asked++;
        }
        ok(Record->Ddi != TestGpuUpdateMonitorLinkInfo || Record->Arguments[0] != TESTGPU_PANEL, "The panel is asked about its link again\n");
    }
    ok(Asked == 1, "The panel is asked about %lu times\n", Asked);
    FreeCalls(&Calls);
    ok(HdrState(&Gpu, TESTGPU_PANEL) == 0x11, "The answer about HDR is %lx\n", HdrState(&Gpu, TESTGPU_PANEL));
    GpuClose(&Gpu);
}

/* What the monitor gets of the desktop with HDR on and off, for a compositor that draws in software:
 * the Direct3D driver of the test GPU has no shaders. Windows 11 refuses HDR (ERROR_GEN_FAILURE) without that driver */
START_TEST(whitelevel)
{
    static const COLORREF Colors[] = {RGB(255, 255, 255), RGB(20, 40, 60), RGB(255, 128, 1)};
    DISPLAYCONFIG_PATH_TARGET_INFO Target;
    COLORREF Color = Colors[0];
    WCHAR Name[CCHDEVICENAME];
    ULONG Index, Round;
    HWND Window;
    DEVMODEW Mode;
    LONG Error;
    GPU Gpu;

    if (!is_reactos())
    {
        skip("Windows needs a Direct3D driver that draws\n");
        return;
    }
    if (!OpenHead(&Gpu))
        return;
    Connect(&Gpu, 0);
    WaitForPicture(&Gpu, 0);
    ShowColorMonitor(&Gpu, TRUE, TRUE, 10, 0);
    if (!FindOutput(&Gpu, 1, Name) || !FindTarget(Name, &Target))
    {
        ok(FALSE, "The monitor has no path\n");
        GpuClose(&Gpu);
        return;
    }
    Window = CoverMonitor(&Gpu, 1, &Color, &Mode);
    for (Round = 0; Round < 5; Round++)
    {
        if (Round != 0)
        {
            Error = SetColors(&Target, DISPLAYCONFIG_DEVICE_INFO_SET_HDR_STATE, Round & 1);
            ok(Error == ERROR_SUCCESS, "Round %lu: switching HDR returned %ld\n", Round, Error);
        }
        for (Index = 0; Index < ARRAYSIZE(Colors); Index++)
        {
            Color = Colors[Index];
            WaitForPixel(&Gpu, Window, &Color, Round & 1, Round & 1 ? "HDR" : "SDR");
        }
    }
    DestroyWindow(Window);
    GpuClose(&Gpu);
}

/* What the registry keeps for one of the monitors below: the choice, or MAXDWORD when there is none */
static ULONG KeptChoice(ULONG Bits)
{
    const WCHAR *Path = Bits == 10 ? L"SYSTEM\\CurrentControlSet\\Control\\GraphicsDrivers\\MonitorDataStore\\LBN00A2162_01_07EA_EE" :
                                     L"SYSTEM\\CurrentControlSet\\Control\\GraphicsDrivers\\MonitorDataStore\\LBN00A4164_01_07EA_DA";
    ULONG Value = 0, Size = sizeof(Value);

    if (RegGetValueW(HKEY_LOCAL_MACHINE, Path, L"HDREnabled", RRF_RT_REG_DWORD, NULL, &Value, &Size) != ERROR_SUCCESS)
        return MAXDWORD;
    return Value;
}

/* The choice of HDR belongs to the monitor, not to the output: each one comes back with its own */
START_TEST(hdrmemory)
{
    static const struct {ULONG Bits; LONG Set;} Steps[] =
        {{10, 1}, {12, -1}, {10, -1}, {10, 0}, {12, 1}, {10, -1}, {12, 0}, {10, 1}, {12, -1}, {10, -1}, {10, 0}, {10, -1}, {12, -1}};
    ULONG Chosen[2] = {KeptChoice(10), KeptChoice(12)};
    ULONG Step, State, *Choice;
    LONG Error;
    GPU Gpu;

    if (!OpenHead(&Gpu))
        return;
    Connect(&Gpu, 0);
    WaitForPicture(&Gpu, 0);
    for (Step = 0; Step < ARRAYSIZE(Steps); Step++)
    {
        Choice = &Chosen[Steps[Step].Bits == 12];
        ShowColorMonitor(&Gpu, TRUE, TRUE, Steps[Step].Bits, 0);
        State = HdrState(&Gpu, 1);
        ok(State == (*Choice == 1 ? 0x33 : 0x11), "Step %lu: the monitor of %lu bits arrives with state %lx, chosen was %ld\n", Step,
           Steps[Step].Bits, State, *Choice);
        ok(KeptChoice(Steps[Step].Bits) == *Choice, "Step %lu: the registry keeps %ld instead of %ld\n", Step, KeptChoice(Steps[Step].Bits), *Choice);
        if (Steps[Step].Set < 0)
            continue;
        Error = SetHdr(&Gpu, 1, Steps[Step].Set);
        ok(Error == ERROR_SUCCESS, "Step %lu: setting HDR to %ld returned %ld\n", Step, Steps[Step].Set, Error);
        *Choice = Steps[Step].Set;
        State = HdrState(&Gpu, 1);
        ok(State == (*Choice ? 0x33 : 0x11), "Step %lu: HDR %ld gives state %lx\n", Step, *Choice, State);
        ok(KeptChoice(Steps[Step].Bits) == *Choice, "Step %lu: the registry keeps %ld after choosing %ld\n", Step, KeptChoice(Steps[Step].Bits), *Choice);
    }
    GpuClose(&Gpu);
}
