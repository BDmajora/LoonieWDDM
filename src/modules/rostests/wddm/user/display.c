/*
 * PROJECT:     LiberNT WDDM tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tests monitor arrival, mode setting and scanout on the test GPU
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "gpu.h"
#include <dwmapi.h>
#include <winternl.h>

#define THREAD_STATE_WAITING 5

BOOL FindOutput(const GPU *Gpu, ULONG Source, WCHAR *Name)
{
    D3DKMT_OPENADAPTERFROMGDIDISPLAYNAME Open;
    D3DKMT_CLOSEADAPTER Close;
    DISPLAY_DEVICEW Device;
    BOOL Found = FALSE;
    NTSTATUS Status;
    ULONG Index;

    for (Index = 0; !Found; Index++)
    {
        ZeroMemory(&Device, sizeof(Device));
        Device.cb = sizeof(Device);
        if (!EnumDisplayDevicesW(NULL, Index, &Device, 0))
            break;
        ZeroMemory(&Open, sizeof(Open));
        wcscpy(Open.DeviceName, Device.DeviceName);
        Status = D3DKMTOpenAdapterFromGdiDisplayName(&Open);
        trace("%ls \"%ls\" flags %08lx: status %08lx, adapter %08lx:%08lx source %u\n", Device.DeviceName, Device.DeviceString,
              Device.StateFlags, Status, Open.AdapterLuid.HighPart, Open.AdapterLuid.LowPart, Open.VidPnSourceId);
        if (Status != STATUS_SUCCESS)
            continue;
        Found = !memcmp(&Open.AdapterLuid, &Gpu->Luid, sizeof(LUID)) && Open.VidPnSourceId == Source;
        if (Found)
            wcscpy(Name, Device.DeviceName);
        Close.hAdapter = Open.hAdapter;
        D3DKMTCloseAdapter(&Close);
    }
    return Found;
}

#define BUFFERS     3
#define LARGE       0x3000000
#define COLOR(n)    (0xFF102030 + (n) * 0x00404040)

typedef struct _SCREEN
{
    CLIENT Client;
    ULONG Head;
    ULONG Width;
    ULONG Height;
    D3DKMT_HANDLE Primary[BUFFERS];
    ULONG Picture[BUFFERS];
    UINT PresentCount;
    BOOL MayBeLost;
} SCREEN;

static ULONG ReadHead(const SCREEN *Screen, ULONG Register)
{
    return GpuRead(Screen->Client.Gpu, TESTGPU_HEAD(Screen->Head, Register));
}

static void WriteHead(const SCREEN *Screen, ULONG Register, ULONG Value)
{
    GpuWrite(Screen->Client.Gpu, TESTGPU_HEAD(Screen->Head, Register), Value);
}

static void WaitForModeSet(const GPU *Gpu, CALLS *Calls, LONG64 First)
{
    const TESTGPU_TRACE_RECORD *Record;

    for (;;)
    {
        *Calls = GpuCalls(Gpu, First);
        Record = FindCall(Calls, TestGpuSetTimings, 0);
        if (!Record)
            Record = FindCall(Calls, TestGpuCommitVidPn, 0);
        if (Record && Record->Status != TESTGPU_TRACE_PENDING)
            return;
        FreeCalls(Calls);
        SwitchToThread();
    }
}

static void WaitForFlipCalls(const GPU *Gpu, CALLS *Calls, LONG64 First, ULONG Count)
{
    ULONG Index, Finished;

    for (;;)
    {
        *Calls = GpuCalls(Gpu, First);
        for (Index = 0, Finished = 0; Index < Calls->Count; Index++)
        {
            const TESTGPU_TRACE_RECORD *Record = &Calls->Records[Index];

            if ((Record->Ddi == TestGpuSetVidPnSourceAddress || Record->Ddi == TestGpuSetVidPnSourceAddressMpo3) &&
                Record->Status != TESTGPU_TRACE_PENDING)
                Finished++;
        }
        if (Finished >= Count)
            return;
        FreeCalls(Calls);
        SwitchToThread();
    }
}

void Connect(const GPU *Gpu, ULONG Head)
{
    LONG64 First = GpuMark(Gpu);
    CALLS Calls;

    if (GpuRead(Gpu, TESTGPU_HEAD(Head, TESTGPU_HEAD_CONNECTED)))
        return;
    GpuWrite(Gpu, TESTGPU_HEAD(Head, TESTGPU_HEAD_CONNECTED), 1);
    WaitForModeSet(Gpu, &Calls, First);
    CheckCalls(&Calls);
    FreeCalls(&Calls);
}

static NTSTATUS SetOwner(CLIENT *Client, D3DDDI_VIDEO_PRESENT_SOURCE_ID Source, D3DKMT_VIDPNSOURCEOWNER_TYPE Type)
{
    D3DKMT_SETVIDPNSOURCEOWNER Args = {Client->Device, &Type, &Source, 1};

    return D3DKMTSetVidPnSourceOwner(&Args);
}

static NTSTATUS SetMode(SCREEN *Screen, D3DKMT_HANDLE Primary)
{
    D3DKMT_SETDISPLAYMODE Args = {0};

    Args.hDevice = Screen->Client.Device;
    Args.hPrimaryAllocation = Primary;
    Args.ScanLineOrdering = D3DDDI_VSSLO_PROGRESSIVE;
    Args.DisplayOrientation = D3DDDI_ROTATION_IDENTITY;
    return D3DKMTSetDisplayMode(&Args);
}

static NTSTATUS Present(const CLIENT *Client, D3DKMT_PRESENT *Args)
{
    D3DKMT_SUBMITPRESENTTOHWQUEUE Submit = {0};
    D3DKMT_HANDLE Queue = Client->HwQueue;
    NTSTATUS Status;

    if (!Queue)
        return D3DKMTPresent(Args);
    Submit.hHwQueues = &Queue;
    Submit.PrivatePresentData = *Args;
    Status = D3DKMTSubmitPresentToHwQueue(&Submit);
    *Args = Submit.PrivatePresentData;
    return Status;
}

static NTSTATUS Flip(SCREEN *Screen, ULONG Buffer, D3DDDI_FLIPINTERVAL_TYPE Interval)
{
    D3DKMT_PRESENT Args = {0};

    Args.hContext = Screen->Client.Context;
    Args.hWindow = GetDesktopWindow();
    Args.VidPnSourceId = Screen->Head;
    Args.hSource = Screen->Primary[Buffer];
    Args.FlipInterval = Interval;
    Args.PresentCount = ++Screen->PresentCount;
    Args.Flags.Flip = 1;
    Args.Flags.PresentCountValid = 1;
    return Present(&Screen->Client, &Args);
}

/* The device computes the checksum from the pixels it scans out, so equal checksums mean an equal picture */
static ULONG PictureOf(ULONG Color, ULONG Width, ULONG Height)
{
    ULONG64 Count = (ULONG64)Width * Height;
    ULONG Crc = 0xFFFFFFFF, Bit;

    while (Count--)
    {
        Crc ^= Color;
        for (Bit = 0; Bit < 32; Bit++)
            Crc = (Crc >> 1) ^ (0xEDB88320 & (0 - (Crc & 1)));
    }
    return ~Crc;
}

static BOOL CreateScreenAt(SCREEN *Screen, const GPU *Gpu, ULONG Head, ULONG Width, ULONG Height, ULONG Refresh)
{
    NTSTATUS Status;
    ULONG Index;

    ZeroMemory(Screen, sizeof(*Screen));
    Screen->Head = Head;
    Screen->Width = Width;
    Screen->Height = Height;
    if (!CreateClient(&Screen->Client, Gpu, 0))
        return FALSE;
    for (Index = 0; Index < BUFFERS; Index++)
    {
        Screen->Primary[Index] = CreatePrimaryAt(&Screen->Client, Head, Width, Height, Refresh);
        Status = MakeResident(&Screen->Client, Screen->Primary[Index]);
        ok(Status == STATUS_SUCCESS, "Making primary %lu resident failed: %08lx\n", Index, Status);
        QueueFill(&Screen->Client, Screen->Primary[Index], 0, Width * Height * 4, COLOR(Index));
        Screen->Picture[Index] = PictureOf(COLOR(Index), Width, Height);
    }
    Status = Submit(&Screen->Client);
    ok(Status == STATUS_SUCCESS, "Filling the primaries failed: %08lx\n", Status);
    Status = WaitForIdle(&Screen->Client);
    ok(Status == STATUS_SUCCESS, "D3DKMTWaitForIdle failed: %08lx\n", Status);
    WriteHead(Screen, TESTGPU_HEAD_CONTROL, ReadHead(Screen, TESTGPU_HEAD_CONTROL) | TESTGPU_CONTROL_MANUAL);
    Status = SetOwner(&Screen->Client, Head, D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVE);
    ok(Status == STATUS_SUCCESS, "D3DKMTSetVidPnSourceOwner failed: %08lx\n", Status);
    Status = SetMode(Screen, Screen->Primary[0]);
    ok(Status == STATUS_SUCCESS, "D3DKMTSetDisplayMode failed: %08lx\n", Status);
    return Status == STATUS_SUCCESS;
}

static BOOL CreateScreen(SCREEN *Screen, const GPU *Gpu, ULONG Head, ULONG Width, ULONG Height)
{
    return CreateScreenAt(Screen, Gpu, Head, Width, Height, 0);
}

static void DestroyScreen(SCREEN *Screen)
{
    NTSTATUS Status;
    ULONG Index;

    WriteHead(Screen, TESTGPU_HEAD_CONTROL, ReadHead(Screen, TESTGPU_HEAD_CONTROL) & ~TESTGPU_CONTROL_MANUAL);
    Status = SetOwner(&Screen->Client, Screen->Head, D3DKMT_VIDPNSOURCEOWNER_UNOWNED);
    ok(Status == STATUS_SUCCESS || (Status == STATUS_DEVICE_REMOVED && Screen->MayBeLost),
       "Giving the source back failed: %08lx\n", Status);
    for (Index = 0; Index < BUFFERS; Index++)
        DestroyMemory(&Screen->Client, Screen->Primary[Index]);
    DestroyClient(&Screen->Client);
}

static LONG Shown(const SCREEN *Screen)
{
    ULONG Crc = ReadHead(Screen, TESTGPU_HEAD_CRC), Index;

    for (Index = 0; Index < BUFFERS; Index++)
    {
        if (Screen->Picture[Index] == Crc)
            return (LONG)Index;
    }
    return -1;
}

static void CheckPicture(const SCREEN *Screen, ULONG Buffer, const char *When)
{
    LONG Picture = Shown(Screen);

    ok(Picture == (LONG)Buffer, "%s: the monitor shows picture %ld (checksum %08lx), not %lu\n", When, Picture,
       ReadHead(Screen, TESTGPU_HEAD_CRC), Buffer);
}

static void Step(const SCREEN *Screen)
{
    WriteHead(Screen, TESTGPU_HEAD_STEP, 1);
}

static void test_flips(const GPU *Gpu)
{
    LONG64 First;
    SCREEN Screen;
    NTSTATUS Status;
    CALLS Calls;
    ULONG Index;

    Connect(Gpu, 0);
    if (!CreateScreen(&Screen, Gpu, 0, 1024, 768))
        return;
    Step(&Screen);
    CheckPicture(&Screen, 0, "after the mode set");

    First = GpuMark(Gpu);
    Status = Flip(&Screen, 1, D3DDDI_FLIPINTERVAL_IMMEDIATE);
    ok(Status == STATUS_SUCCESS, "Immediate flip failed: %08lx\n", Status);
    if (Status != STATUS_SUCCESS)
    {
        Calls = GpuCalls(Gpu, First);
        PrintCalls(&Calls);
        FreeCalls(&Calls);
        DestroyScreen(&Screen);
        return;
    }
    WaitForFlipCalls(Gpu, &Calls, First, 1);
    FreeCalls(&Calls);
    CheckPicture(&Screen, 1, "after an immediate flip");
    Step(&Screen);

    for (Index = 0; Index < 6; Index++)
    {
        First = GpuMark(Gpu);
        Status = Flip(&Screen, (Index + 2) % BUFFERS, D3DDDI_FLIPINTERVAL_ONE);
        ok(Status == STATUS_SUCCESS, "Flip %lu failed: %08lx\n", Index, Status);
        WaitForFlipCalls(Gpu, &Calls, First, 1);
        FreeCalls(&Calls);
        CheckPicture(&Screen, (Index + 1) % BUFFERS, "before the vertical blank");
        Step(&Screen);
        CheckPicture(&Screen, (Index + 2) % BUFFERS, "after the vertical blank");
    }
    Calls = GpuCalls(Gpu, First);
    PrintCalls(&Calls);
    CheckCalls(&Calls);
    FreeCalls(&Calls);
    DestroyScreen(&Screen);
}

static void WaitForFlips(const SCREEN *Screen, LONG64 First, ULONG Count)
{
    CALLS Calls;

    WaitForFlipCalls(Screen->Client.Gpu, &Calls, First, Count);
    FreeCalls(&Calls);
}

static void EndTest(SCREEN *Screen, LONG64 First, const char *Name)
{
    D3DKMT_DEVICEEXECUTION_STATE State = DeviceState(&Screen->Client);
    CALLS Calls = GpuCalls(Screen->Client.Gpu, First);
    ULONG Resets = CountCalls(&Calls, TestGpuResetFromTimeout) + CountCalls(&Calls, TestGpuResetEngine);

    ok(Resets == 0 || Screen->MayBeLost, "%s: the GPU was reset %lu times\n", Name, Resets);
    ok(Resets != 0 || State == D3DKMT_DEVICEEXECUTION_ACTIVE, "%s: the device is in state %d\n", Name, State);
    trace("%s: %lu resets, device state %d\n", Name, Resets, State);
    printf("calls of %s:\n", Name);
    PrintCalls(&Calls);
    CheckCalls(&Calls);
    FreeCalls(&Calls);
    DestroyScreen(Screen);
}

static void test_queued_flips(const GPU *Gpu)
{
    LONG64 First;
    SCREEN Screen;
    NTSTATUS Status;
    ULONG Index;

    if (!CreateScreen(&Screen, Gpu, 0, 1024, 768))
        return;
    Step(&Screen);
    First = GpuMark(Gpu);
    for (Index = 0; Index < 2; Index++)
    {
        Status = Flip(&Screen, Index + 1, D3DDDI_FLIPINTERVAL_ONE);
        ok(Status == STATUS_SUCCESS, "Flip %lu failed: %08lx\n", Index, Status);
    }
    for (Index = 0; Index < 2; Index++)
    {
        WaitForFlips(&Screen, First, Index + 1);
        CheckPicture(&Screen, Index, "before the vertical blank");
        Step(&Screen);
        CheckPicture(&Screen, Index + 1, "after the vertical blank");
    }
    EndTest(&Screen, First, "queued flips");
}

/* A mode set comes after the flips presented before it, whether the device already has them or not */
typedef struct _MODE_SET
{
    SCREEN *Screen;
    NTSTATUS Status;
} MODE_SET;

static DWORD WINAPI ModeSetThread(void *Context)
{
    MODE_SET *ModeSet = Context;

    ModeSet->Status = SetMode(ModeSet->Screen, ModeSet->Screen->Primary[0]);
    return 0;
}

/* A mode set waits for the flips before it, so vertical blanks have to come while it runs */
static NTSTATUS SetModeOverFlips(SCREEN *Screen, ULONG Flips)
{
    MODE_SET ModeSet = {Screen, STATUS_PENDING};
    LONG64 First = GpuMark(Screen->Client.Gpu);
    ULONG Index, Shown = 0;
    HANDLE Thread;
    CALLS Calls;

    Thread = CreateThread(NULL, 0, ModeSetThread, &ModeSet, 0, NULL);
    ok(Thread != NULL, "CreateThread failed: %lu\n", GetLastError());
    if (!Thread)
        return STATUS_UNSUCCESSFUL;
    while (WaitForSingleObject(Thread, 0) == WAIT_TIMEOUT)
    {
        Step(Screen);
        SwitchToThread();
    }
    CloseHandle(Thread);
    Calls = GpuCalls(Screen->Client.Gpu, First);
    for (Index = 0; Index < Calls.Count && Calls.Records[Index].Ddi != TestGpuCommitVidPn; Index++)
        Shown += Calls.Records[Index].Ddi == TestGpuNotifyVSync;
    ok(Shown >= Flips, "The mode set went ahead after %lu vertical blanks with %lu flips pending\n", Shown, Flips);
    PrintCalls(&Calls);
    FreeCalls(&Calls);
    return ModeSet.Status;
}

static DWORD WINAPI IdleThread(void *Parameter)
{
    return WaitForIdle(Parameter);
}

/* Anything else that flips on this screen finishes only at a refresh */
static NTSTATUS IdleWithRefreshes(SCREEN *Screen)
{
    HANDLE Thread = CreateThread(NULL, 0, IdleThread, &Screen->Client, 0, NULL);
    DWORD Status = STATUS_UNSUCCESSFUL;

    ok(Thread != NULL, "CreateThread failed: %lu\n", GetLastError());
    if (!Thread)
        return STATUS_UNSUCCESSFUL;
    while (WaitForSingleObject(Thread, 0) == WAIT_TIMEOUT)
    {
        Step(Screen);
        SwitchToThread();
    }
    GetExitCodeThread(Thread, &Status);
    CloseHandle(Thread);
    return Status;
}

static void test_overtaken_flips(const GPU *Gpu, ULONG Flips)
{
    LONG64 First;
    SCREEN Screen;
    NTSTATUS Status;
    ULONG Index;

    if (!CreateScreen(&Screen, Gpu, 0, 1024, 768))
        return;
    Step(&Screen);
    First = GpuMark(Gpu);
    for (Index = 0; Index < Flips; Index++)
    {
        Status = Flip(&Screen, Index + 1, D3DDDI_FLIPINTERVAL_ONE);
        ok(Status == STATUS_SUCCESS, "Flip %lu of %lu failed: %08lx\n", Index, Flips, Status);
    }
    WaitForFlips(&Screen, First, 1);
    Status = SetModeOverFlips(&Screen, Flips);
    ok(Status == STATUS_SUCCESS, "Setting the mode over %lu pending flips failed: %08lx\n", Flips, Status);
    Step(&Screen);
    CheckPicture(&Screen, 0, "after the mode set");
    Status = IdleWithRefreshes(&Screen);
    ok(Status == STATUS_SUCCESS, "D3DKMTWaitForIdle after the mode set failed: %08lx\n", Status);
    Step(&Screen);
    CheckPicture(&Screen, 0, "a refresh after the mode set");
    First = GpuMark(Gpu);
    for (Index = 0; Index < 2; Index++)
    {
        Status = Flip(&Screen, Index + 1, D3DDDI_FLIPINTERVAL_ONE);
        ok(Status == STATUS_SUCCESS, "Flip %lu after the mode set failed: %08lx\n", Index, Status);
        WaitForFlips(&Screen, First, Index + 1);
        CheckPicture(&Screen, Index, "before the vertical blank that follows the mode set");
        Step(&Screen);
        CheckPicture(&Screen, Index + 1, "after the vertical blank that follows the mode set");
    }
    EndTest(&Screen, First, "overtaken flips");
}

static void test_overtaken_flip(const GPU *Gpu)
{
    test_overtaken_flips(Gpu, 1);
    test_overtaken_flips(Gpu, 2);
}

static void test_late_flip(const GPU *Gpu)
{
    LONG64 First;
    SCREEN Screen;
    NTSTATUS Status;
    ULONG Index;

    if (!CreateScreen(&Screen, Gpu, 0, 1024, 768))
        return;
    Step(&Screen);
    First = GpuMark(Gpu);
    WriteHead(&Screen, TESTGPU_HEAD_DELAY, 3);
    Status = Flip(&Screen, 1, D3DDDI_FLIPINTERVAL_ONE);
    ok(Status == STATUS_SUCCESS, "Flip failed: %08lx\n", Status);
    WaitForFlips(&Screen, First, 1);
    for (Index = 0; Index < 3; Index++)
    {
        Step(&Screen);
        CheckPicture(&Screen, 0, "while the flip is late");
    }
    WriteHead(&Screen, TESTGPU_HEAD_DELAY, 0);
    Step(&Screen);
    CheckPicture(&Screen, 1, "after the late flip");
    Status = Flip(&Screen, 2, D3DDDI_FLIPINTERVAL_ONE);
    ok(Status == STATUS_SUCCESS, "The flip after the late one failed: %08lx\n", Status);
    WaitForFlips(&Screen, First, 2);
    Step(&Screen);
    CheckPicture(&Screen, 2, "after the next flip");
    EndTest(&Screen, First, "late flip");
}

static void test_lost_interrupt(const GPU *Gpu)
{
    LONG64 First;
    SCREEN Screen;
    NTSTATUS Status;

    if (!CreateScreen(&Screen, Gpu, 0, 1024, 768))
        return;
    Step(&Screen);
    First = GpuMark(Gpu);
    WriteHead(&Screen, TESTGPU_HEAD_LOSE_VBLANKS, 1);
    Status = Flip(&Screen, 1, D3DDDI_FLIPINTERVAL_ONE);
    ok(Status == STATUS_SUCCESS, "Flip failed: %08lx\n", Status);
    WaitForFlips(&Screen, First, 1);
    Step(&Screen);
    CheckPicture(&Screen, 1, "after the vertical blank without an interrupt");
    Status = Flip(&Screen, 2, D3DDDI_FLIPINTERVAL_ONE);
    ok(Status == STATUS_SUCCESS, "The flip after the lost interrupt failed: %08lx\n", Status);
    Step(&Screen);
    WaitForFlips(&Screen, First, 2);
    Step(&Screen);
    CheckPicture(&Screen, 2, "after the next flip");
    EndTest(&Screen, First, "lost interrupt");
}

/* The device ignores the first v-sync flip and never shows it, as a GTX 960 was seen to do */
/* Windows 11 resets the GPU when a flip gets lost. Showing the picture without a reset is allowed too. */
static void test_dropped_flip(const GPU *Gpu)
{
    LONG64 First;
    SCREEN Screen;
    NTSTATUS Status;

    if (!CreateScreen(&Screen, Gpu, 0, 1024, 768))
        return;
    Step(&Screen);
    First = GpuMark(Gpu);
    Screen.MayBeLost = TRUE;
    WriteHead(&Screen, TESTGPU_HEAD_DROP_VSYNC, 1);
    Status = Flip(&Screen, 1, D3DDDI_FLIPINTERVAL_ONE);
    ok(Status == STATUS_SUCCESS, "Flip failed: %08lx\n", Status);
    WaitForFlips(&Screen, First, 1);
    Step(&Screen);
    CheckPicture(&Screen, 0, "after the dropped flip");
    WriteHead(&Screen, TESTGPU_HEAD_CONTROL, ReadHead(&Screen, TESTGPU_HEAD_CONTROL) & ~TESTGPU_CONTROL_MANUAL);
    Status = Flip(&Screen, 2, D3DDDI_FLIPINTERVAL_ONE);
    trace("the flip after the dropped one returned %08lx\n", Status);
    Status = WaitForIdle(&Screen.Client);
    trace("waiting for idle returned %08lx\n", Status);
    EndTest(&Screen, First, "dropped flip");
}

static void test_arrival(const GPU *Gpu)
{
    LONG64 First = GpuMark(Gpu);
    WCHAR Name[32];
    DEVMODEW Mode = {0};
    ULONG Index;
    CALLS Calls;

    ok(!(GpuRead(Gpu, TESTGPU_HEAD(0, TESTGPU_HEAD_CONTROL)) & TESTGPU_CONTROL_ENABLE), "Head 0 runs without a monitor\n");
    GpuWrite(Gpu, TESTGPU_HEAD(0, TESTGPU_HEAD_CONNECTED), 1);
    WaitForCall(Gpu, &Calls, First, TestGpuNotifyHotplug, 0);
    FreeCalls(&Calls);
    WaitForModeSet(Gpu, &Calls, First);
    PrintCalls(&Calls);
    CheckCalls(&Calls);
    FreeCalls(&Calls);
    if (!FindOutput(Gpu, 0, Name))
    {
        ok(FALSE, "Source 0 of the test GPU has no display device\n");
        return;
    }
    Mode.dmSize = sizeof(Mode);
    for (Index = 0; EnumDisplaySettingsW(Name, Index, &Mode); Index++)
        trace("mode %lu: %lux%lux%lu@%lu\n", Index, Mode.dmPelsWidth, Mode.dmPelsHeight, Mode.dmBitsPerPel, Mode.dmDisplayFrequency);
}

static void HoldScreen(const GPU *Gpu, const char *Ready)
{
    HANDLE Event = OpenEventA(EVENT_MODIFY_STATE, FALSE, Ready);
    SCREEN Screen;
    NTSTATUS Status;
    ULONG Index;

    ok(Event != NULL, "OpenEvent failed: %lu\n", GetLastError());
    if (!Event)
        return;
    if (CreateScreen(&Screen, Gpu, 0, 1024, 768))
    {
        for (Index = 0; Index < 2; Index++)
        {
            Status = Flip(&Screen, Index + 1, D3DDDI_FLIPINTERVAL_ONE);
            ok(Status == STATUS_SUCCESS, "Flip %lu failed: %08lx\n", Index, Status);
        }
    }
    SetEvent(Event);
    WaitForSingleObject(GetCurrentProcess(), INFINITE);
}

static void test_killed_owner(const GPU *Gpu, const char *Program)
{
    const char Name[] = "wddmgpu_test_screen_held";
    HANDLE Event = CreateEventA(NULL, TRUE, FALSE, Name), Handles[2];
    STARTUPINFOA Startup = {sizeof(Startup)};
    D3DKMT_HANDLE Memory[2];
    PROCESS_INFORMATION Child;
    CHAR Command[MAX_PATH];
    CLIENT Client;
    SCREEN Screen;
    NTSTATUS Status;
    ULONG Index, *Data;
    BOOL Started;

    sprintf(Command, "\"%s\" killed %s", Program, Name);
    Started = CreateProcessA(NULL, Command, NULL, NULL, FALSE, 0, NULL, NULL, &Startup, &Child);
    ok(Started, "CreateProcess failed: %lu\n", GetLastError());
    if (!Started)
        return;
    Handles[0] = Event;
    Handles[1] = Child.hProcess;
    ok(WaitForMultipleObjects(2, Handles, FALSE, INFINITE) == WAIT_OBJECT_0, "The child ended early\n");
    TerminateProcess(Child.hProcess, 0);
    WaitForSingleObject(Child.hProcess, INFINITE);
    CloseHandle(Child.hThread);
    CloseHandle(Child.hProcess);
    CloseHandle(Event);
    GpuWrite(Gpu, TESTGPU_HEAD(0, TESTGPU_HEAD_CONTROL),
             GpuRead(Gpu, TESTGPU_HEAD(0, TESTGPU_HEAD_CONTROL)) & ~TESTGPU_CONTROL_MANUAL);

    if (!CreateClient(&Client, Gpu, 0))
        return;
    for (Index = 0; Index < ARRAYSIZE(Memory); Index++)
    {
        Memory[Index] = CreateMemory(&Client, LARGE);
        Status = MakeResident(&Client, Memory[Index]);
        ok(Status == STATUS_SUCCESS, "Making allocation %lu resident failed: %08lx\n", Index, Status);
    }
    QueueFill(&Client, Memory[0], 0, LARGE, 0xB0000001);
    QueueCopy(&Client, Memory[1], 0, Memory[0], 0, LARGE);
    Status = Submit(&Client);
    ok(Status == STATUS_SUCCESS, "Using both allocations failed: %08lx\n", Status);
    Data = LockMemory(&Client, Memory[1]);
    if (Data)
    {
        ok(Data[0] == 0xB0000001 && Data[LARGE / 4 - 1] == 0xB0000001, "The copy has %08lx and %08lx\n", Data[0], Data[LARGE / 4 - 1]);
        UnlockMemory(&Client, Memory[1]);
    }
    for (Index = 0; Index < ARRAYSIZE(Memory); Index++)
        DestroyMemory(&Client, Memory[Index]);
    DestroyClient(&Client);

    if (CreateScreen(&Screen, Gpu, 0, 1024, 768))
    {
        Step(&Screen);
        CheckPicture(&Screen, 0, "for the next owner");
        DestroyScreen(&Screen);
    }
}

static void test_released_owner(const GPU *Gpu)
{
    LONG64 First;
    SCREEN Screen;
    NTSTATUS Status;
    CALLS Calls;

    if (!CreateScreen(&Screen, Gpu, 0, 1024, 768))
        return;
    Step(&Screen);
    CheckPicture(&Screen, 0, "before the release");
    First = GpuMark(Gpu);
    Status = D3DKMTReleaseProcessVidPnSourceOwners(GetCurrentProcess());
    ok(Status == STATUS_SUCCESS, "D3DKMTReleaseProcessVidPnSourceOwners failed: %08lx\n", Status);
    Calls = GpuCalls(Gpu, First);
    ok(FindCall(&Calls, TestGpuSetVidPnSourceVisibility, 0) != NULL, "The source was not hidden\n");
    printf("calls of the release:\n");
    PrintCalls(&Calls);
    FreeCalls(&Calls);
    Status = Flip(&Screen, 1, D3DDDI_FLIPINTERVAL_IMMEDIATE);
    ok(Status != STATUS_SUCCESS, "A flip without the source worked\n");
    trace("flip without the source: %08lx\n", Status);
    Status = SetOwner(&Screen.Client, 0, D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVE);
    ok(Status == STATUS_SUCCESS, "Taking the source again failed: %08lx\n", Status);
    Status = SetMode(&Screen, Screen.Primary[2]);
    ok(Status == STATUS_SUCCESS, "D3DKMTSetDisplayMode failed: %08lx\n", Status);
    Step(&Screen);
    CheckPicture(&Screen, 2, "after taking the source again");
    EndTest(&Screen, First, "released owner");
}

static void FlipAndCheck(SCREEN *Screen, ULONG Buffer, const char *When)
{
    LONG64 First = GpuMark(Screen->Client.Gpu);
    NTSTATUS Status = Flip(Screen, Buffer, D3DDDI_FLIPINTERVAL_ONE);

    ok(Status == STATUS_SUCCESS, "%s: the flip returned %08lx\n", When, Status);
    if (Status != STATUS_SUCCESS)
        return;
    WaitForFlips(Screen, First, 1);
    Step(Screen);
    CheckPicture(Screen, Buffer, When);
}

/* D3DKMTSetDisplayMode scans out a primary of the mode the source has, it does not set another mode */
static void test_other_size(SCREEN *Screen, ULONG Width, ULONG Height)
{
    const GPU *Gpu = Screen->Client.Gpu;
    D3DKMT_HANDLE Primary = CreatePrimary(&Screen->Client, Screen->Head, Width, Height);
    D3DKMT_HANDLE Usual = Screen->Primary[2];
    LONG64 First = GpuMark(Gpu);
    NTSTATUS Status;
    CALLS Calls;

    Status = SetMode(Screen, Primary);
    ok(Status == STATUS_GRAPHICS_PRESENT_MODE_CHANGED, "Setting a primary of %lux%lu returned %08lx\n", Width, Height, Status);
    Step(Screen);
    CheckPicture(Screen, 0, "after the refused mode set");
    Calls = GpuCalls(Gpu, First);
    ok(CountCalls(&Calls, TestGpuCommitVidPn) == 0, "%lux%lu changed the mode\n", Width, Height);
    ok(CountCalls(&Calls, TestGpuSetVidPnSourceAddress) == 0, "%lux%lu is scanned out\n", Width, Height);
    FreeCalls(&Calls);

    /* A flip does not look at the size */
    First = GpuMark(Gpu);
    Screen->Primary[2] = Primary;
    Status = Flip(Screen, 2, D3DDDI_FLIPINTERVAL_ONE);
    Screen->Primary[2] = Usual;
    ok(Status == STATUS_SUCCESS, "Flipping to a primary of %lux%lu returned %08lx\n", Width, Height, Status);
    WaitForFlips(Screen, First, 1);
    Step(Screen);
    FlipAndCheck(Screen, 1, "a flip of the right size");

    Status = DestroyMemory(&Screen->Client, Primary);
    ok(Status == STATUS_SUCCESS, "D3DKMTDestroyAllocation failed: %08lx\n", Status);
    Status = SetMode(Screen, Screen->Primary[0]);
    ok(Status == STATUS_SUCCESS, "D3DKMTSetDisplayMode failed: %08lx\n", Status);
    Step(Screen);
    CheckPicture(Screen, 0, "after the next mode set");
}

typedef enum _PRIMARY_USE
{
    PrimaryUnused,
    PrimaryRefused,
    PrimaryShownBefore,
    PrimaryShown,
    PrimaryUses
} PRIMARY_USE;

/* A source needs a mode set after its owner destroyed a primary of it, even one that was never shown */
static void test_lost_primary(SCREEN *Screen, PRIMARY_USE Use, BOOL OtherDevice, const char *What)
{
    const GPU *Gpu = Screen->Client.Gpu;
    D3DKMT_HANDLE Primary, Usual = Screen->Primary[2];
    CLIENT Other, *Owner = &Screen->Client;
    LONG64 First;
    NTSTATUS Status;
    CALLS Calls;
    BOOL Hidden;

    if (OtherDevice)
    {
        if (!CreateClient(&Other, Gpu, 0))
            return;
        Owner = &Other;
    }
    Primary = Use == PrimaryRefused ? CreatePrimary(Owner, Screen->Head, 800, 600) : CreatePrimary(Owner, Screen->Head, 1024, 768);
    if (Use == PrimaryRefused)
    {
        Status = SetMode(Screen, Primary);
        ok(Status == STATUS_GRAPHICS_PRESENT_MODE_CHANGED, "%s: the mode set returned %08lx\n", What, Status);
    }
    if (Use >= PrimaryShownBefore)
    {
        First = GpuMark(Gpu);
        Screen->Primary[2] = Primary;
        Status = Flip(Screen, 2, D3DDDI_FLIPINTERVAL_ONE);
        Screen->Primary[2] = Usual;
        ok(Status == STATUS_SUCCESS, "%s: the flip returned %08lx\n", What, Status);
        WaitForFlips(Screen, First, 1);
        Step(Screen);
    }
    if (Use == PrimaryShownBefore)
        FlipAndCheck(Screen, 1, What);
    First = GpuMark(Gpu);
    Status = DestroyMemory(Owner, Primary);
    ok(Status == STATUS_SUCCESS, "%s: D3DKMTDestroyAllocation failed: %08lx\n", What, Status);
    Calls = GpuCalls(Gpu, First);
    Hidden = FindCall(&Calls, TestGpuSetVidPnSourceVisibility, 0) != NULL;
    ok(Hidden == !OtherDevice, "%s: the source was%s hidden\n", What, Hidden ? "" : " not");
    if (Hidden == OtherDevice)
        PrintCalls(&Calls);
    FreeCalls(&Calls);
    ok(!(ReadHead(Screen, TESTGPU_HEAD_CONTROL) & TESTGPU_CONTROL_VISIBLE) == !OtherDevice, "%s: control is %lx\n", What,
       ReadHead(Screen, TESTGPU_HEAD_CONTROL));
    First = GpuMark(Gpu);
    Status = Flip(Screen, 2, D3DDDI_FLIPINTERVAL_ONE);
    ok(Status == (OtherDevice ? STATUS_SUCCESS : STATUS_GRAPHICS_PRESENT_MODE_CHANGED), "%s: the next flip returned %08lx\n", What,
       Status);
    if (Status == STATUS_SUCCESS)
    {
        WaitForFlips(Screen, First, 1);
        Step(Screen);
    }
    Status = SetMode(Screen, Screen->Primary[0]);
    ok(Status == STATUS_SUCCESS, "%s: D3DKMTSetDisplayMode failed: %08lx\n", What, Status);
    Step(Screen);
    CheckPicture(Screen, 0, What);
    FlipAndCheck(Screen, 1, What);
    if (OtherDevice)
        DestroyClient(&Other);
}

static void ConnectSecond(const GPU *Gpu)
{
    LONG64 First = GpuMark(Gpu);
    CALLS Calls;
    LONG Error;

    Connect(Gpu, 0);
    Connect(Gpu, 1);
    if (!(GpuRead(Gpu, TESTGPU_HEAD(1, TESTGPU_HEAD_CONTROL)) & TESTGPU_CONTROL_ENABLE))
    {
        Error = SetDisplayConfig(0, NULL, 0, NULL, SDC_APPLY | SDC_TOPOLOGY_EXTEND);
        ok(Error == ERROR_SUCCESS, "Extending the desktop failed: %ld\n", Error);
    }
    ok(GpuRead(Gpu, TESTGPU_HEAD(0, TESTGPU_HEAD_CONTROL)) & TESTGPU_CONTROL_ENABLE, "Head 0 is off\n");
    ok(GpuRead(Gpu, TESTGPU_HEAD(1, TESTGPU_HEAD_CONTROL)) & TESTGPU_CONTROL_ENABLE, "Head 1 is off\n");
    Calls = GpuCalls(Gpu, First);
    printf("calls of the arrival:\n");
    PrintCalls(&Calls);
    CheckCalls(&Calls);
    FreeCalls(&Calls);
}

static void test_two_heads(const GPU *Gpu)
{
    SCREEN Screens[2];
    LONG64 First;
    NTSTATUS Status;
    WCHAR Name[32];
    CALLS Calls;
    ULONG Index;

    ConnectSecond(Gpu);
    ok(FindOutput(Gpu, 0, Name), "Source 0 of the test GPU has no display device\n");
    ok(FindOutput(Gpu, 1, Name), "Source 1 of the test GPU has no display device\n");
    First = GpuMark(Gpu);
    if (!CreateScreen(&Screens[0], Gpu, 0, 1024, 768))
        return;
    if (!CreateScreen(&Screens[1], Gpu, 1, 1024, 768))
    {
        DestroyScreen(&Screens[0]);
        return;
    }
    for (Index = 0; Index < 2; Index++)
        Step(&Screens[Index]);
    CheckPicture(&Screens[0], 0, "head 0 after both mode sets");
    CheckPicture(&Screens[1], 0, "head 1 after both mode sets");

    First = GpuMark(Gpu);
    for (Index = 0; Index < 2; Index++)
    {
        Status = Flip(&Screens[Index], 1, D3DDDI_FLIPINTERVAL_ONE);
        ok(Status == STATUS_SUCCESS, "Flip on head %lu failed: %08lx\n", Index, Status);
    }
    WaitForFlips(&Screens[0], First, 2);
    Step(&Screens[1]);
    CheckPicture(&Screens[1], 1, "head 1 after its vertical blank");
    CheckPicture(&Screens[0], 0, "head 0 after the other head's vertical blank");
    Status = Flip(&Screens[1], 2, D3DDDI_FLIPINTERVAL_ONE);
    ok(Status == STATUS_SUCCESS, "Second flip on head 1 failed: %08lx\n", Status);
    WaitForFlips(&Screens[1], First, 3);
    Step(&Screens[1]);
    CheckPicture(&Screens[1], 2, "head 1 while head 0 still waits");
    CheckPicture(&Screens[0], 0, "head 0 while it still waits");
    Step(&Screens[0]);
    CheckPicture(&Screens[0], 1, "head 0 after its vertical blank");
    CheckPicture(&Screens[1], 2, "head 1 after the other head's vertical blank");

    EndTest(&Screens[1], First, "flips on two heads");
    First = GpuMark(Gpu);
    Status = Flip(&Screens[0], 2, D3DDDI_FLIPINTERVAL_ONE);
    ok(Status == STATUS_SUCCESS, "Flip after the other owner left failed: %08lx\n", Status);
    WaitForFlips(&Screens[0], First, 1);
    Step(&Screens[0]);
    CheckPicture(&Screens[0], 2, "head 0 after the other owner left");

    First = GpuMark(Gpu);
    Status = D3DKMTReleaseProcessVidPnSourceOwners(GetCurrentProcess());
    ok(Status == STATUS_SUCCESS, "D3DKMTReleaseProcessVidPnSourceOwners failed: %08lx\n", Status);
    Calls = GpuCalls(Gpu, First);
    printf("calls of the release:\n");
    PrintCalls(&Calls);
    FreeCalls(&Calls);
    ok(!(ReadHead(&Screens[0], TESTGPU_HEAD_CONTROL) & TESTGPU_CONTROL_VISIBLE), "Head 0 still shows a picture\n");
    trace("control of head 1 after the release: %lx\n", GpuRead(Gpu, TESTGPU_HEAD(1, TESTGPU_HEAD_CONTROL)));
    EndTest(&Screens[0], First, "one owner left");

    First = GpuMark(Gpu);
    GpuWrite(Gpu, TESTGPU_HEAD(1, TESTGPU_HEAD_CONNECTED), 0);
    WaitForModeSet(Gpu, &Calls, First);
    printf("calls of the removal:\n");
    PrintCalls(&Calls);
    CheckCalls(&Calls);
    FreeCalls(&Calls);
    if (!CreateScreen(&Screens[0], Gpu, 0, 1024, 768))
        return;
    Step(&Screens[0]);
    CheckPicture(&Screens[0], 0, "head 0 after the other monitor left");
    ok(!(GpuRead(Gpu, TESTGPU_HEAD(1, TESTGPU_HEAD_CONTROL)) & TESTGPU_CONTROL_ENABLE), "Head 1 runs without a monitor\n");
    DestroyScreen(&Screens[0]);
}

static void test_new_owner(SCREEN *Screen, BOOL Lose, const char *What)
{
    D3DKMT_HANDLE Primary;
    NTSTATUS Status;

    if (Lose)
    {
        Primary = CreatePrimary(&Screen->Client, Screen->Head, Screen->Width, Screen->Height);
        Status = DestroyMemory(&Screen->Client, Primary);
        ok(Status == STATUS_SUCCESS, "%s: D3DKMTDestroyAllocation failed: %08lx\n", What, Status);
    }
    Status = SetOwner(&Screen->Client, Screen->Head, D3DKMT_VIDPNSOURCEOWNER_UNOWNED);
    ok(Status == STATUS_SUCCESS, "%s: giving the source back failed: %08lx\n", What, Status);
    Status = SetMode(Screen, Screen->Primary[0]);
    ok(Status == STATUS_GRAPHICS_NOT_EXCLUSIVE_MODE_OWNER, "%s: a mode set without the source returned %08lx\n", What, Status);
    Status = SetOwner(&Screen->Client, Screen->Head, D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVE);
    ok(Status == STATUS_SUCCESS, "%s: D3DKMTSetVidPnSourceOwner failed: %08lx\n", What, Status);
    Status = Flip(Screen, 1, D3DDDI_FLIPINTERVAL_ONE);
    ok(Status == STATUS_GRAPHICS_PRESENT_MODE_CHANGED, "%s: the first flip returned %08lx\n", What, Status);
    Status = SetMode(Screen, Screen->Primary[0]);
    ok(Status == STATUS_SUCCESS, "%s: D3DKMTSetDisplayMode failed: %08lx\n", What, Status);
    Step(Screen);
    CheckPicture(Screen, 0, What);
}

static void test_sizes(const GPU *Gpu)
{
    SCREEN Screen;

    if (!CreateScreen(&Screen, Gpu, 0, 1024, 768))
        return;
    Step(&Screen);
    CheckPicture(&Screen, 0, "after the mode set");
    test_other_size(&Screen, 800, 600);
    test_other_size(&Screen, 1280, 1024);
    test_lost_primary(&Screen, PrimaryUnused, FALSE, "a primary never used");
    test_lost_primary(&Screen, PrimaryRefused, FALSE, "a primary a mode set refused");
    test_lost_primary(&Screen, PrimaryShownBefore, FALSE, "a primary shown before");
    test_lost_primary(&Screen, PrimaryShown, FALSE, "the primary shown");
    test_lost_primary(&Screen, PrimaryUnused, TRUE, "a primary of another device");
    test_new_owner(&Screen, FALSE, "a new owner");
    test_new_owner(&Screen, TRUE, "a new owner after a lost primary");
    DestroyScreen(&Screen);
}

static void CheckOwner(const GPU *Gpu, ULONG Source, D3DKMT_VIDPNSOURCEOWNER_TYPE Type, NTSTATUS Expected, const char *When)
{
    CLIENT Client;
    NTSTATUS Status;

    if (!CreateClient(&Client, Gpu, 0))
        return;
    Status = SetOwner(&Client, Source, Type);
    ok(Status == Expected, "%s: owning source %lu as type %d returned %08lx, not %08lx\n", When, Source, Type, Status, Expected);
    Status = SetOwner(&Client, Source, D3DKMT_VIDPNSOURCEOWNER_UNOWNED);
    ok(Status == STATUS_SUCCESS, "%s: giving source %lu back returned %08lx\n", When, Source, Status);
    DestroyClient(&Client);
}

#define SHARED      D3DKMT_VIDPNSOURCEOWNER_SHARED
#define EXCLUSIVE   D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVE
#define EMULATED    D3DKMT_VIDPNSOURCEOWNER_EMULATED
#define IN_USE      STATUS_GRAPHICS_VIDPN_SOURCE_IN_USE
#define INVALID     STATUS_INVALID_PARAMETER

/* A owns the source, A or B asks for it, B asks for exclusive ownership and gives back once, A asks for exclusive ownership */
static void test_owner_sequences(const GPU *Gpu)
{
    static const struct
    {
        D3DKMT_VIDPNSOURCEOWNER_TYPE First, Second;
        BOOL Other;
        NTSTATUS SecondStatus, Stranger, Last;
    } Sequences[] =
    {
        { SHARED, SHARED, FALSE, 0, 0, 0 },
        { SHARED, SHARED, TRUE, IN_USE, 0, 0 },
        { SHARED, EXCLUSIVE, FALSE, INVALID, 0, 0 },
        { SHARED, EXCLUSIVE, TRUE, 0, 0, 0 },
        { SHARED, EMULATED, FALSE, INVALID, 0, 0 },
        { SHARED, EMULATED, TRUE, 0, INVALID, INVALID },
        { EXCLUSIVE, SHARED, FALSE, INVALID, IN_USE, 0 },
        { EXCLUSIVE, SHARED, TRUE, IN_USE, IN_USE, 0 },
        { EXCLUSIVE, EXCLUSIVE, FALSE, 0, IN_USE, 0 },
        { EXCLUSIVE, EXCLUSIVE, TRUE, IN_USE, IN_USE, 0 },
        { EXCLUSIVE, EMULATED, FALSE, INVALID, IN_USE, 0 },
        { EXCLUSIVE, EMULATED, TRUE, IN_USE, IN_USE, 0 },
        { EMULATED, SHARED, FALSE, 0, IN_USE, INVALID },
        { EMULATED, SHARED, TRUE, 0, INVALID, 0 },
        { EMULATED, EXCLUSIVE, FALSE, 0, IN_USE, 0 },
        { EMULATED, EXCLUSIVE, TRUE, 0, 0, 0 },
        { EMULATED, EMULATED, FALSE, 0, 0, 0 },
        { EMULATED, EMULATED, TRUE, 0, 0, IN_USE },
    };
    NTSTATUS First, Second, Stranger, Last;
    CLIENT A, B;
    ULONG i;

    for (i = 0; i < sizeof(Sequences) / sizeof(Sequences[0]); i++)
    {
        if (!CreateClient(&A, Gpu, 0))
            return;
        if (!CreateClient(&B, Gpu, 0))
        {
            DestroyClient(&A);
            return;
        }
        First = SetOwner(&A, 0, Sequences[i].First);
        Second = SetOwner(Sequences[i].Other ? &B : &A, 0, Sequences[i].Second);
        Stranger = SetOwner(&B, 0, EXCLUSIVE);
        SetOwner(&B, 0, D3DKMT_VIDPNSOURCEOWNER_UNOWNED);
        Last = SetOwner(&A, 0, EXCLUSIVE);
        ok(First == STATUS_SUCCESS && Second == Sequences[i].SecondStatus && Stranger == Sequences[i].Stranger &&
           Last == Sequences[i].Last,
           "A as %d, %s as %d: %08lx, %08lx, B %08lx, A %08lx; expected 0, %08lx, B %08lx, A %08lx\n",
           Sequences[i].First, Sequences[i].Other ? "B" : "A", Sequences[i].Second, First, Second, Stranger, Last,
           Sequences[i].SecondStatus, Sequences[i].Stranger, Sequences[i].Last);
        DestroyClient(&A);
        DestroyClient(&B);
    }
}

/* The compositor shows the desktop on the source: A asks for it, then A or B, then B gives back and A asks for exclusive ownership */
START_TEST(composedowner)
{
    static const struct
    {
        D3DKMT_VIDPNSOURCEOWNER_TYPE First, Second;
        BOOL Other;
        NTSTATUS FirstStatus, SecondStatus, Last;
    } Sequences[] =
    {
        { SHARED, SHARED, FALSE, IN_USE, IN_USE, 0 },
        { SHARED, SHARED, TRUE, IN_USE, IN_USE, 0 },
        { SHARED, EXCLUSIVE, FALSE, IN_USE, 0, 0 },
        { SHARED, EXCLUSIVE, TRUE, IN_USE, 0, 0 },
        { SHARED, EMULATED, FALSE, IN_USE, 0, INVALID },
        { SHARED, EMULATED, TRUE, IN_USE, 0, 0 },
        { EXCLUSIVE, SHARED, FALSE, 0, INVALID, 0 },
        { EXCLUSIVE, SHARED, TRUE, 0, IN_USE, 0 },
        { EXCLUSIVE, EXCLUSIVE, FALSE, 0, 0, 0 },
        { EXCLUSIVE, EXCLUSIVE, TRUE, 0, IN_USE, 0 },
        { EXCLUSIVE, EMULATED, FALSE, 0, INVALID, 0 },
        { EXCLUSIVE, EMULATED, TRUE, 0, IN_USE, 0 },
        { EMULATED, SHARED, FALSE, 0, IN_USE, INVALID },
        { EMULATED, SHARED, TRUE, 0, IN_USE, INVALID },
        { EMULATED, EXCLUSIVE, FALSE, 0, INVALID, INVALID },
        { EMULATED, EXCLUSIVE, TRUE, 0, IN_USE, INVALID },
        { EMULATED, EMULATED, FALSE, 0, 0, INVALID },
        { EMULATED, EMULATED, TRUE, 0, IN_USE, INVALID },
    };
    NTSTATUS First, Second, Last;
    CLIENT A, B;
    ULONG i;
    GPU Gpu;

    if (!OpenHead(&Gpu))
        return;
    Connect(&Gpu, 0);
    WaitForPicture(&Gpu, 0);
    for (i = 0; i < ARRAYSIZE(Sequences); i++)
    {
        if (!CreateClient(&A, &Gpu, 0))
            break;
        if (!CreateClient(&B, &Gpu, 0))
        {
            DestroyClient(&A);
            break;
        }
        /* The compositor needs a while to take the source back */
        while (SetOwner(&A, 0, SHARED) != IN_USE)
            SetOwner(&A, 0, D3DKMT_VIDPNSOURCEOWNER_UNOWNED);
        First = SetOwner(&A, 0, Sequences[i].First);
        Second = SetOwner(Sequences[i].Other ? &B : &A, 0, Sequences[i].Second);
        SetOwner(&B, 0, D3DKMT_VIDPNSOURCEOWNER_UNOWNED);
        Last = SetOwner(&A, 0, EXCLUSIVE);
        ok(First == Sequences[i].FirstStatus && Second == Sequences[i].SecondStatus && Last == Sequences[i].Last,
           "A as %d, %s as %d: %08lx, %08lx, A %08lx; expected %08lx, %08lx, A %08lx\n", Sequences[i].First,
           Sequences[i].Other ? "B" : "A", Sequences[i].Second, First, Second, Last, Sequences[i].FirstStatus,
           Sequences[i].SecondStatus, Sequences[i].Last);
        DestroyClient(&A);
        DestroyClient(&B);
    }
    GpuClose(&Gpu);
}

static void test_ownable_sources(const GPU *Gpu)
{
    NTSTATUS Status;
    CLIENT Client;

    CheckOwner(Gpu, 0, D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVE, STATUS_GRAPHICS_CLIENTVIDPN_NOT_SET, "no monitor yet");
    CheckOwner(Gpu, 0, D3DKMT_VIDPNSOURCEOWNER_SHARED, STATUS_GRAPHICS_CLIENTVIDPN_NOT_SET, "no monitor yet");
    CheckOwner(Gpu, 0, D3DKMT_VIDPNSOURCEOWNER_EMULATED, STATUS_GRAPHICS_CLIENTVIDPN_NOT_SET, "no monitor yet");
    CheckOwner(Gpu, 1, D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVE, STATUS_GRAPHICS_CLIENTVIDPN_NOT_SET, "no monitor yet");
    Connect(Gpu, 0);
    CheckOwner(Gpu, 0, D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVE, STATUS_SUCCESS, "a monitor");
    CheckOwner(Gpu, 0, D3DKMT_VIDPNSOURCEOWNER_SHARED, STATUS_SUCCESS, "a monitor");
    CheckOwner(Gpu, 0, D3DKMT_VIDPNSOURCEOWNER_EMULATED, STATUS_SUCCESS, "a monitor");
    CheckOwner(Gpu, 1, D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVE, STATUS_GRAPHICS_SOURCE_NOT_IN_TOPOLOGY, "a monitor");
    CheckOwner(Gpu, 1, D3DKMT_VIDPNSOURCEOWNER_SHARED, STATUS_GRAPHICS_SOURCE_NOT_IN_TOPOLOGY, "a monitor");
    CheckOwner(Gpu, 1, D3DKMT_VIDPNSOURCEOWNER_EMULATED, STATUS_GRAPHICS_SOURCE_NOT_IN_TOPOLOGY, "a monitor");

    test_owner_sequences(Gpu);

    if (!CreateClient(&Client, Gpu, 0))
        return;
    GpuWrite(Gpu, TESTGPU_HEAD(0, TESTGPU_HEAD_CONNECTED), 0);
    /* The desktop takes the source out of its topology some time after the monitor is gone */
    do
    {
        Status = SetOwner(&Client, 0, D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVE);
        SetOwner(&Client, 0, D3DKMT_VIDPNSOURCEOWNER_UNOWNED);
    } while (Status == STATUS_SUCCESS);
    ok(Status == STATUS_GRAPHICS_SOURCE_NOT_IN_TOPOLOGY, "Owning the source of the unplugged monitor returned %08lx\n", Status);
    DestroyClient(&Client);
    Connect(Gpu, 0);
}

static LONG WaitForExtend(void);
static void PumpMessages(void);

static void test_disabled_screen(GPU *Gpu)
{
    SCREEN Screen;
    ULONG Device, Round, Value;
    NTSTATUS Status;

    if (!FindDevice(&Device))
    {
        ok(FALSE, "The GPU has no device\n");
        return;
    }
    for (Round = 0; Round < 2; Round++)
    {
        if (!CreateScreen(&Screen, Gpu, 0, 1024, 768))
            return;
        Step(&Screen);
        FlipAndCheck(&Screen, 1, "before the GPU is disabled");
        SwitchDevice(Device, FALSE);
        Status = Flip(&Screen, 2, D3DDDI_FLIPINTERVAL_ONE);
        ok(Status == STATUS_DEVICE_REMOVED, "Flipping on the disabled GPU returned %08lx\n", Status);
        Status = SetMode(&Screen, Screen.Primary[0]);
        ok(Status == STATUS_DEVICE_REMOVED, "Setting a mode on the disabled GPU returned %08lx\n", Status);
        Status = SetOwner(&Screen.Client, 0, D3DKMT_VIDPNSOURCEOWNER_UNOWNED);
        ok(Status == STATUS_DEVICE_REMOVED, "Giving the source back returned %08lx\n", Status);
        Status = SetOwner(&Screen.Client, 0, D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVE);
        ok(Status == STATUS_GRAPHICS_VIDPN_SOURCE_IN_USE, "Owning the source again returned %08lx\n", Status);
        SwitchDevice(Device, TRUE);
        /* Windows brings the adapter up after the enabling returns */
        while (!GpuOpen(Gpu))
            Sleep(1);
        Value = GpuRead(Gpu, TESTGPU_REG_STOP_LEFT);
        ok(Value == 0, "The driver was stopped with %lu allocations\n", Value);
        Value = GpuRead(Gpu, TESTGPU_REG_STOP_HEADS);
        ok(Value == 0, "The driver was stopped with lit heads %lx\n", Value);
        test_ownable_sources(Gpu);
    }
    if (!CreateScreen(&Screen, Gpu, 0, 1024, 768))
        return;
    Step(&Screen);
    FlipAndCheck(&Screen, 1, "after the GPU is enabled");
    DestroyScreen(&Screen);
}

/* Windows closes the display that is off the desktop first, then takes the other one off the desktop */
static void test_partly_shown_card(GPU *Gpu)
{
    DEVMODEW Off = { .dmSize = sizeof(Off), .dmFields = DM_POSITION | DM_PELSWIDTH | DM_PELSHEIGHT };
    ULONG Device, Source;
    WCHAR Name[32];
    LONG Error;

    if (!FindDevice(&Device))
    {
        ok(FALSE, "The GPU has no device\n");
        return;
    }
    for (Source = 0; Source < 2; Source++)
    {
        ConnectSecond(Gpu);
        Error = WaitForExtend();
        ok(Error == ERROR_SUCCESS, "Extending the desktop returned %ld\n", Error);
        if (!FindOutput(Gpu, Source, Name))
        {
            ok(FALSE, "Source %lu has no display device\n", Source);
            return;
        }
        while ((Error = ChangeDisplaySettingsExW(Name, &Off, NULL, CDS_UPDATEREGISTRY, NULL)) == DISP_CHANGE_FAILED)
            PumpMessages();
        ok(Error == DISP_CHANGE_SUCCESSFUL, "Taking source %lu off the desktop returned %ld\n", Source, Error);
        SwitchDevice(Device, FALSE);
        SwitchDevice(Device, TRUE);
        while (!GpuOpen(Gpu))
            Sleep(1);
        ok(GpuRead(Gpu, TESTGPU_REG_STOP_HEADS) == 0, "Source %lu off: the driver was stopped with lit heads\n", Source);
    }
}

static ULONG FindSourceCall(const CALLS *Calls, ULONG Index, TESTGPU_DDI Ddi, ULONG Source)
{
    while (Index < Calls->Count && (Calls->Records[Index].Ddi != Ddi || Calls->Records[Index].Arguments[0] != Source))
        Index++;
    return Index;
}

/* A source that changes is hidden, gets a commit of its own, then a picture, and is visible again after that */
static void CheckModeCalls(const GPU *Gpu, LONG64 First, ULONG Changed, const char *What)
{
    CALLS Calls = GpuCalls(Gpu, First);
    ULONG Index, Source, Commits = 0, Hidden, Commit, Address, Visible;
    LONG Faults = winetest_get_failures();

    for (Index = 0; Index < Calls.Count; Index++)
    {
        if (Calls.Records[Index].Ddi != TestGpuCommitVidPn)
            continue;
        Commits++;
        ok(Calls.Records[Index].Arguments[0] < TESTGPU_HEADS, "%s: a commit names source %I64x\n", What, Calls.Records[Index].Arguments[0]);
        ok(Calls.Records[Index].Arguments[1] == D3DKMDT_MCC_ENFORCE, "%s: a commit checks monitors with %I64u\n", What,
           Calls.Records[Index].Arguments[1]);
    }
    for (Source = 0; Source < TESTGPU_HEADS; Source++)
    {
        Commit = FindSourceCall(&Calls, 0, TestGpuCommitVidPn, Source);
        ok((Commit < Calls.Count) == !!(Changed & 1u << Source), "%s: source %lu has %s commit\n", What, Source, Commit < Calls.Count ? "a" : "no");
        if (Commit == Calls.Count || !(Changed & 1u << Source))
            continue;
        Commits--;
        Hidden = FindSourceCall(&Calls, 0, TestGpuSetVidPnSourceVisibility, Source);
        ok(Hidden < Commit && Calls.Records[Hidden].Arguments[1] == 0, "%s: source %lu is not hidden before its commit\n", What, Source);
        Address = FindSourceCall(&Calls, Commit, TestGpuSetVidPnSourceAddress, Source);
        Visible = FindSourceCall(&Calls, Commit, TestGpuSetVidPnSourceVisibility, Source);
        ok(Visible < Calls.Count && Calls.Records[Visible].Arguments[1] == 1, "%s: source %lu does not come back\n", What, Source);
        ok(Address < Visible, "%s: source %lu is visible before it has a picture\n", What, Source);
    }
    ok(Commits == 0, "%s: %lu commits too many\n", What, Commits);
    CheckCalls(&Calls);
    if (Faults != winetest_get_failures())
        PrintCalls(&Calls);
    FreeCalls(&Calls);
}

/* Windows refuses while it still works on the mode set before */
static void PrepareMode(const GPU *Gpu, ULONG Source, ULONG Width, ULONG Height)
{
    DEVMODEW Mode = { .dmSize = sizeof(Mode) };
    WCHAR Name[32];
    LONG Error;

    if (!FindOutput(Gpu, Source, Name))
    {
        ok(FALSE, "Source %lu has no display device\n", Source);
        return;
    }
    Mode.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT;
    Mode.dmPelsWidth = Width;
    Mode.dmPelsHeight = Height;
    do
    {
        Error = ChangeDisplaySettingsExW(Name, &Mode, NULL, CDS_UPDATEREGISTRY | CDS_NORESET, NULL);
    } while (Error == DISP_CHANGE_FAILED);
    ok(Error == DISP_CHANGE_SUCCESSFUL, "Preparing %lux%lu on source %lu returned %ld\n", Width, Height, Source, Error);
}

static void ApplyModes(const GPU *Gpu, ULONG Changed, const char *What)
{
    LONG64 First = GpuMark(Gpu);
    LONG Error;

    do
    {
        Error = ChangeDisplaySettingsExW(NULL, NULL, NULL, 0, NULL);
    } while (Error == DISP_CHANGE_FAILED);
    ok(Error == DISP_CHANGE_SUCCESSFUL, "%s: %ld\n", What, Error);
    CheckModeCalls(Gpu, First, Changed, What);
}

static void test_both_modes(const GPU *Gpu)
{
    ConnectSecond(Gpu);
    PrepareMode(Gpu, 0, 800, 600);
    ApplyModes(Gpu, 1, "a mode of the first source");
    PrepareMode(Gpu, 1, 800, 600);
    ApplyModes(Gpu, 2, "a mode of the second source");
    PrepareMode(Gpu, 0, 1024, 768);
    PrepareMode(Gpu, 1, 1024, 768);
    ApplyModes(Gpu, 3, "modes of both sources");
    ApplyModes(Gpu, 0, "the same modes");
}

static BOOL MonitorsReached(const CALLS *Calls, BOOL On)
{
    ULONG Index, Source, Visible = 0, Off = 0;

    for (Index = 0; Index < Calls->Count; Index++)
    {
        const TESTGPU_TRACE_RECORD *Record = &Calls->Records[Index];

        if (Record->Status == TESTGPU_TRACE_PENDING || Record->Arguments[0] >= TESTGPU_HEADS)
            continue;
        Source = 1u << Record->Arguments[0];
        if (Record->Ddi == TestGpuSetVidPnSourceVisibility)
            Visible = Record->Arguments[1] ? Visible | Source : Visible & ~Source;
        if (Record->Ddi == TestGpuSetPowerState)
            Off = Record->Arguments[1] == PowerDeviceD3 ? Off | Source : Off & ~Source;
    }
    return On ? Visible == (1u << TESTGPU_HEADS) - 1 : Off == (1u << TESTGPU_HEADS) - 1;
}

static CALLS WaitForMonitors(const GPU *Gpu, LONG64 First, BOOL On)
{
    CALLS Calls;

    for (;;)
    {
        Calls = GpuCalls(Gpu, First);
        if (MonitorsReached(&Calls, On))
            return Calls;
        FreeCalls(&Calls);
        SwitchToThread();
    }
}

static ULONG FindPowerCommit(const CALLS *Calls, ULONG Source)
{
    ULONG Commit = FindSourceCall(Calls, 0, TestGpuCommitVidPn, Source);

    ok(Commit < Calls->Count, "Source %lu has no commit\n", Source);
    if (Commit < Calls->Count)
    {
        ok(Calls->Records[Commit].Arguments[1] == D3DKMDT_MCC_ENFORCE, "Source %lu: the commit checks monitors with %I64u\n", Source,
           Calls->Records[Commit].Arguments[1]);
        ok(Calls->Records[Commit].Arguments[3] == 1, "Source %lu: the commit has the flags %I64x\n", Source, Calls->Records[Commit].Arguments[3]);
    }
    return Commit;
}

/* Every source is hidden, loses its path and is hidden again, and only then the monitors lose their power */
static void CheckMonitorsOff(CALLS *Calls, ULONG Shown)
{
    ULONG Source, Hidden, Commit, Again, Power;

    for (Source = 0; Source < TESTGPU_HEADS; Source++)
    {
        Commit = FindPowerCommit(Calls, Source);
        Hidden = FindSourceCall(Calls, 0, TestGpuSetVidPnSourceVisibility, Source);
        Again = FindSourceCall(Calls, Commit, TestGpuSetVidPnSourceVisibility, Source);
        if (Commit < Calls->Count)
        {
            ok(Calls->Records[Commit].Arguments[2] == 0, "Source %lu keeps a picture\n", Source);
            ok(Calls->Records[Commit].Arguments[4] == 0, "Source %lu keeps the paths %I64x\n", Source, Calls->Records[Commit].Arguments[4]);
        }
        if (Shown & 1u << Source)
            ok(Hidden < Commit && Calls->Records[Hidden].Arguments[1] == 0, "Source %lu is not hidden before its commit\n", Source);
        ok(Again < Calls->Count && Calls->Records[Again].Arguments[1] == 0, "Source %lu is not hidden after its commit\n", Source);
        for (Power = 0; Power < TESTGPU_HEADS; Power++)
            ok(Again < FindSourceCall(Calls, 0, TestGpuSetPowerState, Power), "Monitor %lu loses its power before source %lu is dark\n", Power, Source);
    }
    CheckCalls(Calls);
}

static void CheckMonitorsOn(CALLS *Calls)
{
    ULONG Source, Commit, Address, Visible, Power;

    for (Source = 0; Source < TESTGPU_HEADS; Source++)
    {
        Commit = FindPowerCommit(Calls, Source);
        if (Commit == Calls->Count)
            continue;
        ok(Calls->Records[Commit].Arguments[2] != 0, "Source %lu has no picture\n", Source);
        ok(Calls->Records[Commit].Arguments[4] == 1u << Source, "Source %lu gets the paths %I64x\n", Source, Calls->Records[Commit].Arguments[4]);
        for (Power = 0; Power < TESTGPU_HEADS; Power++)
            ok(FindSourceCall(Calls, 0, TestGpuSetPowerState, Power) < Commit, "Source %lu is lit before monitor %lu has power\n", Source, Power);
        Address = FindSourceCall(Calls, Commit, TestGpuSetVidPnSourceAddress, Source);
        Visible = FindSourceCall(Calls, Commit, TestGpuSetVidPnSourceVisibility, Source);
        ok(Visible < Calls->Count && Calls->Records[Visible].Arguments[1] == 1, "Source %lu does not come back\n", Source);
        ok(Address < Visible, "Source %lu is visible before it has a picture\n", Source);
    }
    CheckCalls(Calls);
}

static ULONG ShownHeads(const GPU *Gpu, ULONG Bits)
{
    ULONG Head, Shown = 0;

    for (Head = 0; Head < TESTGPU_HEADS; Head++)
    {
        if (GpuRead(Gpu, TESTGPU_HEAD(Head, TESTGPU_HEAD_CONTROL)) & Bits)
            Shown |= 1u << Head;
    }
    return Shown;
}

/* FALSE when something woke the monitors up meanwhile, which Windows does on its own at times */
static BOOL CheckDark(const GPU *Gpu, SCREEN *Screen, LONG64 First)
{
    D3DKMT_WAITFORVERTICALBLANKEVENT Wait = {.hAdapter = Gpu->Adapter, .hDevice = Screen->Client.Device};
    D3DKMT_CHECKVIDPNEXCLUSIVEOWNERSHIP Check = {.hAdapter = Gpu->Adapter};
    D3DKMT_CHECKMONITORPOWERSTATE Power = {.hAdapter = Gpu->Adapter};
    D3DKMT_GETSCANLINE Line = {.hAdapter = Gpu->Adapter};
    ULONG Lit = ShownHeads(Gpu, TESTGPU_CONTROL_ENABLE | TESTGPU_CONTROL_VISIBLE);
    NTSTATUS Status[] =
    {
        D3DKMTCheckMonitorPowerState(&Power),
        D3DKMTCheckVidPnExclusiveOwnership(&Check),
        D3DKMTWaitForVerticalBlankEvent(&Wait),
        D3DKMTGetScanLine(&Line),
        Flip(Screen, 1, D3DDDI_FLIPINTERVAL_ONE),
        SetMode(Screen, Screen->Primary[0]),
        Flip(Screen, 1, D3DDDI_FLIPINTERVAL_ONE),
    };
    D3DKMT_DEVICEEXECUTION_STATE State = DeviceState(&Screen->Client);
    CALLS Calls = GpuCalls(Gpu, First);
    BOOL Dark = !CountCalls(&Calls, TestGpuSetPowerState);

    if (Dark)
    {
        ok(Lit == 0, "The heads %lx are lit\n", Lit);
        ok(Status[0] == STATUS_GRAPHICS_PRESENT_OCCLUDED, "Checking the monitor power returned %08lx\n", Status[0]);
        ok(Status[1] == STATUS_GRAPHICS_PRESENT_OCCLUDED, "Checking for an exclusive owner returned %08lx\n", Status[1]);
        ok(Status[2] == STATUS_GRAPHICS_PRESENT_OCCLUDED, "Waiting for a vertical blank returned %08lx\n", Status[2]);
        ok(Status[3] == STATUS_SUCCESS, "Reading the scan line returned %08lx\n", Status[3]);
        ok(Status[4] == STATUS_GRAPHICS_PRESENT_OCCLUDED, "Flipping returned %08lx\n", Status[4]);
        ok(Status[5] == STATUS_SUCCESS, "Setting a mode returned %08lx\n", Status[5]);
        ok(Status[6] == STATUS_GRAPHICS_PRESENT_OCCLUDED, "Flipping after the mode set returned %08lx\n", Status[6]);
        ok(State == D3DKMT_DEVICEEXECUTION_ACTIVE, "The device has the state %d\n", State);
        ok(CountCalls(&Calls, TestGpuCommitVidPn) == 0, "A dark source gets a commit\n");
        ok(CountCalls(&Calls, TestGpuSetVidPnSourceAddress) == 0, "A dark source gets a picture\n");
    }
    FreeCalls(&Calls);
    return Dark;
}

static void test_monitor_power(const GPU *Gpu)
{
    HWND Window = CreateWindowW(L"static", NULL, WS_POPUP, 0, 0, 10, 10, NULL, NULL, NULL, NULL);
    LONG64 First, Off;
    NTSTATUS Status;
    SCREEN Screen;
    ULONG Shown;
    LONG Faults;
    CALLS Calls;
    BOOL Dark;

    ConnectSecond(Gpu);
    do
    {
        if (!CreateScreen(&Screen, Gpu, 0, 1024, 768))
            return;
        Step(&Screen);
        FlipAndCheck(&Screen, 1, "before the monitors lose their power");
        Faults = winetest_get_failures();
        Shown = ShownHeads(Gpu, TESTGPU_CONTROL_VISIBLE);
        First = GpuMark(Gpu);
        DefWindowProcW(Window, WM_SYSCOMMAND, SC_MONITORPOWER, 2);
        Calls = WaitForMonitors(Gpu, First, FALSE);
        Off = First + Calls.Count;
        CheckMonitorsOff(&Calls, Shown);
        if (Faults != winetest_get_failures())
            PrintCalls(&Calls);
        FreeCalls(&Calls);
        Dark = CheckDark(Gpu, &Screen, Off);
        if (Dark)
            mouse_event(MOUSEEVENTF_MOVE, 5, 5, 0, 0);
        Faults = winetest_get_failures();
        Calls = WaitForMonitors(Gpu, Off, TRUE);
        CheckMonitorsOn(&Calls);
        if (Faults != winetest_get_failures())
            PrintCalls(&Calls);
        FreeCalls(&Calls);
        if (!Dark)
            DestroyScreen(&Screen);
    } while (!Dark);

    Status = Flip(&Screen, 1, D3DDDI_FLIPINTERVAL_ONE);
    ok(Status == STATUS_GRAPHICS_NOT_EXCLUSIVE_MODE_OWNER, "Flipping without the lost source returned %08lx\n", Status);
    Status = SetMode(&Screen, Screen.Primary[0]);
    ok(Status == STATUS_GRAPHICS_NOT_EXCLUSIVE_MODE_OWNER, "Setting a mode without the lost source returned %08lx\n", Status);
    Status = SetOwner(&Screen.Client, 0, D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVE);
    ok(Status == STATUS_SUCCESS, "Owning the source again returned %08lx\n", Status);
    Status = Flip(&Screen, 1, D3DDDI_FLIPINTERVAL_ONE);
    ok(Status == STATUS_GRAPHICS_PRESENT_MODE_CHANGED, "Flipping without a mode returned %08lx\n", Status);
    Status = SetMode(&Screen, Screen.Primary[0]);
    ok(Status == STATUS_SUCCESS, "Setting a mode returned %08lx\n", Status);
    FlipAndCheck(&Screen, 1, "after the monitors have power again");
    DestroyScreen(&Screen);
    DestroyWindow(Window);
}

BOOL OpenHead(GPU *Gpu)
{
    if (GpuOpen(Gpu))
        return TRUE;
    skip("The test GPU has no adapter\n");
    return FALSE;
}

static NTSTATUS PresentToQueue(SCREEN *Screen, const D3DKMT_HANDLE *Queues, D3DKMT_HANDLE Context, D3DKMT_HANDLE Source, D3DKMT_HANDLE Target)
{
    D3DKMT_SUBMITPRESENTTOHWQUEUE Submit = {0};
    D3DKMT_PRESENT *Args = &Submit.PrivatePresentData;

    Submit.hHwQueues = (D3DKMT_HANDLE *)Queues;
    Args->hContext = Context;
    Args->VidPnSourceId = Screen->Head;
    Args->hSource = Source;
    Args->hDestination = Target;
    if (Target)
        Args->Flags.Blt = 1;
    else
        Args->Flags.Flip = 1;
    return D3DKMTSubmitPresentToHwQueue(&Submit);
}

static void test_queue_presents(const GPU *Gpu)
{
    D3DKMT_HANDLE Queue, None = 0;
    CLIENT Other, *Client;
    D3DKMT_PRESENT Old = {0};
    SCREEN Screen;
    NTSTATUS Status;
    LONG64 First;
    CALLS Calls;

    Connect(Gpu, 0);
    if (!CreateScreen(&Screen, Gpu, 0, 1024, 768))
        return;
    Client = &Screen.Client;
    if (!CreateClient(&Other, Gpu, 0))
        return;
    Step(&Screen);
    Queue = Client->HwQueue;

    First = GpuMark(Gpu);
    Status = PresentToQueue(&Screen, NULL, Client->Context, Screen.Primary[1], 0);
    ok(Status == STATUS_INVALID_PARAMETER, "No array of queues: %08lx\n", Status);
    Status = PresentToQueue(&Screen, &None, Client->Context, Screen.Primary[1], 0);
    ok(Status == STATUS_INVALID_PARAMETER, "No queue: %08lx\n", Status);
    Status = PresentToQueue(&Screen, &Client->Context, Client->Context, Screen.Primary[1], 0);
    ok(Status == STATUS_INVALID_PARAMETER, "A context for a queue: %08lx\n", Status);
    Status = PresentToQueue(&Screen, &Other.HwQueue, Client->Context, Screen.Primary[1], 0);
    ok(Status == STATUS_GRAPHICS_NOT_EXCLUSIVE_MODE_OWNER, "The queue of another device: %08lx\n", Status);
    Status = PresentToQueue(&Screen, &Queue, Client->Context, Screen.Primary[1], Screen.Primary[2]);
    ok(Status == STATUS_INVALID_PARAMETER, "A copy: %08lx\n", Status);
    Calls = GpuCalls(Gpu, First);
    ok(CountCalls(&Calls, TestGpuPresent) + CountCalls(&Calls, TestGpuPresentToHwQueue) == 0, "A refused present reached the driver\n");
    FreeCalls(&Calls);
    CheckPicture(&Screen, 0, "after refused presents");

    /* The queue alone says which context presents */
    First = GpuMark(Gpu);
    Status = PresentToQueue(&Screen, &Queue, 0, Screen.Primary[1], 0);
    ok(Status == STATUS_SUCCESS, "Without a context: %08lx\n", Status);
    Status = PresentToQueue(&Screen, &Queue, Other.Context, Screen.Primary[1], 0);
    ok(Status == STATUS_SUCCESS, "With the context of another device: %08lx\n", Status);
    Calls = GpuCalls(Gpu, First);
    ok(CountCalls(&Calls, TestGpuPresent) == 2, "%lu presents reached the driver\n", CountCalls(&Calls, TestGpuPresent));
    FreeCalls(&Calls);
    CheckPicture(&Screen, 1, "after immediate flips");

    First = GpuMark(Gpu);
    Old.hContext = Client->Context;
    Old.hSource = Screen.Primary[1];
    Old.Flags.Flip = 1;
    Status = D3DKMTPresent(&Old);
    ok(Status == STATUS_SUCCESS, "A flip of the context itself: %08lx\n", Status);
    Old.Flags.Value = 0;
    Old.Flags.Blt = 1;
    Old.hWindow = GetDesktopWindow();
    Status = D3DKMTPresent(&Old);
    ok(Status == STATUS_INVALID_PARAMETER, "A copy to a window: %08lx\n", Status);
    Old.hWindow = NULL;
    Old.hDestination = Screen.Primary[2];
    Status = D3DKMTPresent(&Old);
    ok(Status == STATUS_INVALID_PARAMETER, "A copy to an allocation: %08lx\n", Status);
    Calls = GpuCalls(Gpu, First);
    ok(CountCalls(&Calls, TestGpuPresent) == 1, "%lu presents of the context reached the driver\n", CountCalls(&Calls, TestGpuPresent));
    FreeCalls(&Calls);

    First = GpuMark(Gpu);
    QueueGate(Client);
    Status = Submit(Client);
    ok(Status == STATUS_SUCCESS, "Submitting the gate failed: %08lx\n", Status);
    WaitForCall(Gpu, &Calls, First, TestGpuSubmitCommandToHwQueue, 0);
    FreeCalls(&Calls);
    Status = PresentToQueue(&Screen, &Queue, Client->Context, Screen.Primary[2], 0);
    ok(Status == STATUS_SUCCESS, "A flip after held work failed: %08lx\n", Status);
    CheckPicture(&Screen, 1, "while the queue is held");
    GpuWrite(Gpu, TESTGPU_ENGINE(0, TESTGPU_ENGINE_OPEN_GATE), 1);
    WaitForCall(Gpu, &Calls, First, TestGpuSetVidPnSourceAddressMpo3, 0);
    FreeCalls(&Calls);
    CheckPicture(&Screen, 2, "after the held work");
    DestroyClient(&Other);
    DestroyScreen(&Screen);
}

START_TEST(hwpresent)
{
    GPU Gpu;

    if (!OpenHead(&Gpu))
        return;
    if (SchedulesInHardware(&Gpu))
        test_queue_presents(&Gpu);
    else
        skip("The engines are not scheduled in hardware\n");
    GpuClose(&Gpu);
}

static NTSTATUS QueueFlip(SCREEN *Screen, ULONG Index, ULONG Interval)
{
    D3DKMT_SUBMITPRESENTTOHWQUEUE Submit = {0};

    Submit.hHwQueues = &Screen->Client.HwQueue;
    Submit.PrivatePresentData.VidPnSourceId = Screen->Head;
    Submit.PrivatePresentData.hSource = Screen->Primary[Index];
    Submit.PrivatePresentData.FlipInterval = (D3DDDI_FLIPINTERVAL_TYPE)Interval;
    Submit.PrivatePresentData.Flags.Flip = 1;
    return D3DKMTSubmitPresentToHwQueue(&Submit);
}

static ULONG FeatureState(const GPU *Gpu, DXGK_FEATURE_ID Feature)
{
    D3DKMT_ISFEATUREENABLED Enabled = {0};
    NTSTATUS Status;

    Enabled.hAdapter = Gpu->Adapter;
    Enabled.FeatureId = Feature;
    Status = D3DKMTIsFeatureEnabled(&Enabled);
    ok(Status == STATUS_SUCCESS, "Asking for feature %x failed: %08lx\n", Feature, Status);
    return MAKELONG(Enabled.Result.Version, Enabled.Result.Value);
}

static void test_flip_queue(const GPU *Gpu)
{
    static const ULONG Intervals[] = {1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 4, 4, 4, 1, 1, 0, 0, 0, 1, 1, 0, 1, 1};
    const TESTGPU_TRACE_RECORD *Flip, *Log, *Set;
    D3DKMT_QUERYADAPTERINFO Query = {0};
    ULONG64 Previous = 0, Period;
    LARGE_INTEGER Frequency;
    SCREEN Screen;
    NTSTATUS Status;
    LONG64 First;
    CALLS Calls;
    ULONG Index, Next, Caps = 0, Held;

    Query.hAdapter = Gpu->Adapter;
    Query.Type = KMTQAITYPE_WDDM_3_0_CAPS;
    Query.pPrivateDriverData = &Caps;
    Query.PrivateDriverDataSize = sizeof(Caps);
    Status = D3DKMTQueryAdapterInfo(&Query);
    ok(Status == STATUS_SUCCESS, "Asking for the WDDM 3.0 limits failed: %08lx\n", Status);
    ok(Caps == 6, "The WDDM 3.0 limits are %lx\n", Caps);
    /* Version 1; enabled, known, supported by the driver and by the configuration */
    ok((FeatureState(Gpu, DXGK_FEATURE_HWSCH) & 0xfffff) == 0xf0001, "Hardware scheduling is %08lx\n", FeatureState(Gpu, DXGK_FEATURE_HWSCH));
    ok((FeatureState(Gpu, DXGK_FEATURE_HWFLIPQUEUE) & 0xfffff) == 0xf0001, "The flip queue is %08lx\n", FeatureState(Gpu, DXGK_FEATURE_HWFLIPQUEUE));

    Connect(Gpu, 0);
    First = GpuMark(Gpu);
    if (!CreateScreen(&Screen, Gpu, 0, 1024, 768))
        return;
    WriteHead(&Screen, TESTGPU_HEAD_CONTROL, ReadHead(&Screen, TESTGPU_HEAD_CONTROL) & ~TESTGPU_CONTROL_MANUAL);
    QueryPerformanceFrequency(&Frequency);
    Period = Frequency.QuadPart / 60;
    for (Index = 0; Index < ARRAYSIZE(Intervals); Index++)
    {
        Status = QueueFlip(&Screen, (Index + 1) % 3, Intervals[Index]);
        ok(Status == STATUS_SUCCESS, "Flip %lu at interval %lu failed: %08lx\n", Index, Intervals[Index], Status);
    }
    Status = WaitForIdle(&Screen.Client);
    ok(Status == STATUS_SUCCESS, "The flips were not finished: %08lx\n", Status);
    Calls = GpuCalls(Gpu, First);
    ok(CountCalls(&Calls, TestGpuFlipTarget) >= ARRAYSIZE(Intervals), "%lu flips reached the driver\n", CountCalls(&Calls, TestGpuFlipTarget));
    ok(CountCalls(&Calls, TestGpuCancelFlips) == 0, "%lu times flips were cancelled\n", CountCalls(&Calls, TestGpuCancelFlips));
    Flip = FindCall(&Calls, TestGpuFlipTarget, 0);
    Set = FindCall(&Calls, TestGpuSetFlipQueueLogBuffer, 0);
    ok(Set != NULL && Flip != NULL && Set->Number < Flip->Number, "The first flip came before its log\n");
    for (Index = 0; (Set = FindCall(&Calls, TestGpuSetFlipQueueLogBuffer, Index)) != NULL; Index++)
    {
        ok(Set->Irql == 0, "Log %lu was set at level %lu\n", Index, Set->Irql);
        ok(Set->Arguments[2] == (Set->Arguments[3] ? 0x40 : 0), "Log %lu has %I64x entries at %I64x\n", Index, Set->Arguments[2], Set->Arguments[3]);
    }
    for (Index = 0; Index < ARRAYSIZE(Intervals); Index++)
    {
        Flip = FindCall(&Calls, TestGpuFlipTarget, CountCalls(&Calls, TestGpuFlipTarget) - ARRAYSIZE(Intervals) + Index);
        if (Flip == NULL)
            break;
        for (Next = 0; (Log = FindCall(&Calls, TestGpuNotifyFlipLogged, Next)) != NULL && Log->Arguments[3] != Flip->Arguments[1]; Next++);
        ok(Log != NULL && Log->Arguments[4] != 0, "Flip %lu was not shown\n", Index);
        ok(Flip->Arguments[5] == 0 && Flip->Arguments[6] == 0, "Flip %lu found %I64u waiting, %I64u armed\n", Index, Flip->Arguments[5], Flip->Arguments[6]);
        if (Log == NULL)
            break;
        if (Previous != 0)
        {
            /* It is held for the interval of the flip before it */
            Held = Intervals[Index - 1];
            ok(Flip->Arguments[3] >= Previous, "Flip %lu was made before the last was shown\n", Index);
            ok((LONG64)(Flip->Arguments[2] - Previous) < (LONG64)((Held + 1) * Period), "Flip %lu after interval %lu is held %I64d of %I64u\n",
               Index, Held, Flip->Arguments[2] - Previous, Period);
            ok((LONG64)(Flip->Arguments[2] - Previous) > ((LONG64)Held - 2) * (LONG64)Period, "Flip %lu after interval %lu is held %I64d of %I64u\n",
               Index, Held, Flip->Arguments[2] - Previous, Period);
        }
        if (Intervals[Index] == 0)
            ok(Flip->Arguments[2] <= Flip->Arguments[3], "Flip %lu at interval 0 is held\n", Index);
        Previous = Log->Arguments[4];
    }
    CheckCalls(&Calls);
    FreeCalls(&Calls);
    DestroyScreen(&Screen);
}

START_TEST(flipqueue)
{
    GPU Gpu;

    if (!OpenHead(&Gpu))
        return;
    test_flip_queue(&Gpu);
    GpuClose(&Gpu);
}

START_TEST(display)
{
    GPU Gpu;

    if (!OpenHead(&Gpu))
        return;
    test_arrival(&Gpu);
    test_flips(&Gpu);
    test_queued_flips(&Gpu);
    GpuClose(&Gpu);
}

/* A display that misbehaves may change how LiberNT drives it from then on, so each of these also runs alone on a new adapter */
#define FLIP_TEST(Name, Function) \
    START_TEST(Name) \
    { \
        GPU Gpu; \
        if (!OpenHead(&Gpu)) \
            return; \
        Connect(&Gpu, 0); \
        Function(&Gpu); \
        GpuClose(&Gpu); \
    }

FLIP_TEST(overtaken, test_overtaken_flip)
FLIP_TEST(late, test_late_flip)
FLIP_TEST(lost, test_lost_interrupt)
FLIP_TEST(dropped, test_dropped_flip)

FLIP_TEST(released, test_released_owner)
FLIP_TEST(sizes, test_sizes)
FLIP_TEST(disabled, test_disabled_screen)
FLIP_TEST(partly, test_partly_shown_card)

START_TEST(heads)
{
    GPU Gpu;

    if (!OpenHead(&Gpu))
        return;
    test_two_heads(&Gpu);
    GpuClose(&Gpu);
}

START_TEST(modes)
{
    GPU Gpu;

    if (!OpenHead(&Gpu))
        return;
    test_both_modes(&Gpu);
    GpuClose(&Gpu);
}

START_TEST(power)
{
    GPU Gpu;

    if (!OpenHead(&Gpu))
        return;
    test_monitor_power(&Gpu);
    GpuClose(&Gpu);
}

START_TEST(killed)
{
    char **Arguments;
    int Count = winetest_get_mainargs(&Arguments);
    GPU Gpu;

    if (!OpenHead(&Gpu))
        return;
    if (Count >= 3)
        HoldScreen(&Gpu, Arguments[2]);
    Connect(&Gpu, 0);
    test_killed_owner(&Gpu, Arguments[0]);
    GpuClose(&Gpu);
}

typedef struct _ANSWERS
{
    NTSTATUS Power;
    NTSTATUS Ownership;
    NTSTATUS Multisample;
    NTSTATUS WaitTarget;
} ANSWERS;

static void CheckAnswers(const CLIENT *Client, ULONG Source, const ANSWERS *Expected, const char *When)
{
    const GPU *Gpu = Client->Gpu;
    D3DKMT_CHECKMONITORPOWERSTATE Power = {Gpu->Adapter, Source};
    D3DKMT_CHECKVIDPNEXCLUSIVEOWNERSHIP Ownership = {Gpu->Adapter, Source};
    D3DKMT_GETMULTISAMPLEMETHODLIST Multisample = {Gpu->Adapter, Source, 1024, 768, D3DDDIFMT_A8R8G8B8};
    D3DKMT_SETSYNCREFRESHCOUNTWAITTARGET Target = {Gpu->Adapter, Client->Device, Source, 1};
    D3DKMT_SETDISPLAYPRIVATEDRIVERFORMAT Format = {Client->Device, Source, 1};
    D3DKMT_WAITFORVERTICALBLANKEVENT2 Wait = {Gpu->Adapter, 0, Source, 1, {(HANDLE)(ULONG_PTR)0x1234}};
    NTSTATUS Status;

    Status = D3DKMTCheckMonitorPowerState(&Power);
    ok(Status == Expected->Power, "%s: the monitor power of source %lu is %08lx\n", When, Source, Status);
    Status = D3DKMTCheckVidPnExclusiveOwnership(&Ownership);
    /* Wine saw both answers for a source that nobody owns on Windows 11 */
    ok(Status == Expected->Ownership || (Expected->Ownership == STATUS_GRAPHICS_PRESENT_UNOCCLUDED && Status == STATUS_SUCCESS), "%s: the ownership of source %lu is %08lx\n", When, Source, Status);
    Status = D3DKMTGetMultisampleMethodList(&Multisample);
    ok(Status == Expected->Multisample, "%s: the multisample methods of source %lu returned %08lx\n", When, Source, Status);
    Status = D3DKMTSetSyncRefreshCountWaitTarget(&Target);
    ok(Status == Expected->WaitTarget, "%s: the wait target of source %lu returned %08lx\n", When, Source, Status);
    Status = D3DKMTSetDisplayPrivateDriverFormat(&Format);
    ok(Status == STATUS_PROCEDURE_NOT_FOUND, "%s: the private format of source %lu returned %08lx\n", When, Source, Status);
    Status = D3DKMTWaitForVerticalBlankEvent2(&Wait);
    ok(Status == STATUS_ACCESS_DENIED, "%s: a wait for an unknown event on source %lu returned %08lx\n", When, Source, Status);
    Wait.NumObjects = 9;
    Status = D3DKMTWaitForVerticalBlankEvent2(&Wait);
    ok(Status == STATUS_INVALID_PARAMETER, "%s: a wait for nine events on source %lu returned %08lx\n", When, Source, Status);
}

static D3DKMT_PRESENT_STATS PresentStats(const SCREEN *Screen)
{
    D3DKMT_GETDEVICESTATE Args = {Screen->Client.Device, D3DKMT_DEVICESTATE_PRESENT};
    NTSTATUS Status;

    Args.PresentState.VidPnSourceId = Screen->Head;
    Status = D3DKMTGetDeviceState(&Args);
    ok(Status == STATUS_SUCCESS, "The present statistics returned %08lx\n", Status);
    return Args.PresentState.PresentStats;
}

static void test_answers(const GPU *Gpu)
{
    static const ANSWERS NoPath = {STATUS_GRAPHICS_PRESENT_MODE_CHANGED, STATUS_GRAPHICS_PRESENT_MODE_CHANGED,
                                   STATUS_GRAPHICS_MODE_NOT_PINNED, STATUS_GRAPHICS_PRESENT_OCCLUDED};
    static const ANSWERS NoSource = {STATUS_INVALID_PARAMETER, STATUS_INVALID_PARAMETER, STATUS_INVALID_PARAMETER,
                                     STATUS_INVALID_PARAMETER};
    ANSWERS Lit = {STATUS_SUCCESS, STATUS_GRAPHICS_PRESENT_OCCLUDED, STATUS_SUCCESS, STATUS_SUCCESS};
    D3DKMT_CHECKOCCLUSION Occlusion = {(HWND)(ULONG_PTR)0x12345678};
    D3DKMT_PRESENT_STATS Stats;
    SCREEN Screen, Stranger = {{0}};
    NTSTATUS Status;
    CALLS Calls;
    LONG64 First;

    Connect(Gpu, 0);
    ok(!D3DKMTCheckExclusiveOwnership(), "A source is owned before the test\n");
    if (!CreateScreen(&Screen, Gpu, 0, 1024, 768))
        return;
    ok(D3DKMTCheckExclusiveOwnership() == TRUE, "No source is owned exclusively\n");
    CheckAnswers(&Screen.Client, 0, &Lit, "owned");
    CheckAnswers(&Screen.Client, 1, &NoPath, "owned");
    CheckAnswers(&Screen.Client, 2, &NoSource, "owned");
    Status = D3DKMTCheckOcclusion(&Occlusion);
    ok(Status == STATUS_GRAPHICS_PRESENT_OCCLUDED, "The occlusion of no window is %08lx\n", Status);

    Step(&Screen);
    Stats = PresentStats(&Screen);
    ok(Stats.PresentCount == 0 && Stats.PresentRefreshCount == 0 && Stats.SyncRefreshCount == 0 && Stats.SyncQPCTime.QuadPart == 0,
       "Before the first flip: present %u refresh %u sync %u time %I64d\n", Stats.PresentCount, Stats.PresentRefreshCount,
       Stats.SyncRefreshCount, Stats.SyncQPCTime.QuadPart);
    First = GpuMark(Gpu);
    Status = Flip(&Screen, 1, D3DDDI_FLIPINTERVAL_ONE);
    ok(Status == STATUS_SUCCESS, "The flip returned %08lx\n", Status);
    WaitForFlipCalls(Gpu, &Calls, First, 1);
    FreeCalls(&Calls);
    Step(&Screen);
    do
        Stats = PresentStats(&Screen);
    while (Stats.PresentCount == 0 && Status == STATUS_SUCCESS);
    ok(Stats.PresentCount == 1 && Stats.SyncRefreshCount == Stats.PresentRefreshCount && Stats.SyncQPCTime.QuadPart != 0,
       "After the first flip: present %u refresh %u sync %u time %I64d\n", Stats.PresentCount, Stats.PresentRefreshCount,
       Stats.SyncRefreshCount, Stats.SyncQPCTime.QuadPart);

    if (CreateClient(&Stranger.Client, Gpu, 0))
    {
        Stranger.Primary[0] = CreatePrimary(&Stranger.Client, 0, 1024, 768);
        Status = MakeResident(&Stranger.Client, Stranger.Primary[0]);
        ok(Status == STATUS_SUCCESS, "Making the primary of another device resident failed: %08lx\n", Status);
        Status = Flip(&Stranger, 0, D3DDDI_FLIPINTERVAL_ONE);
        ok(Status == STATUS_GRAPHICS_NOT_EXCLUSIVE_MODE_OWNER, "The flip of another device returned %08lx\n", Status);
        Status = SetMode(&Stranger, Stranger.Primary[0]);
        ok(Status == STATUS_GRAPHICS_NOT_EXCLUSIVE_MODE_OWNER, "The mode set of another device returned %08lx\n", Status);
        DestroyMemory(&Stranger.Client, Stranger.Primary[0]);
        DestroyClient(&Stranger.Client);
    }

    WriteHead(&Screen, TESTGPU_HEAD_CONTROL, ReadHead(&Screen, TESTGPU_HEAD_CONTROL) & ~TESTGPU_CONTROL_MANUAL);
    SetOwner(&Screen.Client, 0, D3DKMT_VIDPNSOURCEOWNER_UNOWNED);
    ok(!D3DKMTCheckExclusiveOwnership(), "A source is still owned after it was given back\n");
    Lit.Ownership = STATUS_GRAPHICS_PRESENT_UNOCCLUDED;
    CheckAnswers(&Screen.Client, 0, &Lit, "given back");
    CheckAnswers(&Screen.Client, 1, &NoPath, "given back");
    SetOwner(&Screen.Client, 0, D3DKMT_VIDPNSOURCEOWNER_SHARED);
    ok(!D3DKMTCheckExclusiveOwnership(), "A shared source is owned exclusively\n");
    Lit.Ownership = STATUS_SUCCESS;
    CheckAnswers(&Screen.Client, 0, &Lit, "shared");
    DestroyScreen(&Screen);
}

typedef struct _RAMP
{
    ULONG64 Type;
    ULONG64 Value;
} RAMP;

#define NORMAL_RAMP 0x8080

/* The driver sees the middle of a table, or the middle and the scale of a DXGI ramp */
static RAMP CheckRamp(const GPU *Gpu, LONG64 First, ULONG64 Type, ULONG64 Value, const char *When)
{
    CALLS Calls = GpuCalls(Gpu, First);
    RAMP Ramp = {0};
    ULONG Index;

    for (Index = 0; Index < Calls.Count; Index++)
    {
        const TESTGPU_TRACE_RECORD *Record = &Calls.Records[Index];

        if ((Record->Ddi != TestGpuUpdateActiveVidPnPresentPath && Record->Ddi != TestGpuSetTargetGamma) || Record->Arguments[0] != 0)
            continue;
        Ramp.Type = Record->Arguments[2];
        Ramp.Value = Record->Arguments[4];
    }
    FreeCalls(&Calls);
    ok(Ramp.Type == Type && Ramp.Value == Value, "%s: the driver has a ramp of type %I64u with %I64x, expected type %I64u with %I64x\n",
       When, Ramp.Type, Ramp.Value, Type, Value);
    return Ramp;
}

static NTSTATUS SetRamp(const CLIENT *Client, ULONG Slope)
{
    static D3DDDI_GAMMA_RAMP_RGB256x3x16 Table;
    D3DKMT_SETGAMMARAMP Args = {Client->Device, 0, D3DDDI_GAMMARAMP_RGB256x3x16};
    ULONG Index;

    for (Index = 0; Index < 256; Index++)
        Table.Red[Index] = Table.Green[Index] = Table.Blue[Index] = (USHORT)(Index * Slope);
    Args.pGammaRampRgb256x3x16 = &Table;
    Args.Size = sizeof(Table);
    return D3DKMTSetGammaRamp(&Args);
}

static NTSTATUS AdjustRamp(const GPU *Gpu, float Scale, float Offset)
{
    D3DKMT_ADJUSTFULLSCREENGAMMA Args = {Gpu->Adapter, 0, {Scale, Scale, Scale}, {Offset, Offset, Offset}};

    return D3DKMTAdjustFullscreenGamma(&Args);
}

static void test_gamma(const GPU *Gpu)
{
    static D3DDDI_GAMMA_RAMP_RGB256x3x16 Table;
    static D3DDDI_GAMMA_RAMP_DXGI_1 Curve;
    static const struct
    {
        D3DDDI_GAMMARAMP_TYPE Type;
        void *Data;
        ULONG Size;
    } Refused[] =
    {
        {D3DDDI_GAMMARAMP_DEFAULT, NULL, 0},
        {D3DDDI_GAMMARAMP_UNINITIALIZED, NULL, 0},
        {D3DDDI_GAMMARAMP_RGB256x3x16, &Table, sizeof(Table) - 2},
        {D3DDDI_GAMMARAMP_RGB256x3x16, &Table, sizeof(Table) + 2},
        {D3DDDI_GAMMARAMP_RGB256x3x16, NULL, sizeof(Table)},
        {D3DDDI_GAMMARAMP_DXGI_1, &Curve, sizeof(Curve) - 2},
    };
    static const struct
    {
        float Scale;
        float Offset;
        NTSTATUS Status;
        ULONG Value;
    } Adjustments[] =
    {
        {1.5f, 0, STATUS_SUCCESS, 0x2580},
        {4, 0, STATUS_SUCCESS, 0x6400},
        {0.2f, 0, STATUS_SUCCESS, 0x500},
        {0.9999f, 0, STATUS_SUCCESS, 0x18FF},
        {1, 0.5f, STATUS_SUCCESS, 0x98FF},
        {1, -0.05f, STATUS_SUCCESS, 0xC33},
        {4, 0.59f, STATUS_SUCCESS, 0xFB09},
        {4, 0.599f, STATUS_SUCCESS, 0xFD57},
        {0.2f, -0.5f, STATUS_SUCCESS, 0},
        {4.0001f, 0, STATUS_INVALID_PARAMETER},
        {0.1999f, 0, STATUS_INVALID_PARAMETER},
        {0, 0, STATUS_INVALID_PARAMETER},
        {-1, 0, STATUS_INVALID_PARAMETER},
        {1, 0.6f, STATUS_INVALID_PARAMETER},
        {1, -0.6f, STATUS_INVALID_PARAMETER}
    };
    static const struct
    {
        float Value;
        float Scale;
        float Offset;
        ULONG Bits;
    } Curves[] =
    {
        {1, 2, 0.5f, 0x3F800000},
        {100, 4, 0, 0x3F800000},
        {0.25f, 1, -0.5f, 0},
        {0.25f, 0.5f, 0.25f, 0x3EC00000},
        {-1, 1, 0, 0xBF800000}
    };
    D3DKMT_SETGAMMARAMP Args = {0};
    SCREEN Screen;
    LONG64 First;
    NTSTATUS Adjusted, Status;
    ULONG Index;

    Connect(Gpu, 0);
    if (!CreateScreen(&Screen, Gpu, 0, 1024, 768))
        return;
    WriteHead(&Screen, TESTGPU_HEAD_CONTROL, ReadHead(&Screen, TESTGPU_HEAD_CONTROL) & ~TESTGPU_CONTROL_MANUAL);
    Args.hDevice = Screen.Client.Device;
    First = GpuMark(Gpu);
    for (Index = 0; Index < ARRAYSIZE(Refused); Index++)
    {
        Args.Type = Refused[Index].Type;
        Args.pGammaRampRgb256x3x16 = Refused[Index].Data;
        Args.Size = Refused[Index].Size;
        Status = D3DKMTSetGammaRamp(&Args);
        ok(Status == STATUS_INVALID_PARAMETER, "Bad ramp %lu returned %08lx\n", Index, Status);
    }
    CheckRamp(Gpu, First, 0, 0, "after refused ramps");
    First = GpuMark(Gpu);
    Status = SetRamp(&Screen.Client, 50);
    ok(Status == STATUS_SUCCESS, "A table returned %08lx\n", Status);
    CheckRamp(Gpu, First, D3DDDI_GAMMARAMP_RGB256x3x16, 50 * 128, "a table of the owner");
    First = GpuMark(Gpu);
    Status = AdjustRamp(Gpu, 0.5f, 0.25f);
    ok(Status == STATUS_SUCCESS, "Adjusting a table returned %08lx\n", Status);
    CheckRamp(Gpu, First, D3DDDI_GAMMARAMP_RGB256x3x16, 0x4C7F, "an adjusted table");
    First = GpuMark(Gpu);
    Status = SetRamp(&Screen.Client, 50);
    ok(Status == STATUS_SUCCESS, "A table returned %08lx\n", Status);
    CheckRamp(Gpu, First, D3DDDI_GAMMARAMP_RGB256x3x16, 0x4C7F, "a table after an adjustment");
    First = GpuMark(Gpu);
    Status = AdjustRamp(Gpu, 1, 0);
    ok(Status == STATUS_SUCCESS, "Adjusting a table by nothing returned %08lx\n", Status);
    CheckRamp(Gpu, First, D3DDDI_GAMMARAMP_RGB256x3x16, 50 * 128, "a table adjusted by nothing");

    Curve.Scale.Red = Curve.Scale.Green = Curve.Scale.Blue = 1;
    Curve.GammaCurve[512].Red = Curve.GammaCurve[512].Green = Curve.GammaCurve[512].Blue = 1;
    Args.Type = D3DDDI_GAMMARAMP_DXGI_1;
    Args.pGammaRampDXGI1 = &Curve;
    Args.Size = sizeof(Curve);
    First = GpuMark(Gpu);
    Status = D3DKMTSetGammaRamp(&Args);
    ok(Status == STATUS_SUCCESS, "A DXGI ramp returned %08lx\n", Status);
    CheckRamp(Gpu, First, D3DDDI_GAMMARAMP_DXGI_1, 0x3F8000003F800000, "a DXGI ramp");
    First = GpuMark(Gpu);
    Status = AdjustRamp(Gpu, 0.5f, 0);
    ok(Status == STATUS_SUCCESS, "Adjusting a DXGI ramp returned %08lx\n", Status);
    CheckRamp(Gpu, First, D3DDDI_GAMMARAMP_DXGI_1, 0x3F0000003F800000, "an adjusted DXGI ramp");
    First = GpuMark(Gpu);
    Status = AdjustRamp(Gpu, 0.5f, 0);
    ok(Status == STATUS_SUCCESS, "Adjusting a DXGI ramp again returned %08lx\n", Status);
    CheckRamp(Gpu, First, D3DDDI_GAMMARAMP_DXGI_1, 0x3F0000003F800000, "a DXGI ramp adjusted twice");
    Status = AdjustRamp(Gpu, -1, 0);
    ok(Status == STATUS_INVALID_PARAMETER, "A negative scale returned %08lx\n", Status);

    First = GpuMark(Gpu);
    SetOwner(&Screen.Client, 0, D3DKMT_VIDPNSOURCEOWNER_UNOWNED);
    CheckRamp(Gpu, First, D3DDDI_GAMMARAMP_RGB256x3x16, NORMAL_RAMP, "the source given back");
    First = GpuMark(Gpu);
    Status = SetRamp(&Screen.Client, 60);
    ok(Status == STATUS_SUCCESS, "A table without the source returned %08lx\n", Status);
    CheckRamp(Gpu, First, D3DDDI_GAMMARAMP_RGB256x3x16, NORMAL_RAMP, "a table without the source");
    Status = AdjustRamp(Gpu, 1, 0);
    ok(Status == STATUS_INVALID_PARAMETER, "Adjusting without the source returned %08lx\n", Status);
    First = GpuMark(Gpu);
    SetOwner(&Screen.Client, 0, D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVE);
    CheckRamp(Gpu, First, D3DDDI_GAMMARAMP_RGB256x3x16, 30 * 128, "the source taken again");
    SetOwner(&Screen.Client, 0, D3DKMT_VIDPNSOURCEOWNER_UNOWNED);
    First = GpuMark(Gpu);
    Status = SetOwner(&Screen.Client, 0, D3DKMT_VIDPNSOURCEOWNER_SHARED);
    /* The compositor may have taken the source back first */
    ok(Status == STATUS_SUCCESS || Status == STATUS_GRAPHICS_VIDPN_SOURCE_IN_USE, "Sharing the source returned %08lx\n", Status);
    if (Status == STATUS_SUCCESS)
        CheckRamp(Gpu, First, D3DDDI_GAMMARAMP_RGB256x3x16, 30 * 128, "the source shared");
    ok((Adjusted = AdjustRamp(Gpu, 1, 0)) == STATUS_INVALID_PARAMETER, "Adjusting a shared source returned %08lx\n", Adjusted);
    if (Status == STATUS_GRAPHICS_VIDPN_SOURCE_IN_USE)
        SetOwner(&Screen.Client, 0, D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVE);
    First = GpuMark(Gpu);
    DestroyScreen(&Screen);
    CheckRamp(Gpu, First, D3DDDI_GAMMARAMP_RGB256x3x16, NORMAL_RAMP, "the device destroyed");
    if (!CreateScreen(&Screen, Gpu, 0, 1024, 768))
        return;
    First = GpuMark(Gpu);
    Status = SetRamp(&Screen.Client, 50);
    ok(Status == STATUS_SUCCESS, "A table of another device returned %08lx\n", Status);
    CheckRamp(Gpu, First, D3DDDI_GAMMARAMP_RGB256x3x16, 50 * 128, "a table of another device");
    for (Index = 0; Index < ARRAYSIZE(Adjustments); Index++)
    {
        First = GpuMark(Gpu);
        Status = AdjustRamp(Gpu, Adjustments[Index].Scale, Adjustments[Index].Offset);
        ok(Status == Adjustments[Index].Status, "Adjustment %lu returned %08lx\n", Index, Status);
        CheckRamp(Gpu, First, NT_SUCCESS(Status) ? D3DDDI_GAMMARAMP_RGB256x3x16 : 0, Adjustments[Index].Value, "an adjustment of the list");
    }
    for (Index = 0; Index < ARRAYSIZE(Curves); Index++)
    {
        Curve.GammaCurve[512].Green = Curves[Index].Value;
        AdjustRamp(Gpu, Curves[Index].Scale, Curves[Index].Offset);
        Args.hDevice = Screen.Client.Device;
        First = GpuMark(Gpu);
        Status = D3DKMTSetGammaRamp(&Args);
        ok(Status == STATUS_SUCCESS, "Curve %lu returned %08lx\n", Index, Status);
        CheckRamp(Gpu, First, D3DDDI_GAMMARAMP_DXGI_1, ((ULONG64)Curves[Index].Bits << 32) | 0x3F800000, "a curve of the list");
    }
    DestroyScreen(&Screen);
    if (!CreateScreen(&Screen, Gpu, 0, 1024, 768))
        return;
    First = GpuMark(Gpu);
    Status = AdjustRamp(Gpu, 0.5f, 0);
    ok(Status == STATUS_SUCCESS, "Adjusting without a ramp returned %08lx\n", Status);
    CheckRamp(Gpu, First, D3DDDI_GAMMARAMP_RGB256x3x16, NORMAL_RAMP / 2, "an adjustment without a ramp");
    SetOwner(&Screen.Client, 0, D3DKMT_VIDPNSOURCEOWNER_UNOWNED);
    First = GpuMark(Gpu);
    SetOwner(&Screen.Client, 0, D3DKMT_VIDPNSOURCEOWNER_EMULATED);
    CheckRamp(Gpu, First, D3DDDI_GAMMARAMP_RGB256x3x16, NORMAL_RAMP, "the source emulated");
    First = GpuMark(Gpu);
    SetRamp(&Screen.Client, 50);
    CheckRamp(Gpu, First, D3DDDI_GAMMARAMP_RGB256x3x16, NORMAL_RAMP, "a table on an emulated source");
    ok(AdjustRamp(Gpu, 0.5f, 0) == STATUS_INVALID_PARAMETER, "An emulated source was adjusted\n");
    First = GpuMark(Gpu);
    SetOwner(&Screen.Client, 0, D3DKMT_VIDPNSOURCEOWNER_UNOWNED);
    CheckRamp(Gpu, First, D3DDDI_GAMMARAMP_RGB256x3x16, NORMAL_RAMP, "an emulated source given back");
    DestroyScreen(&Screen);
}

static void test_polls(const GPU *Gpu)
{
    D3DKMT_POLLDISPLAYCHILDREN Args;
    NTSTATUS Status;
    CALLS Calls;
    LONG64 First;
    ULONG Index, Record, Children, Descriptors;

    Connect(Gpu, 0);
    for (Index = 0; Index < 8; Index++)
    {
        ZeroMemory(&Args, sizeof(Args));
        Args.hAdapter = Gpu->Adapter;
        Args.NonDestructiveOnly = Index & 1;
        Args.PollInterruptible = (Index >> 1) & 1;
        Args.SynchronousPolling = (Index >> 2) & 1;
        do
        {
            First = GpuMark(Gpu);
            Status = D3DKMTPollDisplayChildren(&Args);
        } while (Status == STATUS_GRAPHICS_POLLING_TOO_FREQUENTLY);
        ok(Status == (Args.NonDestructiveOnly || Args.SynchronousPolling ? STATUS_SUCCESS : STATUS_ALREADY_COMPLETE),
           "Poll %lu returned %08lx\n", Index, Status);
        Calls = GpuCalls(Gpu, First);
        Children = CountCalls(&Calls, TestGpuQueryChildStatus);
        Descriptors = CountCalls(&Calls, TestGpuQueryDeviceDescriptor);
        /* A synchronous poll that disturbs nothing skips the children within the limit instead of failing */
        ok(Children == (Args.PollInterruptible && Index != 7 ? 2 : 0), "Poll %lu asks for the status of %lu children\n", Index, Children);
        ok(Descriptors == !Args.NonDestructiveOnly, "Poll %lu reads %lu descriptors\n", Index, Descriptors);
        for (Record = 0; Record < Calls.Count; Record++)
        {
            if (Calls.Records[Record].Ddi == TestGpuQueryChildStatus)
                ok(Calls.Records[Record].Arguments[2] == Args.NonDestructiveOnly, "Poll %lu asks with %I64u\n", Index,
                   Calls.Records[Record].Arguments[2]);
        }
        FreeCalls(&Calls);
        Status = D3DKMTPollDisplayChildren(&Args);
        ok(Status == (Args.SynchronousPolling ? STATUS_SUCCESS : STATUS_GRAPHICS_POLLING_TOO_FREQUENTLY),
           "Poll %lu at once again returned %08lx\n", Index, Status);
    }
    do
    {
        First = GpuMark(Gpu);
        Status = D3DKMTPollDisplayChildren(&Args);
        ok(Status == STATUS_SUCCESS, "A repeated synchronous poll returned %08lx\n", Status);
        Calls = GpuCalls(Gpu, First);
        Children = CountCalls(&Calls, TestGpuQueryChildStatus);
        FreeCalls(&Calls);
    } while (Children == 0 && Status == STATUS_SUCCESS);
    ok(Children == 2, "A synchronous poll after the limit asks for the status of %lu children\n", Children);
    for (Index = 0; Index < 8; Index++)
    {
        ZeroMemory(&Args, sizeof(Args));
        Args.hAdapter = Index < 4 ? 0 : Gpu->Adapter;
        Args.PollAllAdapters = 1;
        Args.NonDestructiveOnly = Index & 1;
        Args.SynchronousPolling = (Index >> 1) & 1;
        Args.PollInterruptible = 1;
        Status = D3DKMTPollDisplayChildren(&Args);
        ok(Status == (Index < 4 ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER), "Poll %lu of all adapters returned %08lx\n", Index, Status);
    }
}

void WaitForPicture(const GPU *Gpu, ULONG Head)
{
    MSG Message;

    while (!(GpuRead(Gpu, TESTGPU_HEAD(Head, TESTGPU_HEAD_CONTROL)) & TESTGPU_CONTROL_VISIBLE))
    {
        while (PeekMessageW(&Message, NULL, 0, 0, PM_REMOVE))
            DispatchMessageW(&Message);
        SwitchToThread();
    }
}

static void WaitForDesktop(const GPU *Gpu)
{
    WaitForPicture(Gpu, 0);
    WaitForPicture(Gpu, 1);
}

static void test_releases(const GPU *Gpu)
{
    ULONG Head, Repeat, Hidden;
    NTSTATUS Status;
    CLIENT Client;
    SCREEN Screen;
    LONG64 First;
    CALLS Calls;

    Connect(Gpu, 0);
    Connect(Gpu, 1);
    WaitForDesktop(Gpu);
    if (CreateClient(&Client, Gpu, 0))
    {
        First = GpuMark(Gpu);
        Status = D3DKMTReleaseProcessVidPnSourceOwners(GetCurrentProcess());
        ok(Status == STATUS_SUCCESS, "A release without a source returned %08lx\n", Status);
        Calls = GpuCalls(Gpu, First);
        ok(CountCalls(&Calls, TestGpuSetVidPnSourceVisibility) == 0, "A release without a source changes the visibility\n");
        FreeCalls(&Calls);
        DestroyClient(&Client);
    }
    for (Head = 0; Head < 2; Head++)
    {
        if (!CreateScreen(&Screen, Gpu, Head, 1024, 768))
            return;
        Step(&Screen);
        for (Repeat = 0; Repeat < 2; Repeat++)
        {
            First = GpuMark(Gpu);
            Status = D3DKMTReleaseProcessVidPnSourceOwners(GetCurrentProcess());
            ok(Status == STATUS_SUCCESS, "Release %lu of source %lu returned %08lx\n", Repeat, Head, Status);
            Calls = GpuCalls(Gpu, First);
            Hidden = CountCalls(&Calls, TestGpuSetVidPnSourceVisibility);
            /* The desktop may be back on the screens before the second release */
            if (Repeat == 0)
                ok(Hidden >= 2, "The release of source %lu hides %lu sources\n", Head, Hidden);
            ok(!FindCall(&Calls, TestGpuCommitVidPn, 0), "Release %lu of source %lu changes a mode\n", Repeat, Head);
            FreeCalls(&Calls);
        }
        DestroyScreen(&Screen);
        WaitForDesktop(Gpu);
        trace("the desktop is back after source %lu\n", Head);
        if (!CreateScreen(&Screen, Gpu, Head, 1024, 768))
            return;
        Step(&Screen);
        DestroyScreen(&Screen);
        WaitForDesktop(Gpu);
        trace("the desktop is back after the device of source %lu\n", Head);
    }
}

/* The desktop leaves the fourth byte of a pixel to its compositor, so either value of it is the picture */
static void WaitForColor(const GPU *Gpu, ULONG Head, HWND Window, COLORREF Color, ULONG Width, ULONG Height)
{
    ULONG Pixel = GetRValue(Color) << 16 | GetGValue(Color) << 8 | GetBValue(Color);
    ULONG Clear = PictureOf(Pixel, Width, Height), Opaque = PictureOf(0xFF000000 | Pixel, Width, Height), Last = 0, Crc;
    MSG Message;

    do
    {
        while (PeekMessageW(&Message, NULL, 0, 0, PM_REMOVE))
            DispatchMessageW(&Message);
        /* The shell can put its taskbar on a new monitor at any time */
        if (GetWindow(Window, GW_HWNDPREV) != NULL)
            SetWindowPos(Window, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        DwmFlush();
        Crc = GpuRead(Gpu, TESTGPU_HEAD(Head, TESTGPU_HEAD_CRC));
        if (Crc != Last)
            trace("source %lu shows checksum %08lx, not %08lx or %08lx\n", Head, Crc, Clear, Opaque);
        Last = Crc;
    } while (Crc != Clear && Crc != Opaque);
}

static LRESULT CALLBACK PictureProc(HWND Window, UINT Message, WPARAM wParam, LPARAM lParam)
{
    if (Message == WM_SETCURSOR)
    {
        SetCursor(NULL);
        return TRUE;
    }
    const COLORREF *Color = (const COLORREF *)GetWindowLongPtrW(Window, GWLP_USERDATA);
    PAINTSTRUCT Paint;
    HBRUSH Brush;

    if (Message != WM_PAINT || Color == NULL)
        return DefWindowProcW(Window, Message, wParam, lParam);
    Brush = CreateSolidBrush(*Color);
    BeginPaint(Window, &Paint);
    ok(FillRect(Paint.hdc, &Paint.rcPaint, Brush) != 0, "Filling the window failed\n");
    EndPaint(Window, &Paint);
    DeleteObject(Brush);
    return 0;
}

HWND CoverMonitor(const GPU *Gpu, ULONG Head, const COLORREF *Color, DEVMODEW *Mode)
{
    WNDCLASSW Class = {0};
    WCHAR Name[32];
    HWND Window;

    ZeroMemory(Mode, sizeof(*Mode));
    Mode->dmSize = sizeof(*Mode);
    while (!FindOutput(Gpu, Head, Name) || !EnumDisplaySettingsExW(Name, ENUM_CURRENT_SETTINGS, Mode, 0) || Mode->dmPelsWidth == 0)
        SwitchToThread();
    trace("source %lu is %ls, %lux%lu at %ld,%ld\n", Head, Name, Mode->dmPelsWidth, Mode->dmPelsHeight, Mode->dmPosition.x, Mode->dmPosition.y);
    Class.lpfnWndProc = PictureProc;
    Class.lpszClassName = L"LiberNT desktop picture";
    RegisterClassW(&Class);
    Window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, Class.lpszClassName, NULL, WS_POPUP,
                             Mode->dmPosition.x, Mode->dmPosition.y, Mode->dmPelsWidth, Mode->dmPelsHeight, NULL, NULL, NULL, NULL);
    ok(Window != NULL, "Creating the window failed: %lu\n", GetLastError());
    SetWindowLongPtrW(Window, GWLP_USERDATA, (LONG_PTR)Color);
    ShowWindow(Window, SW_SHOWNOACTIVATE);
    return Window;
}

HWND FindTaskbar(POINTL Position)
{
    POINT Corner = {Position.x, Position.y};
    HMONITOR Monitor = MonitorFromPoint(Corner, MONITOR_DEFAULTTONULL);
    HWND Taskbar = NULL;

    while ((Taskbar = FindWindowExW(NULL, Taskbar, L"Shell_SecondaryTrayWnd", NULL)) != NULL)
    {
        if (MonitorFromWindow(Taskbar, MONITOR_DEFAULTTONULL) == Monitor)
            break;
    }
    return Taskbar;
}

static void FillWindow(HWND Window, const COLORREF *Color)
{
    MSG Message;

    SetWindowLongPtrW(Window, GWLP_USERDATA, (LONG_PTR)Color);
    ok(SetWindowPos(Window, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE), "Raising the window failed: %lu\n", GetLastError());
    ok(RedrawWindow(Window, NULL, NULL, RDW_INVALIDATE | RDW_UPDATENOW), "Painting the window failed\n");
    while (PeekMessageW(&Message, NULL, 0, 0, PM_REMOVE))
        DispatchMessageW(&Message);
}

static void test_desktop(const GPU *Gpu)
{
    static const COLORREF Colors[] = {RGB(16, 32, 48), RGB(255, 255, 255), RGB(200, 0, 90)};
    DEVMODEW Mode[2];
    HWND Window[2];
    SCREEN Screen;
    ULONG Head, Index;

    Connect(Gpu, 0);
    Connect(Gpu, 1);
    WaitForDesktop(Gpu);
    for (Head = 0; Head < 2; Head++)
        Window[Head] = CoverMonitor(Gpu, Head, &Colors[Head], &Mode[Head]);
    ok(Mode[0].dmPosition.x != Mode[1].dmPosition.x || Mode[0].dmPosition.y != Mode[1].dmPosition.y, "Both monitors are at %ld,%ld\n",
       Mode[0].dmPosition.x, Mode[0].dmPosition.y);
    for (Index = 0; Index < ARRAYSIZE(Colors); Index++)
    {
        for (Head = 0; Head < 2; Head++)
            FillWindow(Window[Head], &Colors[(Index + Head) % ARRAYSIZE(Colors)]);
        for (Head = 0; Head < 2; Head++)
        {
            WaitForColor(Gpu, Head, Window[Head], Colors[(Index + Head) % ARRAYSIZE(Colors)], Mode[Head].dmPelsWidth, Mode[Head].dmPelsHeight);
            ok(TRUE, "Source %lu shows color %lu\n", Head, Index);
        }
    }
    for (Head = 0; Head < 2; Head++)
    {
        if (!CreateScreen(&Screen, Gpu, Head, Mode[Head].dmPelsWidth, Mode[Head].dmPelsHeight))
            break;
        Step(&Screen);
        CheckPicture(&Screen, 0, "the source taken from the desktop");
        DestroyScreen(&Screen);
        for (Index = 0; Index < 2; Index++)
        {
            FillWindow(Window[Index], &Colors[(ARRAYSIZE(Colors) - 1 + Index) % ARRAYSIZE(Colors)]);
            WaitForColor(Gpu, Index, Window[Index], Colors[(ARRAYSIZE(Colors) - 1 + Index) % ARRAYSIZE(Colors)], Mode[Index].dmPelsWidth, Mode[Index].dmPelsHeight);
            ok(TRUE, "Source %lu shows the desktop after source %lu\n", Index, Head);
        }
        trace("the desktop is back after source %lu\n", Head);
    }
    for (Head = 0; Head < 2; Head++)
        DestroyWindow(Window[Head]);
}

/* A poll that disturbs less, or asks fewer outputs, than one of the last second is left out */
static void test_polllimit(const GPU *Gpu)
{
    D3DKMT_POLLDISPLAYCHILDREN Args[2];
    ULONG Index, Which, Strength[2], Children, Descriptors;
    NTSTATUS Status, Expected;
    LONG64 First;
    CALLS Calls;
    BOOL Skipped;

    Connect(Gpu, 0);
    for (Index = 0; Index < 32; Index++)
    {
        ZeroMemory(Args, sizeof(Args));
        for (Which = 0; Which < 2; Which++)
        {
            Args[Which].hAdapter = Gpu->Adapter;
            Args[Which].NonDestructiveOnly = TRUE;
        }
        do
            Status = D3DKMTPollDisplayChildren(&Args[0]);
        while (Status == STATUS_GRAPHICS_POLLING_TOO_FREQUENTLY);
        Strength[0] = Index & 3;
        Strength[1] = (Index >> 2) & 3;
        for (Which = 0; Which < 2; Which++)
        {
            Args[Which].NonDestructiveOnly = Strength[Which] < 2;
            Args[Which].PollInterruptible = Strength[Which] & 1;
        }
        Args[1].SynchronousPolling = Index >> 4;
        Status = D3DKMTPollDisplayChildren(&Args[0]);
        Expected = Strength[0] == 0 ? STATUS_GRAPHICS_POLLING_TOO_FREQUENTLY : Strength[0] < 2 ? STATUS_SUCCESS : STATUS_ALREADY_COMPLETE;
        ok(Status == Expected, "Poll %lu before poll %lu returned %08lx\n", Strength[0], Strength[1], Status);
        First = GpuMark(Gpu);
        Status = D3DKMTPollDisplayChildren(&Args[1]);
        Calls = GpuCalls(Gpu, First);
        Children = CountCalls(&Calls, TestGpuQueryChildStatus);
        Descriptors = CountCalls(&Calls, TestGpuQueryDeviceDescriptor);
        FreeCalls(&Calls);
        Skipped = Strength[1] <= Strength[0];
        Expected = Args[1].SynchronousPolling ? STATUS_SUCCESS : Skipped ? STATUS_GRAPHICS_POLLING_TOO_FREQUENTLY :
                   Strength[1] < 2 ? STATUS_SUCCESS : STATUS_ALREADY_COMPLETE;
        ok(Status == Expected, "%s poll %lu after poll %lu returned %08lx, expected %08lx\n",
           Args[1].SynchronousPolling ? "Synchronous" : "Asynchronous", Strength[1], Strength[0], Status, Expected);
        ok(Children == (!Skipped && (Strength[1] & 1) ? 2 : 0), "Poll %lu after poll %lu asks for the status of %lu children\n",
           Strength[1], Strength[0], Children);
        ok(Descriptors == (!Skipped && Strength[1] >= 2), "Poll %lu after poll %lu reads %lu descriptors\n", Strength[1], Strength[0], Descriptors);
    }
    /* Without a mode reset only a failure is told */
    Args[0].NonDestructiveOnly = FALSE;
    Args[0].DisableModeReset = TRUE;
    Status = D3DKMTPollDisplayChildren(&Args[0]);
    ok(Status == STATUS_SUCCESS, "A poll without a mode reset returned %08lx\n", Status);
    Status = D3DKMTPollDisplayChildren(&Args[0]);
    ok(Status == STATUS_SUCCESS, "A repeated poll without a mode reset returned %08lx\n", Status);
}


/* Windows 11 stops in dxgmms2 when this driver flips with GPU page tables, so the clocks need no source */
static void test_clocks(const GPU *Gpu)
{
    D3DKMT_QUERYCLOCKCALIBRATION Clock = {Gpu->Adapter};
    D3DKMT_SETSTABLEPOWERSTATE Power = {Gpu->Adapter, TRUE};
    D3DKMT_QUERYADAPTERINFO Query = {Gpu->Adapter, KMTQAITYPE_DRIVERVERSION};
    D3DKMT_DRIVERVERSION Version = KMT_DRIVERVERSION_WDDM_1_0;
    NTSTATUS Status, Expected;
    LONG64 First;
    CALLS Calls;
    BOOL PageTables;

    Query.pPrivateDriverData = &Version;
    Query.PrivateDriverDataSize = sizeof(Version);
    Status = D3DKMTQueryAdapterInfo(&Query);
    ok(Status == STATUS_SUCCESS, "The driver version returned %08lx\n", Status);
    PageTables = Version >= KMT_DRIVERVERSION_WDDM_2_0;
    for (Clock.NodeOrdinal = 0; Clock.NodeOrdinal < 5; Clock.NodeOrdinal++)
    {
        First = GpuMark(Gpu);
        Status = D3DKMTQueryClockCalibration(&Clock);
        Expected = Clock.NodeOrdinal >= 3 ? STATUS_INVALID_PARAMETER : PageTables ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
        ok(Status == Expected, "The clock of node %u returned %08lx, expected %08lx\n", Clock.NodeOrdinal, Status, Expected);
        Calls = GpuCalls(Gpu, First);
        ok(CountCalls(&Calls, TestGpuCalibrateGpuClock) == NT_SUCCESS(Expected), "The clock of node %u asks the driver %lu times\n",
           Clock.NodeOrdinal, CountCalls(&Calls, TestGpuCalibrateGpuClock));
        FreeCalls(&Calls);
    }
    Status = D3DKMTSetStablePowerState(&Power);
    ok(Status == STATUS_SUCCESS, "Turning the stable power state on returned %08lx\n", Status);
    Power.Enabled = FALSE;
    Status = D3DKMTSetStablePowerState(&Power);
    ok(Status == STATUS_SUCCESS, "Turning the stable power state off returned %08lx\n", Status);
}

/* Windows 11 can leave the monitors dark until a window repaints */
static void RepaintDesktop(const GPU *Gpu)
{
    MSG Message;
    ULONG Head;

    for (Head = 0; Head < 2; Head++)
    {
        while (!(GpuRead(Gpu, TESTGPU_HEAD(Head, TESTGPU_HEAD_CONTROL)) & TESTGPU_CONTROL_VISIBLE))
        {
            InvalidateRect(NULL, NULL, TRUE);
            while (PeekMessageW(&Message, NULL, 0, 0, PM_REMOVE))
                DispatchMessageW(&Message);
            DwmFlush();
        }
    }
}

static HWND PlaceWindow(DWORD Style, HWND Parent, LONG X, LONG Y)
{
    HWND Window = CreateWindowExW(0, L"static", L"occlusion", Style, X, Y, 200, 150, Parent, NULL, GetModuleHandleW(NULL), NULL);

    ok(Window != NULL, "Creating a window failed: %lu\n", GetLastError());
    return Window;
}

#define EITHER_ANSWER ((NTSTATUS)0xFFFFFFFF)

/* Windows 11 gives both answers for a window without anything on the screen, from one call to the next */
static NTSTATUS ExpectedOcclusion(HWND Window, const RECT *Monitors, ULONG Owned)
{
    RECT Rect, Both;
    ULONG Head;

    if (Window == NULL)
        return STATUS_INVALID_PARAMETER;
    if (!IsWindow(Window))
        return STATUS_GRAPHICS_PRESENT_OCCLUDED;
    if (GetAncestor(Window, GA_PARENT) != GetDesktopWindow() && !(GetWindowLongW(Window, GWL_STYLE) & WS_CHILD))
        return STATUS_SUCCESS;
    GetWindowRect(Window, &Rect);
    if (!(GetWindowLongW(Window, GWL_STYLE) & WS_VISIBLE) || (!IntersectRect(&Both, &Rect, &Monitors[0]) && !IntersectRect(&Both, &Rect, &Monitors[1])))
        return EITHER_ANSWER;
    for (Head = 0; Head < 2; Head++)
    {
        if ((Owned & (1 << Head)) && IntersectRect(&Both, &Rect, &Monitors[Head]) && EqualRect(&Both, &Rect))
            return STATUS_GRAPHICS_PRESENT_OCCLUDED;
    }
    return STATUS_SUCCESS;
}

static BOOL OcclusionMatches(NTSTATUS Status, NTSTATUS Expected)
{
    if (Expected == EITHER_ANSWER)
        return Status == STATUS_SUCCESS || Status == STATUS_GRAPHICS_PRESENT_OCCLUDED;
    return Status == Expected;
}

static BOOL StillOwned(const GPU *Gpu, ULONG Owned)
{
    D3DKMT_CHECKVIDPNEXCLUSIVEOWNERSHIP Ownership = {Gpu->Adapter};

    for (Ownership.VidPnSourceId = 0; Ownership.VidPnSourceId < 2; Ownership.VidPnSourceId++)
    {
        if ((Owned & (1 << Ownership.VidPnSourceId)) && D3DKMTCheckVidPnExclusiveOwnership(&Ownership) != STATUS_GRAPHICS_PRESENT_OCCLUDED)
            return FALSE;
    }
    return TRUE;
}

typedef enum _OCCLUSION_WINDOW
{
    NoWindow, UnknownWindow, DesktopWindow, FirstWindow, SecondWindow, MinimizedWindow, HiddenWindow, MessageWindow, FarWindow, CoveredWindow,
    MovedWindow, ChildWindow, FramedWindow, HiddenChildWindow, OcclusionWindows
} OCCLUSION_WINDOW;

static void CheckOcclusions(const GPU *Gpu, const HWND *Windows, const RECT *Monitors, ULONG Owned)
{
    static const LONG Steps[] = {-201, -200, -199, -100, -8, -1, 0, 1};
    NTSTATUS Status[OcclusionWindows], Expected[OcclusionWindows], Moved[2][2][ARRAYSIZE(Steps)], ExpectedMoved[2][2][ARRAYSIZE(Steps)];
    D3DKMT_CHECKOCCLUSION Occlusion;
    ULONG Index, Which, Head;
    SCREEN Screen[2];
    BOOL Kept;

    /* Windows 11 can take the sources back while the windows move, and the round starts again */
    do
    {
        for (Head = 0; Head < 2; Head++)
        {
            if (Owned & (1 << Head))
                CreateScreen(&Screen[Head], Gpu, Head, Monitors[Head].right - Monitors[Head].left, Monitors[Head].bottom - Monitors[Head].top);
        }
        for (Index = 0; Index < OcclusionWindows; Index++)
        {
            Occlusion.hWindow = Windows[Index];
            Status[Index] = D3DKMTCheckOcclusion(&Occlusion);
            Expected[Index] = ExpectedOcclusion(Windows[Index], Monitors, Owned);
        }
        for (Which = 0; Which < 2; Which++)
        {
            Occlusion.hWindow = Windows[Which ? FramedWindow : MovedWindow];
            for (Head = 0; Head < 2; Head++)
            {
                for (Index = 0; Index < ARRAYSIZE(Steps); Index++)
                {
                    SetWindowPos(Occlusion.hWindow, NULL, Monitors[Head].left + Steps[Index], Monitors[Head].top + 300, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
                    Moved[Which][Head][Index] = D3DKMTCheckOcclusion(&Occlusion);
                    ExpectedMoved[Which][Head][Index] = ExpectedOcclusion(Occlusion.hWindow, Monitors, Owned);
                }
            }
        }
        Kept = StillOwned(Gpu, Owned);
        for (Head = 0; Head < 2; Head++)
        {
            if (Owned & (1 << Head))
                DestroyScreen(&Screen[Head]);
        }
        RepaintDesktop(Gpu);
    } while (!Kept);
    for (Index = 0; Index < OcclusionWindows; Index++)
        ok(OcclusionMatches(Status[Index], Expected[Index]), "Sources %lx owned: the occlusion of window %lu is %08lx, expected %08lx\n", Owned, Index, Status[Index], Expected[Index]);
    for (Index = 0; Index < ARRAYSIZE(Steps) * 4; Index++)
    {
        ok(OcclusionMatches(Moved[Index >> 4][Index >> 3 & 1][Index & 7], ExpectedMoved[Index >> 4][Index >> 3 & 1][Index & 7]),
           "Sources %lx owned: the occlusion of the %s window at %ld of source %lu is %08lx, expected %08lx\n", Owned, Index >> 4 ? "framed" : "plain",
           Steps[Index & 7], Index >> 3 & 1, Moved[Index >> 4][Index >> 3 & 1][Index & 7], ExpectedMoved[Index >> 4][Index >> 3 & 1][Index & 7]);
    }
}

/* The shared primary has no handle while any source of the adapter is owned exclusively */
static void CheckSharedPrimaries(const GPU *Gpu, const RECT *Monitors, ULONG Owned)
{
    D3DKMT_GETSHAREDPRIMARYHANDLE Primary[3];
    NTSTATUS Status[3];
    SCREEN Screen[2];
    ULONG Head;
    BOOL Kept;

    do
    {
        for (Head = 0; Head < 2; Head++)
        {
            if (Owned & (1 << Head))
                CreateScreen(&Screen[Head], Gpu, Head, Monitors[Head].right - Monitors[Head].left, Monitors[Head].bottom - Monitors[Head].top);
        }
        for (Head = 0; Head < 3; Head++)
        {
            Primary[Head].hAdapter = Gpu->Adapter;
            Primary[Head].VidPnSourceId = Head;
            Primary[Head].hSharedPrimary = 0x55;
            Status[Head] = D3DKMTGetSharedPrimaryHandle(&Primary[Head]);
        }
        Kept = StillOwned(Gpu, Owned);
        for (Head = 0; Head < 2; Head++)
        {
            if (Owned & (1 << Head))
                DestroyScreen(&Screen[Head]);
        }
        RepaintDesktop(Gpu);
    } while (!Kept);
    for (Head = 0; Head < 2; Head++)
    {
        ok(Status[Head] == STATUS_SUCCESS, "Sources %lx owned: the shared primary of source %lu returned %08lx\n", Owned, Head, Status[Head]);
        ok((Primary[Head].hSharedPrimary == 0) == (Owned != 0) && Primary[Head].hSharedPrimary != 0x55,
           "Sources %lx owned: the shared primary of source %lu is %x\n", Owned, Head, Primary[Head].hSharedPrimary);
    }
    ok(Status[2] == STATUS_INVALID_PARAMETER && Primary[2].hSharedPrimary == 0x55, "The shared primary of an unknown source returned %08lx and %x\n",
       Status[2], Primary[2].hSharedPrimary);
}

static void CheckUnlock(const GPU *Gpu, ULONG Source, NTSTATUS Expected, const char *When)
{
    D3DKMT_SHAREDPRIMARYUNLOCKNOTIFICATION Unlock = {Gpu->Luid, Source};
    NTSTATUS Status = D3DKMTSharedPrimaryUnLockNotification(&Unlock);

    ok(Status == Expected, "%s: unlocking the shared primary of source %lu returned %08lx\n", When, Source, Status);
}

static void test_occlusion(const GPU *Gpu)
{
    HWND Windows[OcclusionWindows] = {NULL, (HWND)(ULONG_PTR)0x12345678, GetDesktopWindow()}, HiddenParent, Cover;
    static const COLORREF Black = 0;
    RECT Monitors[2];
    DEVMODEW Mode;
    ULONG Head, Owned;

    Connect(Gpu, 0);
    Connect(Gpu, 1);
    WaitForDesktop(Gpu);
    for (Head = 0; Head < 2; Head++)
    {
        CheckUnlock(Gpu, Head, STATUS_INVALID_PARAMETER, "with two monitors");
        DestroyWindow(CoverMonitor(Gpu, Head, &Black, &Mode));
        SetRect(&Monitors[Head], Mode.dmPosition.x, Mode.dmPosition.y, Mode.dmPosition.x + Mode.dmPelsWidth, Mode.dmPosition.y + Mode.dmPelsHeight);
        Windows[FirstWindow + Head] = PlaceWindow(WS_POPUP | WS_VISIBLE, NULL, Monitors[Head].left + 300, Monitors[Head].top + 300);
    }
    CheckUnlock(Gpu, 2, STATUS_SUCCESS, "with two monitors");
    Windows[MinimizedWindow] = PlaceWindow(WS_OVERLAPPEDWINDOW | WS_VISIBLE | WS_MINIMIZE, NULL, 0, 0);
    Windows[HiddenWindow] = PlaceWindow(WS_POPUP, NULL, Monitors[0].left, Monitors[0].top);
    Windows[MessageWindow] = PlaceWindow(0, HWND_MESSAGE, 0, 0);
    Windows[FarWindow] = PlaceWindow(WS_POPUP | WS_VISIBLE, NULL, 20000, 20000);
    Windows[CoveredWindow] = PlaceWindow(WS_POPUP | WS_VISIBLE, NULL, Monitors[0].left + 20, Monitors[0].top + 20);
    Cover = PlaceWindow(WS_POPUP | WS_VISIBLE, NULL, Monitors[0].left + 20, Monitors[0].top + 20);
    Windows[MovedWindow] = PlaceWindow(WS_POPUP | WS_VISIBLE, NULL, Monitors[0].left, Monitors[0].top + 300);
    Windows[FramedWindow] = PlaceWindow(WS_OVERLAPPEDWINDOW | WS_VISIBLE, NULL, Monitors[0].left, Monitors[0].top + 300);
    Windows[ChildWindow] = PlaceWindow(WS_CHILD | WS_VISIBLE, Windows[SecondWindow], 0, 0);
    HiddenParent = PlaceWindow(WS_POPUP, NULL, Monitors[1].left + 50, Monitors[1].top + 50);
    Windows[HiddenChildWindow] = PlaceWindow(WS_CHILD | WS_VISIBLE, HiddenParent, 0, 0);
    for (Owned = 0; Owned < 4; Owned++)
    {
        CheckOcclusions(Gpu, Windows, Monitors, Owned);
        CheckSharedPrimaries(Gpu, Monitors, Owned);
    }
    for (Head = FirstWindow; Head < OcclusionWindows; Head++)
        DestroyWindow(Windows[Head]);
    DestroyWindow(HiddenParent);
    DestroyWindow(Cover);
}

static ULONG SettingsRate(const GPU *Gpu, ULONG Source)
{
    DEVMODEW Mode = {.dmSize = sizeof(Mode)};
    WCHAR Name[32];

    ok(FindOutput(Gpu, Source, Name) && EnumDisplaySettingsW(Name, ENUM_CURRENT_SETTINGS, &Mode), "Source %lu has no settings\n", Source);
    return Mode.dmDisplayFrequency;
}

static ULONG ConfiguredRate(const GPU *Gpu, ULONG Target)
{
    DISPLAYCONFIG_PATH_INFO Paths[16];
    DISPLAYCONFIG_MODE_INFO Modes[32];
    UINT32 PathCount = ARRAYSIZE(Paths), ModeCount = ARRAYSIZE(Modes), Index;
    LONG Error = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &PathCount, Paths, &ModeCount, Modes, NULL);

    ok(Error == ERROR_SUCCESS, "QueryDisplayConfig failed: %ld\n", Error);
    for (Index = 0; Error == ERROR_SUCCESS && Index < PathCount; Index++)
    {
        if (!memcmp(&Paths[Index].targetInfo.adapterId, &Gpu->Luid, sizeof(LUID)) && Paths[Index].targetInfo.id == Target &&
            Paths[Index].targetInfo.refreshRate.Denominator != 0)
        {
            return Paths[Index].targetInfo.refreshRate.Numerator / Paths[Index].targetInfo.refreshRate.Denominator;
        }
    }
    return 0;
}

static BOOL OffersRate(const GPU *Gpu, ULONG Source, ULONG Rate)
{
    DEVMODEW Mode = {.dmSize = sizeof(Mode)};
    BOOL Offered = FALSE;
    WCHAR Name[32];
    ULONG Index;

    if (!FindOutput(Gpu, Source, Name))
        return FALSE;
    for (Index = 0; !Offered && EnumDisplaySettingsW(Name, Index, &Mode); Index++)
        Offered = Mode.dmPelsWidth == 1024 && Mode.dmPelsHeight == 768 && Mode.dmDisplayFrequency == Rate;
    return Offered;
}

static void CheckRate(const GPU *Gpu, ULONG Rate, const char *When)
{
    ULONG Shown = GpuRead(Gpu, TESTGPU_HEAD(0, TESTGPU_HEAD_REFRESH)), Settings = SettingsRate(Gpu, 0), Configured = ConfiguredRate(Gpu, 0);

    ok(Shown == Rate * 1000, "%s: the monitor runs at %lu mHz, not at %lu Hz\n", When, Shown, Rate);
    ok(Settings == Rate, "%s: the settings say %lu Hz, not %lu\n", When, Settings, Rate);
    ok(Configured == Rate, "%s: the configuration says %lu Hz, not %lu\n", When, Configured, Rate);
}

/* The primary of a mode set names the refresh rate, and a rate the monitor does not have changes nothing */
static void test_rates(const GPU *Gpu)
{
    static const ULONG Rates[] = {144, 60, 75, 143, 100, 30, 1000};
    static const COLORREF Color = RGB(200, 0, 90);
    ULONG Index, Before, Rate, Expected;
    D3DKMT_HANDLE Primary;
    DEVMODEW Mode;
    SCREEN Screen;
    LONG64 First;
    NTSTATUS Status;
    CALLS Calls;
    HWND Window;
    MSG Message;

    Connect(Gpu, 0);
    Connect(Gpu, 1);
    WaitForDesktop(Gpu);
    if (!OffersRate(Gpu, 0, 144))
    {
        skip("the test GPU offers one refresh rate\n");
        return;
    }
    CheckRate(Gpu, 144, "a new monitor");
    for (Index = 0; Index < 2 * ARRAYSIZE(Rates); Index++)
    {
        Before = Index & 1 ? 144 : 60;
        Rate = Rates[Index / 2];
        Expected = Rate == 60 || Rate == 144 ? Rate : Before;
        if (!CreateScreenAt(&Screen, Gpu, 0, 1024, 768, Before))
            return;
        CheckRate(Gpu, Before, "a mode set");
        Primary = CreatePrimaryAt(&Screen.Client, 0, 1024, 768, Rate);
        Status = MakeResident(&Screen.Client, Primary);
        ok(Status == STATUS_SUCCESS, "Making the primary resident failed: %08lx\n", Status);
        First = GpuMark(Gpu);
        Status = SetMode(&Screen, Primary);
        ok(Status == STATUS_SUCCESS, "Setting %lu Hz at %lu Hz returned %08lx\n", Rate, Before, Status);
        trace("%lu Hz at %lu Hz\n", Rate, Before);
        CheckRate(Gpu, Expected, "another mode set");
        Calls = GpuCalls(Gpu, First);
        ok(CountCalls(&Calls, TestGpuCommitVidPn) == (Expected != Before), "Setting %lu Hz at %lu Hz commits %lu times\n", Rate, Before,
           CountCalls(&Calls, TestGpuCommitVidPn));
        CheckCalls(&Calls);
        FreeCalls(&Calls);
        Status = Flip(&Screen, 1, D3DDDI_FLIPINTERVAL_IMMEDIATE);
        ok(Status == STATUS_SUCCESS, "Flipping to a primary of %lu Hz at %lu Hz returned %08lx\n", Before, Expected, Status);
        CheckRate(Gpu, Expected, "a flip");
        ok(ReadHead(&Screen, TESTGPU_HEAD_WIDTH) == 1024 && ReadHead(&Screen, TESTGPU_HEAD_HEIGHT) == 768, "The size changed to %lux%lu\n",
           ReadHead(&Screen, TESTGPU_HEAD_WIDTH), ReadHead(&Screen, TESTGPU_HEAD_HEIGHT));
        DestroyMemory(&Screen.Client, Primary);
        DestroyScreen(&Screen);
        Window = CoverMonitor(Gpu, 0, &Color, &Mode);
        FillWindow(Window, &Color);
        while (GpuRead(Gpu, TESTGPU_HEAD(0, TESTGPU_HEAD_REFRESH)) != 144000 ||
               !(GpuRead(Gpu, TESTGPU_HEAD(0, TESTGPU_HEAD_CONTROL)) & TESTGPU_CONTROL_VISIBLE))
        {
            while (PeekMessageW(&Message, NULL, 0, 0, PM_REMOVE))
                DispatchMessageW(&Message);
            RedrawWindow(Window, NULL, NULL, RDW_INVALIDATE);
            SwitchToThread();
        }
        CheckRate(Gpu, 144, "the desktop's return");
        DestroyWindow(Window);
    }
}

static BOOL IsOurs(const GPU *Gpu, const LUID *Adapter)
{
    return !memcmp(Adapter, &Gpu->Luid, sizeof(LUID));
}

static ULONG QueryHeads(const GPU *Gpu, DISPLAYCONFIG_PATH_INFO *Heads, DISPLAYCONFIG_MODE_INFO *Sources, DISPLAYCONFIG_MODE_INFO *Targets)
{
    DISPLAYCONFIG_PATH_INFO Paths[16];
    DISPLAYCONFIG_MODE_INFO Modes[32];
    UINT32 PathCount = ARRAYSIZE(Paths), ModeCount = ARRAYSIZE(Modes), Index;
    LONG Error = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &PathCount, Paths, &ModeCount, Modes, NULL);
    ULONG Head, Count = 0;

    ok(Error == ERROR_SUCCESS, "QueryDisplayConfig failed: %ld\n", Error);
    ZeroMemory(Heads, 2 * sizeof(*Heads));
    for (Index = 0; Error == ERROR_SUCCESS && Index < PathCount; Index++)
    {
        Head = Paths[Index].targetInfo.id;
        if (!IsOurs(Gpu, &Paths[Index].targetInfo.adapterId) || Head > 1)
            continue;
        Count++;
        Heads[Head] = Paths[Index];
        Sources[Head] = Modes[Paths[Index].sourceInfo.modeInfoIdx];
        Targets[Head] = Modes[Paths[Index].targetInfo.modeInfoIdx];
    }
    return Count;
}

static ULONG HeadRefresh(const GPU *Gpu, ULONG Head)
{
    return GpuRead(Gpu, TESTGPU_HEAD(Head, TESTGPU_HEAD_REFRESH));
}

static void CheckLayout(const GPU *Gpu, BOOL Cloned, const char *When)
{
    DISPLAYCONFIG_MODE_INFO Sources[2], Targets[2];
    DISPLAYCONFIG_PATH_INFO Heads[2];
    ULONG Count = QueryHeads(Gpu, Heads, Sources, Targets), Head;
    WCHAR Name[32];

    ok(Count == 2, "%s: %lu paths are active\n", When, Count);
    if (Count != 2)
        return;
    ok((Heads[0].sourceInfo.id == Heads[1].sourceInfo.id) == Cloned, "%s: the monitors show sources %u and %u\n", When,
       Heads[0].sourceInfo.id, Heads[1].sourceInfo.id);
    ok((Heads[0].sourceInfo.modeInfoIdx == Heads[1].sourceInfo.modeInfoIdx) == Cloned, "%s: the source modes are %u and %u\n", When,
       Heads[0].sourceInfo.modeInfoIdx, Heads[1].sourceInfo.modeInfoIdx);
    ok(FindOutput(Gpu, 0, Name), "%s: source 0 has no display\n", When);
    ok(FindOutput(Gpu, 1, Name) == !Cloned, "%s: source 1 has %s display\n", When, Cloned ? "a" : "no");
    for (Head = 0; Head < 2; Head++)
    {
        const DISPLAYCONFIG_VIDEO_SIGNAL_INFO *Signal = &Targets[Head].targetMode.targetVideoSignalInfo;
        ULONG Rate = Head ? 60 : 144;

        ok(HeadRefresh(Gpu, Head) == Rate * 1000, "%s: monitor %lu runs at %lu mHz\n", When, Head, HeadRefresh(Gpu, Head));
        ok(Heads[Head].targetInfo.refreshRate.Numerator == Rate * Heads[Head].targetInfo.refreshRate.Denominator, "%s: monitor %lu is at %u/%u Hz\n",
           When, Head, Heads[Head].targetInfo.refreshRate.Numerator, Heads[Head].targetInfo.refreshRate.Denominator);
        ok(Signal->vSyncFreq.Numerator == Rate * Signal->vSyncFreq.Denominator, "%s: the mode of monitor %lu has %u/%u Hz\n", When, Head,
           Signal->vSyncFreq.Numerator, Signal->vSyncFreq.Denominator);
        ok(Signal->activeSize.cx == GpuRead(Gpu, TESTGPU_HEAD(Head, TESTGPU_HEAD_WIDTH)) &&
           Signal->activeSize.cy == GpuRead(Gpu, TESTGPU_HEAD(Head, TESTGPU_HEAD_HEIGHT)), "%s: the mode of monitor %lu is %ux%u\n", When, Head,
           Signal->activeSize.cx, Signal->activeSize.cy);
    }
}

/* The monitors of a clone share a source, and in a query that knows virtual modes each still has a source mode of its own */
static void CheckQueries(const GPU *Gpu, BOOL Cloned, const char *When)
{
    DISPLAYCONFIG_TOPOLOGY_ID Topology = DISPLAYCONFIG_TOPOLOGY_FORCE_UINT32;
    DISPLAYCONFIG_PATH_INFO Paths[16], *Heads[2] = {NULL, NULL};
    DISPLAYCONFIG_MODE_INFO Modes[48];
    UINT32 PathCount = ARRAYSIZE(Paths), ModeCount = ARRAYSIZE(Modes), Index;
    LONG Error = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS | QDC_VIRTUAL_MODE_AWARE, &PathCount, Paths, &ModeCount, Modes, NULL);

    ok(Error == ERROR_SUCCESS, "%s: the query for virtual modes failed: %ld\n", When, Error);
    for (Index = 0; Error == ERROR_SUCCESS && Index < PathCount; Index++)
    {
        if (IsOurs(Gpu, &Paths[Index].targetInfo.adapterId) && Paths[Index].targetInfo.id < 2)
            Heads[Paths[Index].targetInfo.id] = &Paths[Index];
    }
    ok(Heads[0] && Heads[1], "%s: the query for virtual modes lacks a monitor\n", When);
    if (Heads[0] && Heads[1])
    {
        ok((Heads[0]->sourceInfo.id == Heads[1]->sourceInfo.id) == Cloned, "%s: the paths have sources %u and %u\n", When,
           Heads[0]->sourceInfo.id, Heads[1]->sourceInfo.id);
        ok(Heads[0]->sourceInfo.sourceModeInfoIdx != Heads[1]->sourceInfo.sourceModeInfoIdx, "%s: both paths have source mode %u\n", When,
           Heads[0]->sourceInfo.sourceModeInfoIdx);
        for (Index = 0; Index < 2; Index++)
            ok(Heads[Index]->sourceInfo.cloneGroupId == DISPLAYCONFIG_PATH_CLONE_GROUP_INVALID, "%s: path %u is in clone group %u\n", When, Index,
               Heads[Index]->sourceInfo.cloneGroupId);
    }
    do
    {
        PathCount = ARRAYSIZE(Paths);
        ModeCount = ARRAYSIZE(Modes);
        Error = QueryDisplayConfig(QDC_DATABASE_CURRENT, &PathCount, Paths, &ModeCount, Modes, &Topology);
    } while (Error == ERROR_GEN_FAILURE);
    ok(Error == ERROR_SUCCESS, "%s: the database query failed: %ld\n", When, Error);
    ok(Topology == (Cloned ? DISPLAYCONFIG_TOPOLOGY_CLONE : DISPLAYCONFIG_TOPOLOGY_EXTEND), "%s: the topology is %x\n", When, Topology);
}

typedef enum _CLONE_WAY { SuppliedClone, SuppliedCloneWithChanges, CloneTopology, CloneWays } CLONE_WAY;

static LONG SetClone(const GPU *Gpu, CLONE_WAY Way)
{
    DISPLAYCONFIG_MODE_INFO Sources[2], Targets[2], Modes[3];
    DISPLAYCONFIG_PATH_INFO Heads[2];
    ULONG Head;

    if (Way == CloneTopology)
        return SetDisplayConfig(0, NULL, 0, NULL, SDC_APPLY | SDC_TOPOLOGY_CLONE);
    if (QueryHeads(Gpu, Heads, Sources, Targets) != 2)
        return ERROR_GEN_FAILURE;
    for (Head = 0; Head < 2; Head++)
    {
        Heads[Head].sourceInfo.id = Heads[0].sourceInfo.id;
        Heads[Head].sourceInfo.modeInfoIdx = 2;
        Heads[Head].targetInfo.modeInfoIdx = Head;
        Modes[Head] = Targets[Head];
    }
    Modes[2] = Sources[0];
    Modes[2].sourceMode.position.x = Modes[2].sourceMode.position.y = 0;
    return SetDisplayConfig(2, Heads, 3, Modes, SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_SAVE_TO_DATABASE |
                                                (Way == SuppliedCloneWithChanges ? SDC_ALLOW_CHANGES : 0));
}

static void PumpMessages(void)
{
    MSG Message;

    while (PeekMessageW(&Message, NULL, 0, 0, PM_REMOVE))
        DispatchMessageW(&Message);
}

/* Windows 11 refuses to change the layout while it still handles the arrival of a monitor */
static LONG WaitForClone(const GPU *Gpu, CLONE_WAY Way)
{
    LONG Error;

    while ((Error = SetClone(Gpu, Way)) == ERROR_GEN_FAILURE)
    {
        PumpMessages();
        SwitchToThread();
    }
    return Error;
}

static LONG WaitForExtend(void)
{
    LONG Error;

    while ((Error = SetDisplayConfig(0, NULL, 0, NULL, SDC_APPLY | SDC_TOPOLOGY_EXTEND)) == ERROR_GEN_FAILURE)
    {
        PumpMessages();
        SwitchToThread();
    }
    return Error;
}

static void CheckClonedGame(const GPU *Gpu, const char *When)
{
    ULONG Index, Buffer, Control;
    NTSTATUS Status;
    LONG64 First;
    SCREEN Screen;

    if (!CreateScreenAt(&Screen, Gpu, 0, 1024, 768, 144))
        return;
    Control = GpuRead(Gpu, TESTGPU_HEAD(1, TESTGPU_HEAD_CONTROL));
    ok(Control & TESTGPU_CONTROL_VISIBLE, "%s: the second monitor is dark\n", When);
    GpuWrite(Gpu, TESTGPU_HEAD(1, TESTGPU_HEAD_CONTROL), Control | TESTGPU_CONTROL_MANUAL);
    CheckRate(Gpu, 144, When);
    ok(HeadRefresh(Gpu, 1) == 60000, "%s: the second monitor runs at %lu mHz\n", When, HeadRefresh(Gpu, 1));
    for (Index = 1; Index <= 12; Index++)
    {
        Buffer = Index % BUFFERS;
        First = GpuMark(Gpu);
        Status = Flip(&Screen, Buffer, D3DDDI_FLIPINTERVAL_ONE);
        ok(Status == STATUS_SUCCESS, "%s: flip %lu returned %08lx\n", When, Index, Status);
        WaitForFlips(&Screen, First, 1);
        GpuWrite(Gpu, TESTGPU_HEAD(1, TESTGPU_HEAD_STEP), 1);
        ok(GpuRead(Gpu, TESTGPU_HEAD(1, TESTGPU_HEAD_CRC)) == Screen.Picture[Buffer], "%s: the second monitor does not show flip %lu\n", When, Index);
        CheckPicture(&Screen, (Index - 1) % BUFFERS, "a refresh of the second monitor");
        Step(&Screen);
        CheckPicture(&Screen, Buffer, "a refresh of the first monitor");
    }
    GpuWrite(Gpu, TESTGPU_HEAD(1, TESTGPU_HEAD_CONTROL), GpuRead(Gpu, TESTGPU_HEAD(1, TESTGPU_HEAD_CONTROL)) & ~TESTGPU_CONTROL_MANUAL);
    DestroyScreen(&Screen);
}

/* What a window paints while the layout changes can be lost, so it paints until both monitors show it */
static BOOL WaitForClonedColor(const GPU *Gpu, HWND Window, const COLORREF *Color)
{
    ULONG Pixel = GetRValue(*Color) << 16 | GetGValue(*Color) << 8 | GetBValue(*Color);
    ULONG Opaque = PictureOf(0xFF000000 | Pixel, 1024, 768), Clear = PictureOf(Pixel, 1024, 768);
    ULONG Head, Crc, Showing, Failures = 0;

    FillWindow(Window, Color);
    do
    {
        PumpMessages();
        RedrawWindow(Window, NULL, NULL, RDW_INVALIDATE);
        if (DwmFlush() == DWM_E_COMPOSITIONDISABLED && ++Failures == 3)
            return FALSE;
        for (Head = Showing = 0; Head < 2; Head++)
        {
            Crc = GpuRead(Gpu, TESTGPU_HEAD(Head, TESTGPU_HEAD_CRC));
            Showing += Crc == Opaque || Crc == Clear;
        }
    } while (Showing != 2);
    return TRUE;
}

static void WaitForHeads(const GPU *Gpu, ULONG Count)
{
    DISPLAYCONFIG_MODE_INFO Sources[2], Targets[2];
    DISPLAYCONFIG_PATH_INFO Heads[2];

    while (QueryHeads(Gpu, Heads, Sources, Targets) != Count)
    {
        PumpMessages();
        SwitchToThread();
    }
}

static void CheckReplug(const GPU *Gpu)
{
    DISPLAYCONFIG_MODE_INFO Sources[2], Targets[2];
    DISPLAYCONFIG_PATH_INFO Heads[2];
    ULONG Head, Other;
    WCHAR Name[32];

    for (Head = 0; Head < 2; Head++)
    {
        Other = Head ^ 1;
        GpuWrite(Gpu, TESTGPU_HEAD(Head, TESTGPU_HEAD_CONNECTED), 0);
        WaitForHeads(Gpu, 1);
        WaitForPicture(Gpu, Other);
        ok(QueryHeads(Gpu, Heads, Sources, Targets) == 1 && Heads[Other].targetInfo.id == Other, "Monitor %lu is not left alone\n", Other);
        ok(HeadRefresh(Gpu, Other) == (Other ? 60000 : 144000), "Alone, monitor %lu runs at %lu mHz\n", Other, HeadRefresh(Gpu, Other));
        ok(FindOutput(Gpu, Heads[Other].sourceInfo.id, Name), "Monitor %lu has no display\n", Other);
        GpuWrite(Gpu, TESTGPU_HEAD(Head, TESTGPU_HEAD_CONNECTED), 1);
        WaitForHeads(Gpu, 2);
        WaitForDesktop(Gpu);
        CheckLayout(Gpu, TRUE, Head ? "the second monitor's return" : "the first monitor's return");
    }
}

#define EDID_BLOCK 128

static void Seal(UCHAR *Block, ULONG Length)
{
    UCHAR Sum = 0;
    ULONG Index;

    for (Index = 0; Index + 1 < Length; Index++)
        Sum += Block[Index];
    Block[Length - 1] = (UCHAR)-Sum;
}

static void AddDetail(UCHAR *Timing, ULONG Width, ULONG Height, ULONG Rate)
{
    ULONG Clock = (Width + 160) * (Height + 41) * Rate / 10000;

    Timing[0] = (UCHAR)Clock;
    Timing[1] = (UCHAR)(Clock >> 8);
    Timing[2] = (UCHAR)Width;
    Timing[3] = 160;
    Timing[4] = (UCHAR)(Width >> 8 << 4);
    Timing[5] = (UCHAR)Height;
    Timing[6] = 41;
    Timing[7] = (UCHAR)(Height >> 8 << 4);
    Timing[8] = 48;
    Timing[9] = 32;
    Timing[10] = 0x35;
    Timing[12] = 0x90;
    Timing[13] = 0x2C;
    Timing[14] = 0x11;
    Timing[17] = 0x1A;
}

static void AddLimits(UCHAR *Descriptor, UCHAR MinRate, UCHAR MaxRate, UCHAR MinLine, UCHAR MaxLine, UCHAR MaxClock)
{
    const UCHAR Limits[18] = {0, 0, 0, 0xFD, 0, MinRate, MaxRate, MinLine, MaxLine, MaxClock, 0, 0x0A, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20};

    memcpy(Descriptor, Limits, sizeof(Limits));
}

typedef enum _MONITOR
{
    OneTiming,
    TwoTimings,
    CloseTiming,
    EstablishedTimings,
    EstablishedFastTiming,
    StandardTiming,
    StandardDescriptor,
    OtherDescriptors,
    Limits,
    NarrowLimits,
    LowClock,
    HighLines,
    CtaExtension,
    DisplayIdExtension,
    Recommended,
    RecommendedEstablished,
    RecommendedBeyondLimits,
    RecommendedFaster,
    Monitors
} MONITOR;

static const struct
{
    const char *Name;
    ULONG Refresh;
    const char *Listed;
} MonitorTests[Monitors] =
{
    {
        "one detailed timing", 60000,
        "1024x768,60,59"
    },
    {
        "two detailed timings", 60000,
        "1024x768,60,59"
    },
    {
        "a timing 0.3 % away from a mode", 60000,
        "1024x768,60,59 1366x768,100"
    },
    {
        "established timings", 60000,
        "1024x768,60,50,59,61 800x600,60,50,56,62 640x480,60,50,59,62 1280x720,60,59,50 1280x1024,60 1366x768,60 "
        "1600x900,60 1600x1200,60 1920x1080,60 1000x1100,60 1000x700,59,60 1000x701,59,60 1000x702,60,59 1000x703,60 "
        "1000x704,60,59 1000x705,60 1000x706,24,23"
    },
    {
        "an established 75 Hz timing", 60000,
        "1024x768,60,50,59,61 800x600,60,50,56,62,75 640x480,60,50,59,62 1000x1100,60 1000x700,59,60 1000x701,59,60 "
        "1000x702,60,59 1000x703,60 1000x704,60,59 1000x705,60 1000x706,24,23"
    },
    {
        "a standard timing", 60000,
        "1024x768,60,50,59,61,62,75 800x600,60,50,56,62,75 640x480,60,50,59,62 1280x720,60,59,50 1280x1024,60,75 "
        "1152x864,75 1000x1100,60 1000x700,59,60 1000x701,59,60 1000x702,60,59 1000x703,60 1000x704,60,59 1000x705,60 "
        "1000x706,24,23"
    },
    {
        "a descriptor of standard timings", 60000,
        "1024x768,60,50,59,61 800x600,60,50,56,62 640x480,60,50,59,62 1280x720,60,59,50 1280x1024,60 1366x768,60 "
        "1600x900,60 1000x1100,60 1000x700,59,60 1000x701,59,60 1000x702,60,59 1000x703,60 1000x704,60,59 1000x705,60 "
        "1000x706,24,23"
    },
    {
        "established timings III and a CVT code", 60000,
        "1024x768,60,59"
    },
    {
        "limits", 144000,
        "1024x768,60,50,59,61,62,75,100,144 800x600,60,50,56,62,75 640x480,60,62,120 1280x720,60,59,50 1280x1024,60 "
        "1366x768,60 1000x1100,60 1000x700,59,60 1000x701,59,60 1000x702,60,59 1000x703,60 1000x704,60,59 1000x705,60"
    },
    {
        "narrow limits", 60000,
        "1024x768,60,59,61 800x600,60,62 640x480,60,62 1000x1100,60 1000x700,59,60 1000x701,59,60 1000x702,60,59 "
        "1000x703,60 1000x704,60,59 1000x705,60"
    },
    {
        "a low clock limit", 60000,
        "800x600,60,50,56,62 640x480,60,62"
    },
    {
        "a high line rate limit", 60000,
        "1024x768,60,61 800x600,60,62 640x480,60,62 1000x1100,60 1000x702,60 1000x703,60 1000x704,60 1000x705,60"
    },
    {
        "a CTA extension", 60000,
        "1024x768,60,59"
    },
    {
        "a DisplayID extension", 60000,
        "1024x768,60,59"
    },
    {
        "a recommended mode", 60000,
        "1024x768,60,59 1366x768,60"
    },
    {
        "a recommended mode and established timings", 60000,
        "1024x768,60,50,59,61 800x600,60,50,56,62 640x480,60,50,59,62 1366x768,60 1000x1100,60 1000x700,59,60 "
        "1000x701,59,60 1000x702,60,59 1000x703,60 1000x704,60,59 1000x705,60 1000x706,24,23"
    },
    {
        "a recommended mode beyond the limits", 60000,
        "1024x768,60,50,59,61 800x600,60,50,56,62 640x480,60,62 1366x768,100 1000x1100,60 1000x700,59,60 1000x701,59,60 "
        "1000x702,60,59 1000x703,60 1000x704,60,59 1000x705,60"
    },
    {
        "a recommended faster rate", 60000,
        "1366x768,60,100"
    },
};

static ULONG BuildDescriptor(MONITOR Monitor, UCHAR *Edid)
{
    static const UCHAR Header[] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x30, 0x4E, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                   0x01, 0x24, 0x01, 0x03, 0x80, 0x28, 0x1E, 0x78, 0x0A, 0xEE, 0x91, 0xA3, 0x54, 0x4C, 0x99, 0x26,
                                   0x0F, 0x50, 0x54};
    static const UCHAR TypeOne[] = {0x70, 0x12, 121, 0, 0, 0x03, 0, 20, 0x34, 0x3C, 0x00, 0x04, 0x7F, 0x07, 0x9F, 0x00, 0x2F, 0x00,
                                    0x1F, 0x00, 0xAF, 0x04, 0x22, 0x00, 0x02, 0x00, 0x05, 0x00};
    static const UCHAR StandardTimings[18] = {0, 0, 0, 0xFA, 0, 0xA9, 0xC0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0x0A};
    static const UCHAR Established[18] = {0, 0, 0, 0xF7, 0, 0x0A, 0, 0x03};
    static const UCHAR Cvt[18] = {0, 0, 0, 0xF8, 0, 1, 0xBF, 0x18, 0x28};
    ULONG Index, Length = EDID_BLOCK;

    ZeroMemory(Edid, TESTGPU_DESCRIPTOR_SIZE);
    memcpy(Edid, Header, sizeof(Header));
    Edid[10] = Edid[12] = (UCHAR)(Monitor + 100);
    memset(Edid + 38, 1, 16);
    AddDetail(Edid + 54, 1024, 768, 60);
    for (Index = 72; Index < 126; Index += 18)
        Edid[Index + 3] = 0x10;
    switch (Monitor)
    {
        case TwoTimings:
            AddDetail(Edid + 72, 1366, 768, 100);
            break;
        case CloseTiming:
            AddDetail(Edid + 72, 1366, 768, 100);
            /* 99.794 Hz, the driver offers 99.5 Hz */
            Edid[72] = (UCHAR)12320;
            Edid[73] = (UCHAR)(12320 >> 8);
            break;
        case EstablishedTimings:
            AddDetail(Edid + 54, 1920, 1080, 60);
        case RecommendedEstablished:
            Edid[35] = 0x21;
            Edid[36] = 0x08;
            break;
        case EstablishedFastTiming:
            Edid[36] = 0x40;
            break;
        case StandardTiming:
            Edid[38] = 0x81;
            Edid[39] = 0x8F;
            break;
        case StandardDescriptor:
            memcpy(Edid + 72, StandardTimings, sizeof(StandardTimings));
            break;
        case OtherDescriptors:
            Edid[19] = 4;
            memcpy(Edid + 72, Established, sizeof(Established));
            memcpy(Edid + 90, Cvt, sizeof(Cvt));
            break;
        case Limits:
            AddDetail(Edid + 72, 1366, 768, 60);
            AddDetail(Edid + 90, 1024, 768, 144);
            AddLimits(Edid + 108, 50, 150, 30, 160, 30);
            break;
        case NarrowLimits:
            AddDetail(Edid + 72, 1024, 768, 144);
            AddLimits(Edid + 90, 58, 100, 30, 33, 30);
            break;
        case LowClock:
            AddDetail(Edid + 54, 640, 480, 60);
            AddDetail(Edid + 72, 1366, 768, 60);
            AddLimits(Edid + 90, 50, 150, 30, 160, 3);
            break;
        case RecommendedFaster:
            AddDetail(Edid + 54, 1366, 768, 60);
            break;
        case RecommendedBeyondLimits:
            AddLimits(Edid + 72, 50, 75, 30, 80, 30);
            break;
        case HighLines:
            AddDetail(Edid + 72, 800, 600, 56);
            AddLimits(Edid + 90, 50, 150, 60, 160, 30);
            break;
        case CtaExtension:
            Edid[128] = 0x02;
            Edid[129] = 0x03;
            Edid[130] = 0x07;
            Edid[132] = 0x42;
            Edid[133] = 19;
            Edid[134] = 16;
            AddDetail(Edid + 135, 1024, 768, 144);
            Length += EDID_BLOCK;
            break;
        case DisplayIdExtension:
            memcpy(Edid + 128, TypeOne, sizeof(TypeOne));
            Seal(Edid + 129, 126);
            Length += EDID_BLOCK;
            break;
        default:
            break;
    }
    Edid[126] = (UCHAR)(Length / EDID_BLOCK - 1);
    for (Index = 0; Index < Length; Index += EDID_BLOCK)
        Seal(Edid + Index, EDID_BLOCK);
    return Length;
}

static void ReplaceMonitor(const GPU *Gpu, MONITOR Monitor)
{
    ULONG64 Buffer[(FIELD_OFFSET(TESTGPU_ESCAPE, Records) + TESTGPU_DESCRIPTOR_SIZE) / sizeof(ULONG64) + 1] = {0};
    TESTGPU_ESCAPE *Escape = (TESTGPU_ESCAPE *)Buffer;
    NTSTATUS Status;

    GpuWrite(Gpu, TESTGPU_HEAD(1, TESTGPU_HEAD_CONNECTED), 0);
    WaitForHeads(Gpu, 1);
    Escape->Operation = TESTGPU_ESCAPE_DESCRIPTOR;
    Escape->Offset = 1;
    Escape->Count = BuildDescriptor(Monitor, (UCHAR *)Escape->Records);
    Escape->Value = Monitor >= RecommendedBeyondLimits ? 995 : Monitor >= Recommended ? 600 : 0;
    Status = GpuEscape(Gpu->Adapter, Escape, sizeof(Buffer));
    ok(Status == STATUS_SUCCESS, "%s: the driver refused the descriptor: %08lx\n", MonitorTests[Monitor].Name, Status);
    GpuWrite(Gpu, TESTGPU_HEAD(1, TESTGPU_HEAD_CONNECTED), 1);
    WaitForHeads(Gpu, 2);
    WaitForDesktop(Gpu);
}

typedef enum _LINK
{
    PlainLink,
    WideColorLink,
    HdrLink,
    AmdLink,
    HdmiVrrLink,
    AdaptiveSyncLink,
    EveryLink,
    Links
} LINK;

static const char *const LinkNames[Links] =
{
    "a plain monitor", "BT.2020 colors", "BT.2020 colors and PQ", "a FreeSync range", "an HDMI VRR range", "an Adaptive-Sync range", "all of them"
};

static ULONG BuildLinkDescriptor(LINK Link, UCHAR *Edid)
{
    static const UCHAR Colors[] = {0xE3, 0x05, 0xC0, 0x00}, Pq[] = {0xE6, 0x06, 0x05, 0x01, 0x8A, 0x60, 0x10};
    static const UCHAR FreeSync[] = {0x68, 0x1A, 0x00, 0x00, 0x01, 0x01, 48, 144, 0x00};
    static const UCHAR HdmiVrr[] = {0x6A, 0xD8, 0x5D, 0xC4, 0x01, 0x78, 0x80, 0x00, 0x00, 48, 144};
    static const UCHAR AdaptiveSync[] = {0x70, 0x20, 9, 0, 0, 0x2B, 0x00, 6, 0x05, 0, 48, 143, 0, 0};
    ULONG Length = EDID_BLOCK, Used = 4, Index;

    BuildDescriptor(Limits, Edid);
    Edid[10] = Edid[12] = (UCHAR)(Link + 150);
    if (Link != PlainLink && Link != AdaptiveSyncLink)
    {
        Edid[128] = 0x02;
        Edid[129] = 0x03;
        if (Link == WideColorLink || Link == HdrLink || Link == EveryLink)
        {
            memcpy(Edid + 128 + Used, Colors, sizeof(Colors));
            Used += sizeof(Colors);
        }
        if (Link == HdrLink || Link == EveryLink)
        {
            memcpy(Edid + 128 + Used, Pq, sizeof(Pq));
            Used += sizeof(Pq);
        }
        if (Link == AmdLink || Link == EveryLink)
        {
            memcpy(Edid + 128 + Used, FreeSync, sizeof(FreeSync));
            Used += sizeof(FreeSync);
        }
        if (Link == HdmiVrrLink || Link == EveryLink)
        {
            memcpy(Edid + 128 + Used, HdmiVrr, sizeof(HdmiVrr));
            Used += sizeof(HdmiVrr);
        }
        Edid[130] = (UCHAR)Used;
        Length += EDID_BLOCK;
    }
    if (Link == AdaptiveSyncLink || Link == EveryLink)
    {
        memcpy(Edid + Length, AdaptiveSync, sizeof(AdaptiveSync));
        Seal(Edid + Length + 1, 5 + 9);
        Length += EDID_BLOCK;
    }
    Edid[126] = (UCHAR)(Length / EDID_BLOCK - 1);
    for (Index = 0; Index < Length; Index += EDID_BLOCK)
        Seal(Edid + Index, EDID_BLOCK);
    return Length;
}

/* EDID 1.3, used without a color depth, does not tell one; HdmiDepths are the flags of the HDMI vendor block */
void ShowColorMonitor(const GPU *Gpu, BOOL WideColors, BOOL Pq, ULONG Bits, UCHAR HdmiDepths)
{
    const UCHAR Hdmi[] = {0x67, 0x03, 0x0C, 0x00, 0x10, 0x00, HdmiDepths, 0x3C};
    ULONG64 Buffer[(FIELD_OFFSET(TESTGPU_ESCAPE, Records) + TESTGPU_DESCRIPTOR_SIZE) / sizeof(ULONG64) + 1] = {0};
    TESTGPU_ESCAPE *Escape = (TESTGPU_ESCAPE *)Buffer;
    UCHAR *Edid = (UCHAR *)Escape->Records;

    GpuWrite(Gpu, TESTGPU_HEAD(1, TESTGPU_HEAD_CONNECTED), 0);
    WaitForHeads(Gpu, 1);
    WaitForPicture(Gpu, 0);
    Escape->Operation = TESTGPU_ESCAPE_DESCRIPTOR;
    Escape->Offset = 1;
    Escape->Count = BuildLinkDescriptor(Pq ? HdrLink : WideColors ? WideColorLink : PlainLink, Edid);
    if (Bits)
    {
        Edid[10] = Edid[12] = (UCHAR)(Edid[10] + Bits);
        Edid[19] = 4;
        Edid[20] = (UCHAR)(0x80 | (Bits - 4) / 2 << 4 | 5);
        Seal(Edid, EDID_BLOCK);
    }
    if (HdmiDepths)
    {
        memcpy(Edid + EDID_BLOCK + Edid[EDID_BLOCK + 2], Hdmi, sizeof(Hdmi));
        Edid[EDID_BLOCK + 2] += sizeof(Hdmi);
        Seal(Edid + EDID_BLOCK, EDID_BLOCK);
    }
    ok(GpuEscape(Gpu->Adapter, Escape, sizeof(Buffer)) == STATUS_SUCCESS, "The driver refused the descriptor\n");
    GpuWrite(Gpu, TESTGPU_HEAD(1, TESTGPU_HEAD_CONNECTED), 1);
    WaitForHeads(Gpu, 2);
    WaitForDesktop(Gpu);
}

/* The driver, not the system, knows what a monitor and its link can do: it is asked once for each monitor, with nothing filled in */
static void CheckLinkCalls(const GPU *Gpu, LONG64 First, ULONG Head, const char *When)
{
    ULONG Index, Asked = MAXDWORD, Recommended = MAXDWORD, Committed = MAXDWORD, Count = 0;
    const TESTGPU_TRACE_RECORD *Record;
    CALLS Calls = GpuCalls(Gpu, First);

    for (Index = 0; Index < Calls.Count; Index++)
    {
        Record = &Calls.Records[Index];
        if (Record->Ddi == TestGpuUpdateMonitorLinkInfo)
        {
            ok(Record->Arguments[0] == Head, "%s: the driver is asked about monitor %I64u\n", When, Record->Arguments[0]);
            ok(Record->Arguments[1] == 0 && Record->Arguments[2] == 0 && Record->Arguments[3] == 0,
               "%s: the driver gets hints %I64x, capabilities %I64x, dithering %I64x\n", When, Record->Arguments[1], Record->Arguments[2],
               Record->Arguments[3]);
            ok(Record->Irql == 0, "%s: the driver is asked at IRQL %lu\n", When, Record->Irql);
            Asked = Index;
            Count++;
        }
        else if (Record->Ddi == TestGpuRecommendMonitorModes && Record->Arguments[0] == Head && Recommended == MAXDWORD)
            Recommended = Index;
        else if (Record->Ddi == TestGpuCommitVidPn && Committed == MAXDWORD)
            Committed = Index;
    }
    ok(Count == 1, "%s: the driver is asked %lu times\n", When, Count);
    ok(Count != 1 || (Recommended < Asked && Asked < Committed), "%s: modes at call %lu, link at %lu, commit at %lu\n", When, Recommended, Asked,
       Committed);
    FreeCalls(&Calls);
}

static void test_link(const GPU *Gpu)
{
    ULONG64 Buffer[(FIELD_OFFSET(TESTGPU_ESCAPE, Records) + TESTGPU_DESCRIPTOR_SIZE) / sizeof(ULONG64) + 1];
    TESTGPU_ESCAPE *Escape = (TESTGPU_ESCAPE *)Buffer;
    LONG64 First = GpuMark(Gpu);
    LINK Link;

    Connect(Gpu, 0);
    WaitForHeads(Gpu, 1);
    WaitForPicture(Gpu, 0);
    CheckLinkCalls(Gpu, First, 0, "the first monitor");
    First = GpuMark(Gpu);
    Connect(Gpu, 1);
    WaitForHeads(Gpu, 2);
    WaitForDesktop(Gpu);
    CheckLinkCalls(Gpu, First, 1, "the second monitor");
    for (Link = 0; Link < Links; Link++)
    {
        GpuWrite(Gpu, TESTGPU_HEAD(1, TESTGPU_HEAD_CONNECTED), 0);
        WaitForHeads(Gpu, 1);
        WaitForPicture(Gpu, 0);
        First = GpuMark(Gpu);
        ZeroMemory(Buffer, sizeof(Buffer));
        Escape->Operation = TESTGPU_ESCAPE_DESCRIPTOR;
        Escape->Offset = 1;
        Escape->Count = BuildLinkDescriptor(Link, (UCHAR *)Escape->Records);
        ok(GpuEscape(Gpu->Adapter, Escape, sizeof(Buffer)) == STATUS_SUCCESS, "%s: the driver refused the descriptor\n", LinkNames[Link]);
        GpuWrite(Gpu, TESTGPU_HEAD(1, TESTGPU_HEAD_CONNECTED), 1);
        WaitForHeads(Gpu, 2);
        WaitForDesktop(Gpu);
        CheckLinkCalls(Gpu, First, 1, LinkNames[Link]);
    }
}

START_TEST(link)
{
    GPU Gpu;

    if (!OpenHead(&Gpu))
        return;
    test_link(&Gpu);
    GpuClose(&Gpu);
}

typedef struct _MODE_TEXT
{
    char Text[2000];
    ULONG Length, Width, Height;
} MODE_TEXT;

static void AddMode(MODE_TEXT *Modes, ULONG Width, ULONG Height, double Rate)
{
    if (Modes->Length > sizeof(Modes->Text) - 40)
        return;
    if (Width != Modes->Width || Height != Modes->Height)
        Modes->Length += sprintf(Modes->Text + Modes->Length, "%s%lux%lu", Modes->Length ? " " : "", Width, Height);
    Modes->Width = Width;
    Modes->Height = Height;
    Modes->Length += sprintf(Modes->Text + Modes->Length, ",%g", (ULONG)(Rate * 100 + 0.5) / 100.0);
}

static void ListGdiModes(const WCHAR *Name, DWORD Flags, MODE_TEXT *Modes)
{
    DEVMODEW Mode;
    ULONG Index;

    ZeroMemory(Modes, sizeof(*Modes));
    ZeroMemory(&Mode, sizeof(Mode));
    Mode.dmSize = sizeof(Mode);
    for (Index = 0; EnumDisplaySettingsExW(Name, Index, &Mode, Flags); Index++)
        AddMode(Modes, Mode.dmPelsWidth, Mode.dmPelsHeight, Mode.dmDisplayFrequency);
}

static void ListModes(const GPU *Gpu, MODE_TEXT *Rates, MODE_TEXT *All, MODE_TEXT *Listed)
{
    D3DKMT_GETDISPLAYMODELIST Args = {0};
    D3DKMT_DISPLAYMODE Modes[128];
    NTSTATUS Status;
    ULONG Index;

    ZeroMemory(Rates, sizeof(*Rates));
    ZeroMemory(All, sizeof(*All));
    ZeroMemory(Listed, sizeof(*Listed));
    Args.hAdapter = Gpu->Adapter;
    Args.VidPnSourceId = 1;
    Args.pModeList = Modes;
    Args.ModeCount = ARRAYSIZE(Modes);
    Status = D3DKMTGetDisplayModeList(&Args);
    ok(Status == STATUS_SUCCESS, "D3DKMTGetDisplayModeList failed: %08lx\n", Status);
    for (Index = 0; Status == STATUS_SUCCESS && Index < Args.ModeCount; Index++)
    {
        const D3DKMT_DISPLAYMODE *Mode = &Modes[Index];

        AddMode(Rates, Mode->Width, Mode->Height, (double)Mode->RefreshRate.Numerator / Mode->RefreshRate.Denominator);
        AddMode(All, Mode->Width, Mode->Height, Mode->IntegerRefreshRate);
        if (Mode->Flags.ValidatedAgainstMonitorCaps)
            AddMode(Listed, Mode->Width, Mode->Height, Mode->IntegerRefreshRate);
        /* The two sizes that have 59.94 Hz only */
        ok(Mode->Flags.RoundedFakeMode == (Mode->Width == 1000 && Mode->Height <= 701 && Mode->IntegerRefreshRate == 60),
           "%ux%u at %u Hz has RoundedFakeMode %u\n", Mode->Width, Mode->Height, Mode->IntegerRefreshRate, Mode->Flags.RoundedFakeMode);
    }
}

static void CheckModeChanges(const WCHAR *Name)
{
    static const struct
    {
        ULONG Width, Height, Refresh;
        DWORD Flags;
        LONG Result;
    } Tests[] =
    {
        {1920, 1080, 60, CDS_TEST, DISP_CHANGE_BADMODE},
        {1920, 1080, 60, 0, DISP_CHANGE_BADMODE},
        {1024, 768, 75, CDS_TEST, DISP_CHANGE_BADMODE},
        {1024, 768, 59, CDS_TEST, DISP_CHANGE_SUCCESSFUL},
        {1920, 1080, 60, CDS_TEST | CDS_ENABLE_UNSAFE_MODES, DISP_CHANGE_BADFLAGS},
        {1024, 768, 59, CDS_TEST | CDS_ENABLE_UNSAFE_MODES, DISP_CHANGE_BADFLAGS},
        {1024, 768, 59, CDS_TEST | CDS_DISABLE_UNSAFE_MODES, DISP_CHANGE_BADFLAGS},
        {1024, 768, 59, CDS_ENABLE_UNSAFE_MODES | CDS_DISABLE_UNSAFE_MODES, DISP_CHANGE_BADFLAGS},
        {1024, 768, 59, CDS_ENABLE_UNSAFE_MODES, DISP_CHANGE_SUCCESSFUL},
        {1920, 1080, 60, CDS_ENABLE_UNSAFE_MODES, DISP_CHANGE_SUCCESSFUL},
        {1024, 768, 59, CDS_DISABLE_UNSAFE_MODES, DISP_CHANGE_SUCCESSFUL},
    };
    DEVMODEW Mode, Current;
    ULONG Test;
    LONG Result;

    for (Test = 0; Test < ARRAYSIZE(Tests); Test++)
    {
        ZeroMemory(&Mode, sizeof(Mode));
        Mode.dmSize = sizeof(Mode);
        Mode.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY;
        Mode.dmPelsWidth = Tests[Test].Width;
        Mode.dmPelsHeight = Tests[Test].Height;
        Mode.dmDisplayFrequency = Tests[Test].Refresh;
        /* Windows refuses every change until the desktop has settled on a new monitor */
        while ((Result = ChangeDisplaySettingsExW(Name, &Mode, NULL, Tests[Test].Flags, NULL)) == DISP_CHANGE_FAILED)
        {
            PumpMessages();
            SwitchToThread();
        }
        ok(Result == Tests[Test].Result, "Changing to %lux%lu at %lu Hz with flags 0x%lx gave %ld, not %ld\n", Tests[Test].Width,
           Tests[Test].Height, Tests[Test].Refresh, Tests[Test].Flags, Result, Tests[Test].Result);
        ZeroMemory(&Current, sizeof(Current));
        Current.dmSize = sizeof(Current);
        ok(EnumDisplaySettingsW(Name, ENUM_CURRENT_SETTINGS, &Current), "The display has no settings\n");
        ok(Current.dmPelsWidth == 1024 && Current.dmPelsHeight == 768 && Current.dmDisplayFrequency == 60,
           "Flags 0x%lx left %lux%lu at %lu Hz\n", Tests[Test].Flags, Current.dmPelsWidth, Current.dmPelsHeight,
           Current.dmDisplayFrequency);
    }
}

static void test_lists(const GPU *Gpu)
{
    static const char AllRates[] =
        "1024x768,60,50,59.94,61,62,75,100,144 800x600,60,50,56,61.7,75 640x480,60,50,59,61.9,120 1280x720,60,59.94,50 "
        "1280x1024,60,75 1152x864,75 1366x768,60,99.5,100.5 1600x900,60 1600x1200,60 1920x1080,60 1000x1100,60 "
        "1000x700,59.94,59.94 1000x701,59.94,59.95 1000x702,60,59.92 1000x703,60 1000x704,60,59.97 1000x705,60 "
        "1000x706,24,23.98";
    static const char AllModes[] =
        "1024x768,60,50,59,61,62,75,100,144 800x600,60,50,56,62,75 640x480,60,50,59,62,120 1280x720,60,59,50 "
        "1280x1024,60,75 1152x864,75 1366x768,60,100,101 1600x900,60 1600x1200,60 1920x1080,60 1000x1100,60 "
        "1000x700,59,60 1000x701,59,60 1000x702,60,59 1000x703,60 1000x704,60,59 1000x705,60 1000x706,24,23";
    static MODE_TEXT Rates, All, Listed, Raw, Shown;
    const char *What;
    MONITOR Monitor;
    WCHAR Name[32];

    Connect(Gpu, 0);
    Connect(Gpu, 1);
    WaitForDesktop(Gpu);
    for (Monitor = 0; Monitor < Monitors; Monitor++)
    {
        What = MonitorTests[Monitor].Name;
        ReplaceMonitor(Gpu, Monitor);
        ok(HeadRefresh(Gpu, 1) == MonitorTests[Monitor].Refresh, "%s: the monitor runs at %lu mHz\n", What, HeadRefresh(Gpu, 1));
        if (!FindOutput(Gpu, 1, Name))
        {
            ok(FALSE, "%s: the monitor has no display\n", What);
            continue;
        }
        ListModes(Gpu, &Rates, &All, &Listed);
        ListGdiModes(Name, EDS_RAWMODE, &Raw);
        ListGdiModes(Name, 0, &Shown);
        ok(!strcmp(Rates.Text, AllRates), "%s: the driver's rates are %s\n", What, Rates.Text);
        ok(!strcmp(All.Text, AllModes), "%s: the driver's modes are %s\n", What, All.Text);
        ok(!strcmp(Raw.Text, AllModes), "%s: the raw modes are %s\n", What, Raw.Text);
        ok(!strcmp(Listed.Text, MonitorTests[Monitor].Listed), "%s: the monitor's modes are %s\n", What, Listed.Text);
        ok(!strcmp(Shown.Text, MonitorTests[Monitor].Listed), "%s: the listed modes are %s\n", What, Shown.Text);
        if (Monitor == OneTiming)
            CheckModeChanges(Name);
    }
}

#define TURN_BACK   0x203040
#define TURN_CORNER 0xF0A010

static ULONG TurnedPicture(ULONG Turn, ULONG Alpha)
{
    ULONG Crc = 0xFFFFFFFF, X, Y, Column, Row, Bit;

    for (Y = 0; Y < 768; Y++)
    {
        for (X = 0; X < 1024; X++)
        {
            Column = Turn == 0 ? X : Turn == 1 ? 767 - Y : Turn == 2 ? 1023 - X : Y;
            Row = Turn == 0 ? Y : Turn == 1 ? X : Turn == 2 ? 767 - Y : 1023 - X;
            Crc ^= Alpha | (Column < 100 && Row < 50 ? TURN_CORNER : TURN_BACK);
            for (Bit = 0; Bit < 32; Bit++)
                Crc = (Crc >> 1) ^ (0xEDB88320 & (0 - (Crc & 1)));
        }
    }
    return ~Crc;
}

static void FillPixels(HDC Dc, const RECT *Rect, ULONG Pixel)
{
    HBRUSH Brush = CreateSolidBrush(RGB(Pixel >> 16 & 0xFF, Pixel >> 8 & 0xFF, Pixel & 0xFF));

    FillRect(Dc, Rect, Brush);
    DeleteObject(Brush);
}

static LRESULT CALLBACK CornerProc(HWND Window, UINT Message, WPARAM wParam, LPARAM lParam)
{
    RECT Rect = {0, 0, 100, 50}, Whole;
    PAINTSTRUCT Paint;

    if (Message != WM_PAINT)
        return DefWindowProcW(Window, Message, wParam, lParam);
    GetClientRect(Window, &Whole);
    BeginPaint(Window, &Paint);
    FillPixels(Paint.hdc, &Whole, TURN_BACK);
    FillPixels(Paint.hdc, &Rect, TURN_CORNER);
    EndPaint(Window, &Paint);
    return 0;
}

static void CheckTurnedPicture(const GPU *Gpu, ULONG Head, ULONG Turn, const DEVMODEW *Mode)
{
    ULONG Clear = TurnedPicture(Turn, 0), Opaque = TurnedPicture(Turn, 0xFF000000), Crc;
    WNDCLASSW Class = {0};
    HWND Window;

    Class.lpfnWndProc = CornerProc;
    Class.lpszClassName = L"LiberNT turned picture";
    RegisterClassW(&Class);
    Window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, Class.lpszClassName, NULL, WS_POPUP | WS_VISIBLE,
                             Mode->dmPosition.x, Mode->dmPosition.y, Mode->dmPelsWidth, Mode->dmPelsHeight, NULL, NULL, NULL, NULL);
    ok(Window != NULL, "Creating the window failed: %lu\n", GetLastError());
    ok(SetCursorPos(100, 100), "Moving the cursor failed: %lu\n", GetLastError());
    do
    {
        PumpMessages();
        SetWindowPos(Window, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        RedrawWindow(Window, NULL, NULL, RDW_INVALIDATE);
        DwmFlush();
        Crc = GpuRead(Gpu, TESTGPU_HEAD(Head, TESTGPU_HEAD_CRC));
    } while (Crc != Clear && Crc != Opaque);
    ok(TRUE, "Turn %lu is shown\n", Turn);
    DestroyWindow(Window);
}

static void ListTurn(char *List, ULONG Width, ULONG Height, ULONG Turn)
{
    char Entry[40];

    sprintf(Entry, " %lux%lu/%lu", Width, Height, Turn);
    if (!strstr(List, Entry))
        strcat(List, Entry);
}

static void ListTurns(const GPU *Gpu, ULONG Head, const WCHAR *Name, char *Gdi, DWORD Flags, char *Kmt)
{
    D3DKMT_GETDISPLAYMODELIST Args = {0};
    D3DKMT_DISPLAYMODE Modes[64];
    DEVMODEW Mode;
    NTSTATUS Status;
    ULONG Index;

    *Gdi = *Kmt = 0;
    ZeroMemory(&Mode, sizeof(Mode));
    Mode.dmSize = sizeof(Mode);
    for (Index = 0; Index < ARRAYSIZE(Modes) && EnumDisplaySettingsExW(Name, Index, &Mode, Flags); Index++)
        ListTurn(Gdi, Mode.dmPelsWidth, Mode.dmPelsHeight, Mode.dmDisplayOrientation);
    Args.hAdapter = Gpu->Adapter;
    Args.VidPnSourceId = Head;
    Args.pModeList = Modes;
    Args.ModeCount = ARRAYSIZE(Modes);
    Status = D3DKMTGetDisplayModeList(&Args);
    ok(Status == STATUS_SUCCESS, "D3DKMTGetDisplayModeList failed: %08lx\n", Status);
    for (Index = 0; Status == STATUS_SUCCESS && Index < Args.ModeCount; Index++)
        ListTurn(Kmt, Modes[Index].Width, Modes[Index].Height, Modes[Index].DisplayOrientation);
}

/* The driver learns the turn from the path and from the flag of each copy, whose rectangles are those of the desktop */
static void CheckTurn(const GPU *Gpu, ULONG Head, const WCHAR *Name, ULONG Turn, LONG64 First)
{
    static const char *Lists[] =
    {
        " 1024x768/0 800x600/0 640x480/0 1280x720/0", " 768x1024/1 600x800/1 480x640/1 720x1280/1",
        " 1024x768/2 800x600/2 640x480/2 1280x720/2", " 768x1024/3 600x800/3 480x640/3 720x1280/3",
    };
    static const char AllGdi[] =
        " 1024x768/0 768x1024/1 1024x768/2 768x1024/3 800x600/0 600x800/1 800x600/2 600x800/3"
        " 640x480/0 480x640/1 640x480/2 480x640/3 1280x720/0 720x1280/1 1280x720/2 720x1280/3";
    static const char AllKmt[] =
        " 1024x768/1 1024x768/2 1024x768/3 1024x768/4 800x600/1 800x600/2 800x600/3 800x600/4"
        " 640x480/1 640x480/2 640x480/3 640x480/4 1280x720/1 1280x720/2 1280x720/3 1280x720/4";
    const ULONG Width = Turn & 1 ? 768 : 1024, Height = Turn & 1 ? 1024 : 768;
    DISPLAYCONFIG_MODE_INFO Sources[2], Targets[2];
    DISPLAYCONFIG_PATH_INFO Heads[2];
    ULONG Index, Count, Turned = 0;
    char Gdi[2000], Kmt[2000];
    BOOL Timings = FALSE;
    DEVMODEW Mode;
    CALLS Calls;
    HDC Dc;

    do
    {
        PumpMessages();
        ZeroMemory(&Mode, sizeof(Mode));
        Mode.dmSize = sizeof(Mode);
        Count = QueryHeads(Gpu, Heads, Sources, Targets);
    } while (!EnumDisplaySettingsExW(Name, ENUM_CURRENT_SETTINGS, &Mode, 0) || Mode.dmDisplayOrientation != Turn || Count != 2 ||
             Heads[Head].targetInfo.rotation != Turn + 1);
    ok(Mode.dmPelsWidth == Width && Mode.dmPelsHeight == Height, "Turn %lu: the mode is %lux%lu\n", Turn, Mode.dmPelsWidth, Mode.dmPelsHeight);
    Dc = CreateDCW(Name, NULL, NULL, NULL);
    ok(GetDeviceCaps(Dc, HORZRES) == Width && GetDeviceCaps(Dc, VERTRES) == Height, "Turn %lu: the screen is %dx%d\n", Turn,
       GetDeviceCaps(Dc, HORZRES), GetDeviceCaps(Dc, VERTRES));
    ok((GetDeviceCaps(Dc, HORZSIZE) < GetDeviceCaps(Dc, VERTSIZE)) == (Turn & 1), "Turn %lu: the screen has %dx%d mm\n", Turn,
       GetDeviceCaps(Dc, HORZSIZE), GetDeviceCaps(Dc, VERTSIZE));
    DeleteDC(Dc);
    ok(Heads[!Head].targetInfo.rotation == DISPLAYCONFIG_ROTATION_IDENTITY, "Turn %lu: the other monitor is turned by %d\n", Turn,
       Heads[!Head].targetInfo.rotation);
    ok(Sources[Head].sourceMode.width == 1024 && Sources[Head].sourceMode.height == 768, "Turn %lu: the source mode is %ux%u\n", Turn,
       Sources[Head].sourceMode.width, Sources[Head].sourceMode.height);
    ok(Targets[Head].targetMode.targetVideoSignalInfo.activeSize.cx == 1024 && Targets[Head].targetMode.targetVideoSignalInfo.activeSize.cy == 768,
       "Turn %lu: the signal is %ux%u\n", Turn, Targets[Head].targetMode.targetVideoSignalInfo.activeSize.cx,
       Targets[Head].targetMode.targetVideoSignalInfo.activeSize.cy);
    ListTurns(Gpu, Head, Name, Gdi, 0, Kmt);
    ok(!strcmp(Gdi, Lists[Turn]), "Turn %lu: the modes are%s\n", Turn, Gdi);
    ok(!strcmp(Kmt, AllKmt), "Turn %lu: the driver's modes are%s\n", Turn, Kmt);
    ListTurns(Gpu, Head, Name, Gdi, EDS_ROTATEDMODE, Kmt);
    ok(!strcmp(Gdi, AllGdi), "Turn %lu: the modes with all turns are%s\n", Turn, Gdi);
    CheckTurnedPicture(Gpu, Head, Turn, &Mode);

    Calls = GpuCalls(Gpu, First);
    for (Index = Count = 0; Index < Calls.Count; Index++)
    {
        const TESTGPU_TRACE_RECORD *Record = &Calls.Records[Index];

        if (Record->Ddi == TestGpuCommitVidPn && Record->Arguments[4] == 1ull << Head)
        {
            Count++;
            ok(Record->Arguments[5] == Turn + 1, "Turn %lu: the path is committed with %I64u\n", Turn, Record->Arguments[5]);
            ok(Record->Arguments[6] == (1024ull << 32 | 768), "Turn %lu: the source mode is committed with %I64x\n", Turn, Record->Arguments[6]);
        }
        if (Record->Ddi == TestGpuSetTimings && Record->Arguments[5 + Head] == TESTGPU_TIMING_STATE(Turn + 1, 1024, 768))
        {
            Timings = TRUE;
            Count++;
        }
        if (Record->Ddi == TestGpuPresentRotated && Count != 0)
        {
            Turned++;
            ok(Record->Arguments[0] == Record->Arguments[1], "Turn %lu: a copy goes from %I64x to %I64x\n", Turn, Record->Arguments[0],
               Record->Arguments[1]);
            ok(Record->Arguments[5] == ((ULONG64)Width << 32 | Height) && Record->Arguments[6] == (1024ull << 32 | 768),
               "Turn %lu: a copy goes from a surface of %I64x to one of %I64x\n", Turn, Record->Arguments[5], Record->Arguments[6]);
        }
    }
    /* DxgkDdiSetTimingsFromVidPn is called again for every link change */
    ok(Timings ? Count >= 1 : Count == 1, "Turn %lu: the monitor is committed %lu times\n", Turn, Count);
    ok((Turned != 0) == (Turn != 0), "Turn %lu: %lu copies are turned\n", Turn, Turned);
    CheckCalls(&Calls);
    FreeCalls(&Calls);
}

static LONG ChangeTurn(const WCHAR *Name, ULONG Turn, ULONG Width, ULONG Height, DWORD Flags)
{
    DEVMODEW Mode = {0};
    LONG Result;

    Mode.dmSize = sizeof(Mode);
    Mode.dmPelsWidth = Width;
    Mode.dmPelsHeight = Height;
    Mode.dmDisplayOrientation = Turn;
    Mode.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYORIENTATION;
    do
    {
        PumpMessages();
        Result = ChangeDisplaySettingsExW(Name, &Mode, NULL, Flags, NULL);
    } while (Result == DISP_CHANGE_FAILED);
    return Result;
}

/* A size without an orientation is one of the current orientation */
static void CheckPlainSizes(const WCHAR *Name, ULONG Turn)
{
    static const ULONG Sizes[][2] = {{1024, 768}, {768, 1024}, {800, 600}, {600, 800}};
    DEVMODEW Mode;
    ULONG Index;
    LONG Result;

    for (Index = 0; Index < ARRAYSIZE(Sizes); Index++)
    {
        ZeroMemory(&Mode, sizeof(Mode));
        Mode.dmSize = sizeof(Mode);
        Mode.dmPelsWidth = Sizes[Index][0];
        Mode.dmPelsHeight = Sizes[Index][1];
        Mode.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT;
        do
        {
            PumpMessages();
            Result = ChangeDisplaySettingsExW(Name, &Mode, NULL, CDS_TEST, NULL);
        } while (Result == DISP_CHANGE_FAILED);
        ok(Result == ((Index & 1) == (Turn & 1) ? DISP_CHANGE_SUCCESSFUL : DISP_CHANGE_BADMODE), "Turn %lu: %lux%lu alone returned %ld\n",
           Turn, Sizes[Index][0], Sizes[Index][1], Result);
    }
}

static LONG SupplyRotation(const GPU *Gpu, ULONG Head, ULONG Rotation, ULONG Width, ULONG Height, UINT32 Flags)
{
    DISPLAYCONFIG_PATH_INFO Paths[8];
    DISPLAYCONFIG_MODE_INFO Modes[24];
    UINT32 PathCount, ModeCount, Index;
    DISPLAYCONFIG_SOURCE_MODE *Source;
    LONG Result;

    /* Windows refuses every change until the desktop has settled on the one before */
    do
    {
        PumpMessages();
        PathCount = ARRAYSIZE(Paths);
        ModeCount = ARRAYSIZE(Modes);
        Result = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &PathCount, Paths, &ModeCount, Modes, NULL);
        if (Result == ERROR_GEN_FAILURE)
            continue;
        if (Result != ERROR_SUCCESS)
            return Result;
        for (Index = 0; Index < PathCount; Index++)
        {
            if (Paths[Index].sourceInfo.adapterId.LowPart != Gpu->Luid.LowPart || Paths[Index].targetInfo.id != Head)
                continue;
            Paths[Index].targetInfo.rotation = Rotation;
            Source = &Modes[Paths[Index].sourceInfo.modeInfoIdx].sourceMode;
            Source->width = Width;
            Source->height = Height;
        }
        Result = SetDisplayConfig(PathCount, Paths, ModeCount, Modes, SDC_USE_SUPPLIED_DISPLAY_CONFIG | Flags);
    } while (Result == ERROR_GEN_FAILURE);
    return Result;
}

/* A supplied path turns its display and keeps the shape of the monitor; one without a rotation is upright */
static void CheckSuppliedRotations(const GPU *Gpu, ULONG Head, const WCHAR *Name)
{
    static const ULONG Rotations[] = {2, 3, 4, 0, 1};
    ULONG Index, Turn;
    LONG64 First;
    LONG Result;

    for (Index = 0; Index < ARRAYSIZE(Rotations); Index++)
    {
        Turn = Rotations[Index] != 0 ? Rotations[Index] - 1 : 0;
        Result = SupplyRotation(Gpu, Head, Rotations[Index], 768, 1024, SDC_VALIDATE);
        ok(Result == ERROR_BAD_CONFIGURATION, "Rotation %lu of a turned source returned %ld\n", Rotations[Index], Result);
        First = GpuMark(Gpu);
        Result = SupplyRotation(Gpu, Head, Rotations[Index], 1024, 768, SDC_APPLY | SDC_SAVE_TO_DATABASE);
        ok(Result == ERROR_SUCCESS, "Rotation %lu returned %ld\n", Rotations[Index], Result);
        if (Result == ERROR_SUCCESS && Rotations[Index] != 1)
            CheckTurn(Gpu, Head, Name, Turn, First);
    }
}

static void CheckRotations(const GPU *Gpu, ULONG Head)
{
    static const ULONG Turns[] = {1, 2, 3, 0};
    char Gdi[2000], Kmt[2000];
    ULONG Index, Turn;
    WCHAR Name[32];
    LONG64 First;
    LONG Result;

    if (!FindOutput(Gpu, Head, Name))
    {
        ok(FALSE, "Monitor %lu has no display\n", Head);
        return;
    }
    ListTurns(Gpu, Head, Name, Gdi, EDS_ROTATEDMODE, Kmt);
    if (!strstr(Gdi, "768x1024"))
    {
        for (Turn = 1; Turn < 4; Turn++)
        {
            Result = ChangeTurn(Name, Turn, Turn & 1 ? 768 : 1024, Turn & 1 ? 1024 : 768, CDS_TEST);
            ok(Result == DISP_CHANGE_BADMODE, "Turn %lu without a driver for it returned %ld\n", Turn, Result);
        }
        skip("The driver turns nothing\n");
        return;
    }
    for (Index = 0; Index < ARRAYSIZE(Turns); Index++)
    {
        Turn = Turns[Index];
        if (Turn & 1)
        {
            Result = ChangeTurn(Name, Turn, 1024, 768, CDS_UPDATEREGISTRY);
            ok(Result == DISP_CHANGE_BADMODE, "Turn %lu with the shape of the monitor returned %ld\n", Turn, Result);
        }
        First = GpuMark(Gpu);
        /* A change that is not stored ends with the compositor of Windows 11, which does not run on the test GPU */
        Result = ChangeTurn(Name, Turn, Turn & 1 ? 768 : 1024, Turn & 1 ? 1024 : 768, CDS_UPDATEREGISTRY);
        ok(Result == DISP_CHANGE_SUCCESSFUL, "Turn %lu returned %ld\n", Turn, Result);
        if (Result == DISP_CHANGE_SUCCESSFUL)
        {
            CheckTurn(Gpu, Head, Name, Turn, First);
            CheckPlainSizes(Name, Turn);
        }
    }
    CheckSuppliedRotations(Gpu, Head, Name);
}

static void test_rotation(const GPU *Gpu)
{
    Connect(Gpu, 0);
    Connect(Gpu, 1);
    WaitForDesktop(Gpu);
    CheckRotations(Gpu, 1);
    CheckRotations(Gpu, 0);
}

static HCURSOR CreateMarkedCursor(void)
{
    BITMAPINFO Info = {{sizeof(BITMAPINFOHEADER), 32, -32, 1, 32, BI_RGB}};
    static BYTE Mask[32 * 4];
    ICONINFO Icon = {FALSE, 3, 7};
    HCURSOR Cursor;
    DWORD *Pixels;
    ULONG Index;

    Icon.hbmColor = CreateDIBSection(NULL, &Info, DIB_RGB_COLORS, (void **)&Pixels, NULL, 0);
    for (Index = 0; Index < 32 * 32; Index++)
        Pixels[Index] = 0xFFC0C0C0;
    Pixels[9 * 32 + 5] = 0xFF000000 | TESTGPU_POINTER_MARK;
    Icon.hbmMask = CreateBitmap(32, 32, 1, 1, Mask);
    Cursor = CreateIconIndirect(&Icon);
    DeleteObject(Icon.hbmColor);
    DeleteObject(Icon.hbmMask);
    return Cursor;
}

/* The driver gets the pointer as the desktop has it, and turns it itself */
static void CheckPointer(const GPU *Gpu, const WCHAR *Name, ULONG Turn, HCURSOR Cursor)
{
    static const POINT Places[] = {{100, 200}, {0, 0}, {700, 50}, {40, 700}};
    TESTGPU_TRACE_RECORD Shape, Position;
    INPUT Input = {INPUT_MOUSE};
    ULONG Index, Call;
    POINT Now;
    LONG64 First;
    DEVMODEW Mode;
    CALLS Calls;
    HWND Window;

    ZeroMemory(&Mode, sizeof(Mode));
    Mode.dmSize = sizeof(Mode);
    EnumDisplaySettingsExW(Name, ENUM_CURRENT_SETTINGS, &Mode, 0);
    ok(Mode.dmDisplayOrientation == Turn, "Turn %lu: the monitor is turned by %lu\n", Turn, Mode.dmDisplayOrientation);
    First = GpuMark(Gpu);
    Window = CreateWindowExW(WS_EX_TOPMOST, L"static", NULL, WS_POPUP | WS_VISIBLE | SS_NOTIFY, Mode.dmPosition.x, Mode.dmPosition.y,
                             Mode.dmPelsWidth, Mode.dmPelsHeight, NULL, NULL, NULL, NULL);
    SetClassLongPtrW(Window, GCLP_HCURSOR, (LONG_PTR)Cursor);
    Input.mi.dwFlags = MOUSEEVENTF_MOVE;
    Input.mi.dx = 1;
    ZeroMemory(&Shape, sizeof(Shape));
    for (Index = 0; Index < ARRAYSIZE(Places); Index++)
    {
        const LONG64 Left = Places[Index].x - 3, Top = Places[Index].y - 7;

        do
        {
            /* The pointer returns to the main display while the desktop settles, and shows only once the mouse has moved */
            if (!GetCursorPos(&Now) || Now.x != Mode.dmPosition.x + Places[Index].x || Now.y != Mode.dmPosition.y + Places[Index].y)
            {
                SendInput(1, &Input, sizeof(Input));
                SetCursorPos(Mode.dmPosition.x + Places[Index].x, Mode.dmPosition.y + Places[Index].y);
            }
            PumpMessages();
            ZeroMemory(&Position, sizeof(Position));
            Calls = GpuCalls(Gpu, First);
            for (Call = 0; Call < Calls.Count; Call++)
            {
                const TESTGPU_TRACE_RECORD *Record = &Calls.Records[Call];

                if (Record->Ddi == TestGpuSetPointerShape && Record->Arguments[0] == 1)
                    Shape = *Record;
                if (Record->Ddi == TestGpuSetPointerPosition && Record->Arguments[0] == 1)
                    Position = *Record;
            }
            FreeCalls(&Calls);
        } while (Shape.Arguments[5] != (5ull << 32 | 9) || !(Position.Arguments[3] & 1) || (LONG64)Position.Arguments[1] != Left ||
                 (LONG64)Position.Arguments[2] != Top);
        ok(Shape.Arguments[1] == 2, "Turn %lu: the shape has flags %I64x\n", Turn, Shape.Arguments[1]);
        ok(Shape.Arguments[2] == (32ull << 32 | 32) && Shape.Arguments[3] == 128, "Turn %lu: the shape is %I64x with pitch %I64u\n", Turn,
           Shape.Arguments[2], Shape.Arguments[3]);
        ok(Shape.Arguments[4] == (3ull << 32 | 7), "Turn %lu: the hot spot is %I64x\n", Turn, Shape.Arguments[4]);
    }
    DestroyWindow(Window);
}

static void test_pointer(const GPU *Gpu)
{
    HCURSOR Cursor;
    WCHAR Name[32];
    ULONG Turn;
    LONG Result;

    Connect(Gpu, 0);
    Connect(Gpu, 1);
    WaitForDesktop(Gpu);
    if (!FindOutput(Gpu, 1, Name))
    {
        ok(FALSE, "The second monitor has no display\n");
        return;
    }
    Cursor = CreateMarkedCursor();
    CheckPointer(Gpu, Name, 0, Cursor);
    if (ChangeTurn(Name, 1, 768, 1024, CDS_TEST) != DISP_CHANGE_SUCCESSFUL)
        skip("The driver turns nothing\n");
    else for (Turn = 1; Turn < 5; Turn++)
    {
        Result = ChangeTurn(Name, Turn & 3, Turn & 1 ? 768 : 1024, Turn & 1 ? 1024 : 768, CDS_UPDATEREGISTRY);
        ok(Result == DISP_CHANGE_SUCCESSFUL, "Turn %lu returned %ld\n", Turn & 3, Result);
        CheckPointer(Gpu, Name, Turn & 3, Cursor);
    }
    DestroyCursor(Cursor);
}

static void test_clone(const GPU *Gpu)
{
    static const COLORREF Colors[] = {RGB(200, 0, 90), RGB(16, 32, 48), RGB(255, 255, 255)};
    static const char *Names[] = {"a supplied clone", "a supplied clone with changes", "the clone topology"};
    DEVMODEW Mode;
    CLONE_WAY Way;
    ULONG Color;
    HWND Window;
    LONG Error;

    Connect(Gpu, 0);
    Connect(Gpu, 1);
    WaitForDesktop(Gpu);
    if (!OffersRate(Gpu, 0, 144))
    {
        skip("the test GPU offers one refresh rate\n");
        return;
    }
    for (Way = SuppliedClone; Way < CloneWays; Way++)
    {
        Error = WaitForClone(Gpu, Way);
        ok(Error == ERROR_SUCCESS, "%s failed: %ld\n", Names[Way], Error);
        if (Error != ERROR_SUCCESS)
            continue;
        WaitForDesktop(Gpu);
        CheckLayout(Gpu, TRUE, Names[Way]);
        CheckQueries(Gpu, TRUE, Names[Way]);
        Window = CoverMonitor(Gpu, 0, &Colors[0], &Mode);
        ok(SetCursorPos(100, 100), "Moving the cursor failed: %lu\n", GetLastError());
        for (Color = 0; Color < ARRAYSIZE(Colors); Color++)
        {
            if (WaitForClonedColor(Gpu, Window, &Colors[Color]))
                ok(TRUE, "%s shows color %lu\n", Names[Way], Color);
            else
                skip("%s has no compositor\n", Names[Way]);
        }
        CheckClonedGame(Gpu, Names[Way]);
        if (!WaitForClonedColor(Gpu, Window, &Colors[0]))
            skip("the desktop returns without a compositor\n");
        CheckLayout(Gpu, TRUE, "the desktop's return");
        DestroyWindow(Window);
        if (Way == CloneTopology)
            CheckReplug(Gpu);
        Error = WaitForExtend();
        ok(Error == ERROR_SUCCESS, "Extending the desktop after %s failed: %ld\n", Names[Way], Error);
        WaitForDesktop(Gpu);
        CheckLayout(Gpu, FALSE, "extended again");
        CheckQueries(Gpu, FALSE, "extended again");
    }
}

#define DISPLAY_TEST(Name) \
START_TEST(Name) \
{ \
    GPU Gpu; \
    if (!OpenHead(&Gpu)) \
        return; \
    test_##Name(&Gpu); \
    GpuClose(&Gpu); \
}

DISPLAY_TEST(answers)
DISPLAY_TEST(desktop)
DISPLAY_TEST(occlusion)
DISPLAY_TEST(polllimit)
DISPLAY_TEST(releases)
DISPLAY_TEST(gamma)
DISPLAY_TEST(polls)
DISPLAY_TEST(clocks)
DISPLAY_TEST(clone)
DISPLAY_TEST(lists)
DISPLAY_TEST(rates)

START_TEST(rotation)
{
    GPU Gpu;

    if (!OpenHead(&Gpu))
        return;
    test_rotation(&Gpu);
    GpuClose(&Gpu);
}

static void test_arrivals(const GPU *Gpu)
{
    ULONG Round, Index, Lit[2], Shown[2];
    LONG64 First;
    CALLS Calls;

    for (Round = 0; Round < 3; Round++)
    {
        if (Round != 0)
        {
            GpuWrite(Gpu, TESTGPU_HEAD(1, TESTGPU_HEAD_CONNECTED), 0);
            while (GpuRead(Gpu, TESTGPU_HEAD(1, TESTGPU_HEAD_CONTROL)) & TESTGPU_CONTROL_ENABLE)
                PumpMessages();
            WaitForPicture(Gpu, 0);
        }
        for (Index = 0; Index < 2; Index++)
            Shown[Index] = (GpuRead(Gpu, TESTGPU_HEAD(Index, TESTGPU_HEAD_CONTROL)) & TESTGPU_CONTROL_ENABLE) != 0;
        First = GpuMark(Gpu);
        Connect(Gpu, 0);
        Connect(Gpu, 1);
        WaitForDesktop(Gpu);
        Lit[0] = Lit[1] = 0;
        Calls = GpuCalls(Gpu, First);
        for (Index = 0; Index < Calls.Count; Index++)
        {
            const TESTGPU_TRACE_RECORD *Record = &Calls.Records[Index];

            if (Record->Ddi != TestGpuCommitVidPn)
                continue;
            trace("round %lu: source %I64d is committed with checks %I64u, primary %I64x and paths %I64x\n", Round, (LONG64)Record->Arguments[0],
                  Record->Arguments[1], Record->Arguments[2], Record->Arguments[4]);
            if (Record->Arguments[0] < 2 && Record->Arguments[2] != 0)
                Lit[Record->Arguments[0]]++;
        }
        /* DxgkDdiSetTimingsFromVidPn names every path each time, so it does not tell which monitor got its mode */
        if (CountCalls(&Calls, TestGpuSetTimings) != 0)
        {
            ok(CountCalls(&Calls, TestGpuCommitVidPn) == 0, "Round %lu: both ways of setting a mode are used\n", Round);
            FreeCalls(&Calls);
            continue;
        }
        FreeCalls(&Calls);
        ok(Lit[0] == !Shown[0], "Round %lu: the first monitor gets its mode %lu times\n", Round, Lit[0]);
        ok(Lit[1] == !Shown[1], "Round %lu: the second monitor gets its mode %lu times\n", Round, Lit[1]);
    }
}

static void test_joint_arrivals(const GPU *Gpu, ULONG Head)
{
    ULONG Index, Paths = 0, Lit[2] = { 0 };
    CALLS Calls;
    LONG64 First = GpuMark(Gpu);

    GpuWrite(Gpu, TESTGPU_HEAD(Head, TESTGPU_HEAD_CONNECTED), 1);
    GpuWrite(Gpu, TESTGPU_HEAD(!Head, TESTGPU_HEAD_CONNECTED), 1);
    WaitForDesktop(Gpu);
    Calls = GpuCalls(Gpu, First);
    for (Index = 0; Index < Calls.Count; Index++)
    {
        const TESTGPU_TRACE_RECORD *Record = &Calls.Records[Index];

        if (Record->Ddi != TestGpuCommitVidPn)
            continue;
        trace("source %I64d is committed with checks %I64u, primary %I64x and paths %I64x\n", (LONG64)Record->Arguments[0],
              Record->Arguments[1], Record->Arguments[2], Record->Arguments[4]);
        if (Record->Arguments[0] >= 2 || Record->Arguments[2] == 0)
            continue;
        ok(Record->Arguments[4] == 1ull << Record->Arguments[0], "Source %I64u lights the monitors %I64x\n", Record->Arguments[0], Record->Arguments[4]);
        Lit[Record->Arguments[0]]++;
        Paths |= (ULONG)Record->Arguments[4];
    }
    FreeCalls(&Calls);
    ok(Lit[0] == 1 && Lit[1] == 1, "The monitors get their modes %lu and %lu times\n", Lit[0], Lit[1]);
    ok(Paths == 3, "The sources light the monitors %lx\n", Paths);
}

START_TEST(reversed_arrivals)
{
    GPU Gpu;

    if (!OpenHead(&Gpu))
        return;
    test_joint_arrivals(&Gpu, 1);
    GpuClose(&Gpu);
}

START_TEST(joint_arrivals)
{
    GPU Gpu;

    if (!OpenHead(&Gpu))
        return;
    test_joint_arrivals(&Gpu, 0);
    GpuClose(&Gpu);
}

START_TEST(arrivals)
{
    GPU Gpu;

    if (!OpenHead(&Gpu))
        return;
    test_arrivals(&Gpu);
    GpuClose(&Gpu);
}

START_TEST(pointer)
{
    GPU Gpu;

    if (!OpenHead(&Gpu))
        return;
    test_pointer(&Gpu);
    GpuClose(&Gpu);
}

static NTSTATUS FlipPlane(SCREEN *Screen, ULONG Buffer, D3DDDI_FLIPINTERVAL_TYPE Interval, BOOL TrueImmediate)
{
    D3DKMT_PRESENT_MULTIPLANE_OVERLAY3 Args = {0};
    D3DKMT_MULTIPLANE_OVERLAY_ATTRIBUTES3 Attributes = {0};
    D3DKMT_MULTIPLANE_OVERLAY3 Plane = {0}, *Planes = &Plane;

    SetRect(&Attributes.SrcRect, 0, 0, Screen->Width, Screen->Height);
    Attributes.DstRect = Attributes.ClipRect = Attributes.SrcRect;
    Attributes.Rotation = D3DDDI_ROTATION_IDENTITY;
    Plane.InputFlags.Enabled = 1;
    Plane.FlipInterval = Interval;
    Plane.AllocationCount = 1;
    Plane.pAllocationList = &Screen->Primary[Buffer];
    Plane.pPlaneAttributes = &Attributes;
    Args.hAdapter = Screen->Client.Gpu->Adapter;
    Args.ContextCount = 1;
    Args.pContextList = &Screen->Client.Context;
    Args.VidPnSourceId = Screen->Head;
    Args.PresentCount = ++Screen->PresentCount;
    Args.Flags.TrueImmediate = TrueImmediate;
    Args.PresentPlaneCount = 1;
    Args.ppPresentPlanes = &Planes;
    return D3DKMTPresentMultiPlaneOverlay3(&Args);
}

/* A flip presented while the blank that shows the one before is still handled waits for another blank */
static void StepToFlip(const SCREEN *Screen)
{
    Step(Screen);
    while (PresentStats(Screen).PresentCount != Screen->PresentCount)
        SwitchToThread();
}

/* Windows 11 shows the source once the blank has shown its first flip, and holds the flips made before that until the next */
static BOOL ShowScreen(SCREEN *Screen)
{
    LONG64 First = GpuMark(Screen->Client.Gpu);
    NTSTATUS Status = Flip(Screen, 0, D3DDDI_FLIPINTERVAL_ONE);
    CALLS Calls;

    ok(Status == STATUS_SUCCESS, "The first flip failed: %08lx\n", Status);
    if (Status != STATUS_SUCCESS)
        return FALSE;
    WaitForCall(Screen->Client.Gpu, &Calls, First, TestGpuSetVidPnSourceAddressMpo3, 0);
    FreeCalls(&Calls);
    StepToFlip(Screen);
    while (!(ReadHead(Screen, TESTGPU_HEAD_CONTROL) & TESTGPU_CONTROL_VISIBLE))
        SwitchToThread();
    return TRUE;
}

/* DXGK_PLANE_SPECIFIC_INPUT_FLAGS */
#define PLANE_FLIPS_AT_ONCE     0x3
#define PLANE_FLIPS_AT_VSYNC    0x5

/* Interval 0 only tears when the present allows it: the flip otherwise waits for the vertical blank */
static void test_tearing(const GPU *Gpu)
{
    static const struct
    {
        const char *Name;
        BOOL Planes;
        D3DDDI_FLIPINTERVAL_TYPE Interval;
        BOOL TrueImmediate;
        BOOL Immediate;
    } Tests[] =
    {
        {"a present at interval 0", FALSE, D3DDDI_FLIPINTERVAL_IMMEDIATE, FALSE, TRUE},
        {"a present at interval 1", FALSE, D3DDDI_FLIPINTERVAL_ONE, FALSE, FALSE},
        {"a plane at interval 0", TRUE, D3DDDI_FLIPINTERVAL_IMMEDIATE, FALSE, FALSE},
        {"a plane at interval 0 that may tear", TRUE, D3DDDI_FLIPINTERVAL_IMMEDIATE, TRUE, TRUE},
        {"a plane at interval 1", TRUE, D3DDDI_FLIPINTERVAL_ONE, FALSE, FALSE},
        {"a plane at interval 1 that may tear", TRUE, D3DDDI_FLIPINTERVAL_ONE, TRUE, FALSE},
    };
    const TESTGPU_TRACE_RECORD *Record;
    ULONG Index, Buffer = 0;
    LONG64 First, Start;
    NTSTATUS Status;
    SCREEN Screen;
    CALLS Calls;

    Connect(Gpu, 0);
    WaitForPicture(Gpu, 0);
    Start = GpuMark(Gpu);
    if (!CreateScreen(&Screen, Gpu, 0, 1024, 768))
        return;
    if (!ShowScreen(&Screen))
        return;
    CheckPicture(&Screen, 0, "after the first flip");
    for (Index = 0; Index < ARRAYSIZE(Tests); Index++)
    {
        First = GpuMark(Gpu);
        Buffer = (Buffer + 1) % BUFFERS;
        if (Tests[Index].Planes)
            Status = FlipPlane(&Screen, Buffer, Tests[Index].Interval, Tests[Index].TrueImmediate);
        else
            Status = Flip(&Screen, Buffer, Tests[Index].Interval);
        ok(Status == STATUS_SUCCESS, "%s failed: %08lx\n", Tests[Index].Name, Status);
        if (Status != STATUS_SUCCESS)
        {
            Buffer = (Buffer + BUFFERS - 1) % BUFFERS;
            continue;
        }
        Record = WaitForCall(Gpu, &Calls, First, TestGpuSetVidPnSourceAddressMpo3, 0);
        ok(Record->Arguments[0] == 0, "%s goes to source %I64u\n", Tests[Index].Name, Record->Arguments[0]);
        ok(Record->Arguments[1] == 1, "%s has %I64u planes\n", Tests[Index].Name, Record->Arguments[1]);
        ok(Record->Arguments[3] == 0, "%s goes to layer %I64u\n", Tests[Index].Name, Record->Arguments[3]);
        ok(Record->Arguments[4] == (Tests[Index].Immediate ? PLANE_FLIPS_AT_ONCE : PLANE_FLIPS_AT_VSYNC), "%s has the plane flags %I64x\n",
           Tests[Index].Name, Record->Arguments[4]);
        FreeCalls(&Calls);
        CheckPicture(&Screen, Tests[Index].Immediate ? Buffer : (Buffer + BUFFERS - 1) % BUFFERS, Tests[Index].Name);
        StepToFlip(&Screen);
        CheckPicture(&Screen, Buffer, Tests[Index].Name);
    }
    EndTest(&Screen, Start, "tearing");
}

/* A signal behind the flips in their context comes once the flips are in the queue of the source */
static void WaitForQueuedFlips(SCREEN *Screen)
{
    D3DKMT_CREATESYNCHRONIZATIONOBJECT2 Create = {0};
    D3DKMT_SIGNALSYNCHRONIZATIONOBJECT2 Signal = {0};
    D3DKMT_DESTROYSYNCHRONIZATIONOBJECT Destroy;
    HANDLE Event = CreateEventW(NULL, FALSE, FALSE, NULL);
    NTSTATUS Status;

    Create.hDevice = Screen->Client.Device;
    Create.Info.Type = D3DDDI_CPU_NOTIFICATION;
    Create.Info.CPUNotification.Event = Event;
    Status = D3DKMTCreateSynchronizationObject2(&Create);
    ok(Status == STATUS_SUCCESS, "D3DKMTCreateSynchronizationObject2 failed: %08lx\n", Status);
    Signal.hContext = Screen->Client.Context;
    Signal.ObjectCount = 1;
    Signal.ObjectHandleArray[0] = Create.hSyncObject;
    Status = D3DKMTSignalSynchronizationObject2(&Signal);
    ok(Status == STATUS_SUCCESS, "D3DKMTSignalSynchronizationObject2 failed: %08lx\n", Status);
    if (Status == STATUS_SUCCESS)
        WaitForSingleObject(Event, INFINITE);
    Destroy.hSyncObject = Create.hSyncObject;
    Status = D3DKMTDestroySynchronizationObject(&Destroy);
    ok(Status == STATUS_SUCCESS, "D3DKMTDestroySynchronizationObject failed: %08lx\n", Status);
    CloseHandle(Event);
}

/* Of the flips at interval 0 that wait for the same vertical blank only the last one is shown */
static void test_replaced_flips(const GPU *Gpu, BOOL TrueImmediate)
{
    const char *Name = TrueImmediate ? "flips that may tear" : "flips that may not tear";
    ULONG Before = TrueImmediate ? 3 : 1, Total = TrueImmediate ? 3 : 2, Count, Latched;
    LONG64 First, Start = GpuMark(Gpu);
    NTSTATUS Status = STATUS_SUCCESS;
    SCREEN Screen;
    CALLS Calls;

    if (!CreateScreen(&Screen, Gpu, 0, 1024, 768))
        return;
    if (!ShowScreen(&Screen))
        return;
    CheckPicture(&Screen, 0, "after the first flip");
    First = GpuMark(Gpu);
    Latched = ReadHead(&Screen, TESTGPU_HEAD_LATCHED);
    for (Count = 1; Count <= 3 && Status == STATUS_SUCCESS; Count++)
    {
        Status = FlipPlane(&Screen, Count % BUFFERS, D3DDDI_FLIPINTERVAL_IMMEDIATE, TrueImmediate);
        ok(Status == STATUS_SUCCESS, "%s: flip %lu failed: %08lx\n", Name, Count, Status);
        if ((TrueImmediate || Count == 1) && Status == STATUS_SUCCESS)
        {
            WaitForCall(Gpu, &Calls, First, TestGpuSetVidPnSourceAddressMpo3, Count - 1);
            FreeCalls(&Calls);
        }
    }
    if (Status == STATUS_SUCCESS)
    {
        WaitForQueuedFlips(&Screen);
        WaitForCall(Gpu, &Calls, First, TestGpuSetVidPnSourceAddressMpo3, Before - 1);
        Count = CountCalls(&Calls, TestGpuSetVidPnSourceAddressMpo3);
        ok(Count == Before, "%s: %lu flips reach the driver before the blank\n", Name, Count);
        FreeCalls(&Calls);
        CheckPicture(&Screen, 0, Name);
        /* With work behind a flip Windows 11 answers no driver call until the flip is shown */
        WriteHead(&Screen, TESTGPU_HEAD_AUTO_STEP, Total - Before);
        Step(&Screen);
        /* The present statistics of Windows 11 may need one more blank to count the last flip */
        while (ReadHead(&Screen, TESTGPU_HEAD_LATCHED) - Latched < Total)
            SwitchToThread();
        CheckPicture(&Screen, 0, Name);
        Latched = ReadHead(&Screen, TESTGPU_HEAD_LATCHED) - Latched;
        ok(Latched == Total, "%s: the monitor shows %lu of them\n", Name, Latched);
        Calls = GpuCalls(Gpu, First);
        Count = CountCalls(&Calls, TestGpuSetVidPnSourceAddressMpo3);
        ok(Count == Total, "%s: %lu flips reach the driver\n", Name, Count);
        FreeCalls(&Calls);
    }
    EndTest(&Screen, Start, Name);
}

static NTSTATUS FlipEither(SCREEN *Screen, BOOL Plane, ULONG Buffer, ULONG Interval)
{
    if (Plane)
        return FlipPlane(Screen, Buffer, (D3DDDI_FLIPINTERVAL_TYPE)Interval, FALSE);
    return Flip(Screen, Buffer, (D3DDDI_FLIPINTERVAL_TYPE)Interval);
}

static ULONG BlankOfLatch(const SCREEN *Screen, ULONG Latched)
{
    while ((LONG)(ReadHead(Screen, TESTGPU_HEAD_LATCHED) - Latched) < 0)
        SwitchToThread();
    WriteHead(Screen, TESTGPU_HEAD_LATCH_BLANK, Latched);
    return ReadHead(Screen, TESTGPU_HEAD_LATCH_BLANK);
}

static void test_intervals(const GPU *Gpu, BOOL Plane)
{
    static const ULONG Refused[] = {5, 6, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF};
    const char *Name = Plane ? "a plane" : "a present";
    ULONG Index, Interval, Latched, Count, Blanks[7], Buffer = 0;
    LONG64 First, Start = GpuMark(Gpu);
    NTSTATUS Status;
    SCREEN Screen;
    CALLS Calls;

    if (!CreateScreen(&Screen, Gpu, 0, 1024, 768))
        return;
    if (!ShowScreen(&Screen))
        return;
    /* Windows 11 counts the interval by the refresh rate of the mode, so the monitor keeps to it */
    WriteHead(&Screen, TESTGPU_HEAD_CONTROL, ReadHead(&Screen, TESTGPU_HEAD_CONTROL) & ~TESTGPU_CONTROL_MANUAL);
    for (Interval = 1; Interval <= 4; Interval++)
    {
        const ULONG Intervals[] = {1, Interval, Interval, 1, Interval, 0, 1};
        ULONG Held;

        Latched = ReadHead(&Screen, TESTGPU_HEAD_LATCHED);
        for (Index = 0; Index < ARRAYSIZE(Intervals); Index++)
        {
            /* Of the planes at interval 0 only the newest is shown */
            if (Plane && Intervals[Index] == 0)
                break;
            Buffer = (Buffer + 1) % BUFFERS;
            Status = FlipEither(&Screen, Plane, Buffer, Intervals[Index]);
            if (Plane && Intervals[Index] > 1)
                ok(Status == STATUS_INVALID_PARAMETER, "%s at interval %lu returned %08lx\n", Name, Interval, Status);
            else
                ok(Status == STATUS_SUCCESS, "%s, flip %lu at interval %lu failed: %08lx\n", Name, Index, Interval, Status);
            if (Status != STATUS_SUCCESS)
                break;
        }
        if (Status != STATUS_SUCCESS)
            Screen.PresentCount--;
        for (Count = 0; Count < Index; Count++)
            Blanks[Count] = BlankOfLatch(&Screen, Latched + Count + 1);
        for (Count = 1; Count < Index; Count++)
        {
            /* A flip is held for its own interval, unless the next one is immediate */
            Held = Intervals[Count] == 0 ? 0 : max(Intervals[Count - 1], 1);
            ok(Blanks[Count] - Blanks[Count - 1] >= Held, "%s at interval %lu is shown %lu blanks after one at %lu\n", Name,
               Intervals[Count], Blanks[Count] - Blanks[Count - 1], Intervals[Count - 1]);
        }
    }
    while (PresentStats(&Screen).PresentCount != Screen.PresentCount)
        SwitchToThread();
    WriteHead(&Screen, TESTGPU_HEAD_CONTROL, ReadHead(&Screen, TESTGPU_HEAD_CONTROL) | TESTGPU_CONTROL_MANUAL);
    if (!Plane)
    {
        for (Index = 0; Index < 2; Index++)
        {
            First = GpuMark(Gpu);
            Buffer = (Buffer + 1) % BUFFERS;
            Status = Flip(&Screen, Buffer, Index == 0 ? D3DDDI_FLIPINTERVAL_FOUR : D3DDDI_FLIPINTERVAL_IMMEDIATE);
            ok(Status == STATUS_SUCCESS, "Flip %lu on the stepped monitor failed: %08lx\n", Index, Status);
            WaitForCall(Gpu, &Calls, First, TestGpuSetVidPnSourceAddressMpo3, 0);
            FreeCalls(&Calls);
            if (Index == 0)
                StepToFlip(&Screen);
        }
        CheckPicture(&Screen, Buffer, "an immediate flip after one at interval 4");
    }
    for (Index = 0; Index < ARRAYSIZE(Refused); Index++)
    {
        Status = FlipEither(&Screen, Plane, 1, Refused[Index]);
        ok(Status == STATUS_INVALID_PARAMETER, "%s at interval %lx returned %08lx\n", Name, Refused[Index], Status);
        if (Status != STATUS_SUCCESS)
            Screen.PresentCount--;
    }
    EndTest(&Screen, Start, Name);
}

static void test_replacing_flips(const GPU *Gpu)
{
    static const struct
    {
        ULONG Intervals[2];
        BOOL PresentLast;
    } Tests[] = {{{0, 0}}, {{0, 1}}, {{1, 0}}, {{1, 1}}, {{0, 1}, TRUE}, {{1, 1}, TRUE}};
    ULONG Test, Index, Buffer = 0, Latched, Total;
    LONG64 First, Start = GpuMark(Gpu);
    NTSTATUS Status;
    SCREEN Screen;
    CALLS Calls;

    if (!CreateScreen(&Screen, Gpu, 0, 1024, 768))
        return;
    if (!ShowScreen(&Screen))
        return;
    for (Test = 0; Test < ARRAYSIZE(Tests); Test++)
    {
        Latched = ReadHead(&Screen, TESTGPU_HEAD_LATCHED);
        First = GpuMark(Gpu);
        Buffer = (Buffer + 1) % BUFFERS;
        Status = FlipPlane(&Screen, Buffer, D3DDDI_FLIPINTERVAL_ONE, FALSE);
        ok(Status == STATUS_SUCCESS, "The plane to wait for failed: %08lx\n", Status);
        WaitForCall(Gpu, &Calls, First, TestGpuSetVidPnSourceAddressMpo3, 0);
        FreeCalls(&Calls);
        for (Index = 0; Index < 2; Index++)
        {
            Buffer = (Buffer + 1) % BUFFERS;
            Status = FlipEither(&Screen, Index == 0 || !Tests[Test].PresentLast, Buffer, Tests[Test].Intervals[Index]);
            ok(Status == STATUS_SUCCESS, "Plane %lu at interval %lu failed: %08lx\n", Index, Tests[Test].Intervals[Index], Status);
        }
        WaitForQueuedFlips(&Screen);
        WriteHead(&Screen, TESTGPU_HEAD_CONTROL, ReadHead(&Screen, TESTGPU_HEAD_CONTROL) & ~TESTGPU_CONTROL_MANUAL);
        while (ReadHead(&Screen, TESTGPU_HEAD_LATCHED) == Latched || Shown(&Screen) != (LONG)Buffer)
            SwitchToThread();
        while (PresentStats(&Screen).PresentCount != Screen.PresentCount)
            SwitchToThread();
        WriteHead(&Screen, TESTGPU_HEAD_CONTROL, ReadHead(&Screen, TESTGPU_HEAD_CONTROL) | TESTGPU_CONTROL_MANUAL);
        Total = ReadHead(&Screen, TESTGPU_HEAD_LATCHED) - Latched;
        /* A plane at interval 0 gives way to whatever is queued behind it */
        ok(Total == (Tests[Test].Intervals[0] == 0 ? 2 : 3), "a plane at interval %lu and a %s at %lu behind a waiting plane: %lu shown\n",
           Tests[Test].Intervals[0], Tests[Test].PresentLast ? "present" : "plane", Tests[Test].Intervals[1], Total);
        Calls = GpuCalls(Gpu, First);
        ok(CountCalls(&Calls, TestGpuSetVidPnSourceAddressMpo3) == Total, "%lu planes reach the driver, %lu the monitor\n",
           CountCalls(&Calls, TestGpuSetVidPnSourceAddressMpo3), Total);
        FreeCalls(&Calls);
    }
    EndTest(&Screen, Start, "replacing flips");
}

START_TEST(intervals)
{
    GPU Gpu;

    if (!OpenHead(&Gpu))
        return;
    if (GpuMap(&Gpu))
    {
        Connect(&Gpu, 0);
        WaitForPicture(&Gpu, 0);
        test_intervals(&Gpu, FALSE);
        test_intervals(&Gpu, TRUE);
        test_replacing_flips(&Gpu);
    }
    GpuClose(&Gpu);
}

static void test_present_counts(const GPU *Gpu)
{
    static const struct
    {
        UINT Count;
        BOOL Valid;
    } Tests[] = {{10, TRUE}, {77, FALSE}, {5, TRUE}, {0xFFFFFFFF, TRUE}, {0, TRUE}, {3, TRUE}};
    LONG64 Start = GpuMark(Gpu);
    D3DKMT_PRESENT Args;
    UINT Before, Count;
    NTSTATUS Status;
    SCREEN Screen;
    ULONG Test;

    if (!CreateScreen(&Screen, Gpu, 0, 1024, 768) || !ShowScreen(&Screen))
        return;
    WriteHead(&Screen, TESTGPU_HEAD_CONTROL, ReadHead(&Screen, TESTGPU_HEAD_CONTROL) & ~TESTGPU_CONTROL_MANUAL);
    for (Test = 0; Test < ARRAYSIZE(Tests); Test++)
    {
        Before = PresentStats(&Screen).PresentCount;
        ZeroMemory(&Args, sizeof(Args));
        Args.hContext = Screen.Client.Context;
        Args.hWindow = GetDesktopWindow();
        Args.hSource = Screen.Primary[(Test + 1) % BUFFERS];
        Args.FlipInterval = D3DDDI_FLIPINTERVAL_ONE;
        Args.PresentCount = Tests[Test].Count;
        Args.Flags.Flip = 1;
        Args.Flags.PresentCountValid = Tests[Test].Valid;
        Status = D3DKMTPresent(&Args);
        ok(Status == STATUS_SUCCESS, "Present %u failed: %08lx\n", Tests[Test].Count, Status);
        if (Status != STATUS_SUCCESS)
            break;
        while ((Count = PresentStats(&Screen).PresentCount) == Before)
            SwitchToThread();
        ok(Count == (Tests[Test].Valid ? Tests[Test].Count : 0), "present %u (valid %d) counts as %u\n", Tests[Test].Count, Tests[Test].Valid, Count);
    }
    EndTest(&Screen, Start, "present counts");
}

static DWORD WINAPI ReleaseSource(PVOID Context)
{
    SCREEN *Screen = Context;

    return SetOwner(&Screen->Client, Screen->Head, D3DKMT_VIDPNSOURCEOWNER_UNOWNED);
}

static BOOL ThreadWaits(DWORD ThreadId)
{
    ULONG Size = 0x40000, Index;
    SYSTEM_PROCESS_INFORMATION *Processes = NULL, *Process;
    SYSTEM_THREAD_INFORMATION *Threads;
    BOOL Waits = FALSE;
    NTSTATUS Status;

    do
    {
        free(Processes);
        Size *= 2;
        Processes = malloc(Size);
        Status = NtQuerySystemInformation(SystemProcessInformation, Processes, Size, NULL);
    } while (Status == STATUS_INFO_LENGTH_MISMATCH);
    ok(Status == STATUS_SUCCESS, "NtQuerySystemInformation failed: %08lx\n", Status);
    for (Process = Processes; Status == STATUS_SUCCESS; Process = (PVOID)((BYTE *)Process + Process->NextEntryOffset))
    {
        Threads = (PVOID)(Process + 1);
        for (Index = 0; Index < *(ULONG *)Process->Reserved1; Index++)
        {
            if (Threads[Index].ClientId.UniqueThread == ULongToHandle(ThreadId))
                Waits = Threads[Index].ThreadState == THREAD_STATE_WAITING;
        }
        if (Process->NextEntryOffset == 0)
            break;
    }
    free(Processes);
    return Waits;
}

/* A device that gives its source back loses the flips the driver has not seen, not its health */
static void test_abandoned_flips(const GPU *Gpu, ULONG Flips)
{
    LONG64 First, Start = GpuMark(Gpu);
    ULONG Index, Latched, Shown;
    DWORD ThreadId, Code;
    NTSTATUS Status;
    HANDLE Thread;
    SCREEN Screen;
    CALLS Calls;

    if (!CreateScreen(&Screen, Gpu, 0, 1024, 768) || !ShowScreen(&Screen))
        return;
    First = GpuMark(Gpu);
    Latched = ReadHead(&Screen, TESTGPU_HEAD_LATCHED);
    for (Index = 1; Index <= Flips; Index++)
    {
        Status = Flip(&Screen, Index % BUFFERS, D3DDDI_FLIPINTERVAL_ONE);
        ok(Status == STATUS_SUCCESS, "Flip %lu failed: %08lx\n", Index, Status);
    }
    WaitForCall(Gpu, &Calls, First, TestGpuSetVidPnSourceAddressMpo3, 0);
    FreeCalls(&Calls);
    WaitForQueuedFlips(&Screen);
    Thread = CreateThread(NULL, 0, ReleaseSource, &Screen, 0, &ThreadId);
    while (!ThreadWaits(ThreadId) && WaitForSingleObject(Thread, 0) == WAIT_TIMEOUT)
        SwitchToThread();
    ok(WaitForSingleObject(Thread, 0) == WAIT_TIMEOUT, "%lu flips: the source is given back before its flip is shown\n", Flips);
    WriteHead(&Screen, TESTGPU_HEAD_CONTROL, ReadHead(&Screen, TESTGPU_HEAD_CONTROL) & ~TESTGPU_CONTROL_MANUAL);
    WaitForSingleObject(Thread, INFINITE);
    GetExitCodeThread(Thread, &Code);
    CloseHandle(Thread);
    ok(Code == STATUS_SUCCESS, "%lu flips: giving the source back failed: %08lx\n", Flips, Code);
    Status = WaitForIdle(&Screen.Client);
    ok(Status == STATUS_SUCCESS, "%lu flips: D3DKMTWaitForIdle failed: %08lx\n", Flips, Status);
    ok(DeviceState(&Screen.Client) == D3DKMT_DEVICEEXECUTION_ACTIVE, "%lu flips: the device is in state %d\n", Flips, DeviceState(&Screen.Client));
    Calls = GpuCalls(Gpu, First);
    Shown = CountCalls(&Calls, TestGpuSetVidPnSourceAddressMpo3);
    FreeCalls(&Calls);
    ok(Shown == 1, "%lu flips: %lu reach the driver\n", Flips, Shown);
    ok(ReadHead(&Screen, TESTGPU_HEAD_LATCHED) - Latched == Shown, "%lu flips: %lu shown\n", Flips, ReadHead(&Screen, TESTGPU_HEAD_LATCHED) - Latched);
    ok(PresentStats(&Screen).PresentCount == Screen.PresentCount - Flips + Shown, "%lu flips: present %u of %u counts\n", Flips,
       PresentStats(&Screen).PresentCount, Screen.PresentCount);
    QueueFill(&Screen.Client, Screen.Primary[0], 0, 4096, 1);
    Status = Submit(&Screen.Client);
    ok(Status == STATUS_SUCCESS, "%lu flips: rendering failed: %08lx\n", Flips, Status);
    Status = Flip(&Screen, 0, D3DDDI_FLIPINTERVAL_ONE);
    ok(Status == STATUS_GRAPHICS_NOT_EXCLUSIVE_MODE_OWNER, "%lu flips: a flip without the source: %08lx\n", Flips, Status);
    Status = SetOwner(&Screen.Client, 0, D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVE);
    ok(Status == STATUS_SUCCESS, "%lu flips: taking the source again failed: %08lx\n", Flips, Status);
    Status = SetMode(&Screen, Screen.Primary[2]);
    ok(Status == STATUS_SUCCESS, "%lu flips: D3DKMTSetDisplayMode failed: %08lx\n", Flips, Status);
    Status = Flip(&Screen, 1, D3DDDI_FLIPINTERVAL_ONE);
    ok(Status == STATUS_SUCCESS, "%lu flips: the flip after taking the source again failed: %08lx\n", Flips, Status);
    while (PresentStats(&Screen).PresentCount != Screen.PresentCount && DeviceState(&Screen.Client) == D3DKMT_DEVICEEXECUTION_ACTIVE)
        SwitchToThread();
    EndTest(&Screen, Start, "abandoned flips");
}

START_TEST(abandoned)
{
    GPU Gpu;

    if (!OpenHead(&Gpu))
        return;
    if (GpuMap(&Gpu))
    {
        Connect(&Gpu, 0);
        WaitForPicture(&Gpu, 0);
        test_present_counts(&Gpu);
        test_abandoned_flips(&Gpu, 1);
        test_abandoned_flips(&Gpu, 2);
        test_abandoned_flips(&Gpu, 3);
    }
    GpuClose(&Gpu);
}

START_TEST(tearing)
{
    GPU Gpu;

    if (!OpenHead(&Gpu))
        return;
    /* Windows 11 can hold the escape back that would show a flip */
    if (GpuMap(&Gpu))
    {
        test_tearing(&Gpu);
        test_replaced_flips(&Gpu, FALSE);
        test_replaced_flips(&Gpu, TRUE);
    }
    GpuClose(&Gpu);
}
