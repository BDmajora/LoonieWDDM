/*
 * PROJECT:     LiberNT WDDM tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tests that the test GPU can be disabled and enabled while programs use it
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "gpu.h"
#include <initguid.h>
#include <devguid.h>
#include <setupapi.h>
#include <cfgmgr32.h>

#define SIZE 0x10000

BOOL FindDevice(DEVINST *Device)
{
    HDEVINFO Devices = SetupDiGetClassDevsW(NULL, L"PCI", NULL, DIGCF_ALLCLASSES | DIGCF_PRESENT);
    SP_DEVINFO_DATA Data = {sizeof(Data)};
    WCHAR Id[MAX_DEVICE_ID_LEN];
    BOOL Found = FALSE;
    ULONG Index;

    for (Index = 0; !Found && SetupDiEnumDeviceInfo(Devices, Index, &Data); Index++)
    {
        if (!SetupDiGetDeviceInstanceIdW(Devices, &Data, Id, ARRAYSIZE(Id), NULL))
            continue;
        CharUpperW(Id);
        Found = wcsstr(Id, L"VEN_1234&DEV_4C57") != NULL;
        *Device = Data.DevInst;
    }
    SetupDiDestroyDeviceInfoList(Devices);
    return Found;
}

static void CheckState(DEVINST Device, BOOL Running, const char *When)
{
    ULONG Flags = 0, Problem = 0;
    CONFIGRET Result = CM_Get_DevNode_Status(&Flags, &Problem, Device, 0);

    ok(Result == CR_SUCCESS, "%s: CM_Get_DevNode_Status failed: %lu\n", When, Result);
    ok(!(Flags & DN_STARTED) == !Running, "%s: flags %lx problem %lu\n", When, Flags, Problem);
    ok(Problem == (Running ? 0 : CM_PROB_DISABLED), "%s: problem %lu\n", When, Problem);
}

void SwitchDevice(DEVINST Device, BOOL Enable)
{
    CONFIGRET Result = Enable ? CM_Enable_DevNode(Device, 0) : CM_Disable_DevNode(Device, 0);

    ok(Result == CR_SUCCESS, "%s the GPU failed: %lu\n", Enable ? "Enabling" : "Disabling", Result);
    CheckState(Device, Enable, Enable ? "enabled" : "disabled");
}

void RenderAndCheck(CLIENT *Client, const char *When)
{
    D3DKMT_HANDLE Memory = CreateMemory(Client, SIZE);
    NTSTATUS Status = MakeResident(Client, Memory);
    ULONG *Data, Index, Wrong = 0;

    ok(Status == STATUS_SUCCESS, "%s: making memory resident failed: %08lx\n", When, Status);
    QueueFill(Client, Memory, 0, SIZE, 0x12345678);
    Status = Submit(Client);
    ok(Status == STATUS_SUCCESS, "%s: rendering failed: %08lx\n", When, Status);
    Status = WaitForIdle(Client);
    ok(Status == STATUS_SUCCESS, "%s: waiting for idle failed: %08lx\n", When, Status);
    Data = LockMemory(Client, Memory);
    ok(Data != NULL, "%s: locking failed\n", When);
    for (Index = 0; Data && Index < SIZE / 4; Index++)
        Wrong += Data[Index] != 0x12345678;
    ok(Wrong == 0, "%s: %lu wrong values\n", When, Wrong);
    if (Data)
        UnlockMemory(Client, Memory);
    DestroyMemory(Client, Memory);
}

typedef struct _STALE
{
    CLIENT Client;
    D3DKMT_HANDLE Memory, Mutex, Fence, SecondDevice;
    D3DKMT_HANDLE SecondAdapter, SecondContext;
    BOOL HwQueues;
} STALE;

#define EXPECT(Call, Expected) \
    do \
    { \
        NTSTATUS Result_ = (Call); \
        ok(Result_ == (Expected), "%s returned %08lx, expected %08lx\n", #Call, Result_, (NTSTATUS)(Expected)); \
    } while (0)

static BOOL Prepare(STALE *Stale, const GPU *Gpu)
{
    D3DKMT_OPENADAPTERFROMLUID Open = {Gpu->Luid};
    D3DKMT_CREATESYNCHRONIZATIONOBJECT2 Sync = {0};
    D3DKMT_CREATEDEVICE Device = {{0}};
    D3DKMT_CREATECONTEXT Context = {0};
    NTSTATUS Status;

    ZeroMemory(Stale, sizeof(*Stale));
    Stale->HwQueues = SchedulesInHardware(Gpu);
    if (!CreateClient(&Stale->Client, Gpu, 0))
        return FALSE;
    RenderAndCheck(&Stale->Client, "before");
    Stale->Memory = CreateMemory(&Stale->Client, SIZE);
    Status = MakeResident(&Stale->Client, Stale->Memory);
    ok(Status == STATUS_SUCCESS, "Making memory resident failed: %08lx\n", Status);
    Sync.hDevice = Stale->Client.Device;
    Sync.Info.Type = D3DDDI_SYNCHRONIZATION_MUTEX;
    Sync.Info.SynchronizationMutex.InitialState = TRUE;
    Status = D3DKMTCreateSynchronizationObject2(&Sync);
    ok(Status == STATUS_SUCCESS, "Creating a mutex failed: %08lx\n", Status);
    Stale->Mutex = Sync.hSyncObject;
    ZeroMemory(&Sync, sizeof(Sync));
    Sync.hDevice = Stale->Client.Device;
    Sync.Info.Type = D3DDDI_FENCE;
    Status = D3DKMTCreateSynchronizationObject2(&Sync);
    ok(Status == STATUS_SUCCESS, "Creating a fence failed: %08lx\n", Status);
    Stale->Fence = Sync.hSyncObject;
    Status = D3DKMTOpenAdapterFromLuid(&Open);
    ok(Status == STATUS_SUCCESS, "Opening the adapter again failed: %08lx\n", Status);
    Stale->SecondAdapter = Open.hAdapter;
    Device.hAdapter = Open.hAdapter;
    Status = D3DKMTCreateDevice(&Device);
    ok(Status == STATUS_SUCCESS, "Creating a second device failed: %08lx\n", Status);
    Context.hDevice = Device.hDevice;
    Context.ClientHint = D3DKMT_CLIENTHINT_DX9;
    Stale->SecondDevice = Context.hDevice = Device.hDevice;
    Status = D3DKMTCreateContext(&Context);
    ok(Status == (Stale->HwQueues ? STATUS_UNSUCCESSFUL : STATUS_SUCCESS), "Creating a second context returned %08lx\n", Status);
    Stale->SecondContext = Context.hContext;
    return TRUE;
}

static void test_stale_handles(STALE *Stale)
{
    CLIENT *Client = &Stale->Client;
    D3DKMT_HANDLE Adapter = Client->Gpu->Adapter;
    D3DKMT_CREATEDEVICE CreateDevice = {{0}};
    D3DKMT_GETDEVICESTATE State = {0};
    TESTGPU_ESCAPE Escape = {0};
    D3DKMT_DRIVERVERSION Version;
    D3DKMT_ADAPTERTYPE Type;
    D3DKMT_QUERYADAPTERINFO Info = {0};
    D3DKMT_GETDISPLAYMODELIST Modes = {0};
    D3DKMT_CREATEALLOCATION CreateAllocation = {0};
    D3DKMT_CREATECONTEXT CreateContext = {0};
    D3DKMT_CREATESYNCHRONIZATIONOBJECT2 CreateSync = {0};
    D3DKMT_DESTROYSYNCHRONIZATIONOBJECT DestroySync = {0};
    D3DKMT_SIGNALSYNCHRONIZATIONOBJECT2 Signal = {0};
    D3DKMT_WAITFORSYNCHRONIZATIONOBJECT2 Wait = {0};
    D3DKMT_RENDER RenderArgs = {0};
    D3DKMT_PRESENT Present = {0};
    D3DKMT_LOCK Lock = {0};
    D3DKMT_UNLOCK Unlock = {0};
    D3DKMT_FLUSHHEAPTRANSITIONS Flush = {Adapter};
    D3DKMT_SETALLOCATIONPRIORITY Priority = {0};
    D3DKMT_QUERYALLOCATIONRESIDENCY Residency = {0};
    D3DKMT_ALLOCATIONRESIDENCYSTATUS ResidencyStatus;
    D3DKMT_SETCONTEXTSCHEDULINGPRIORITY SetPriority = {Client->Context, 1};
    D3DKMT_GETCONTEXTSCHEDULINGPRIORITY GetPriority = {Client->Context};
    D3DKMT_WAITFORVERTICALBLANKEVENT VBlank = {Adapter, Client->Device, 0};
    D3DKMT_GETSCANLINE ScanLine = {Adapter, 0};
    D3DKMT_CHECKMONITORPOWERSTATE Power = {Adapter, 0};
    D3DKMT_CHECKOCCLUSION Occlusion = {GetDesktopWindow()};
    D3DKMT_SETVIDPNSOURCEOWNER Owner = {0};
    D3DKMT_VIDPNSOURCEOWNER_TYPE OwnerType = D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVE;
    D3DDDI_VIDEO_PRESENT_SOURCE_ID Source = 0;
    D3DKMT_QUERYVIDEOMEMORYINFO Memory = {0};
    D3DKMT_QUERYSTATISTICS Statistics = {0};
    D3DKMT_INVALIDATEACTIVEVIDPN Invalidate = {Adapter};
    D3DKMT_POLLDISPLAYCHILDREN Poll = {Adapter};
    D3DKMT_OPENADAPTERFROMLUID Open = {Client->Gpu->Luid};
    D3DKMT_DESTROYALLOCATION DestroyAllocation = {0};
    D3DKMT_DESTROYCONTEXT DestroyContext = {Client->Context};
    D3DKMT_DESTROYDEVICE DestroyDevice = {Client->Device};
    D3DKMT_CLOSEADAPTER Close = {Stale->SecondAdapter};
    UINT PriorityValue = D3DDDI_ALLOCATIONPRIORITY_NORMAL;
    D3DKMT_HANDLE Unknown = 0x7FFFFFC0;

    Escape.Operation = TESTGPU_ESCAPE_READ;
    EXPECT(GpuEscape(Adapter, &Escape, sizeof(Escape)), STATUS_DEVICE_REMOVED);
    Info.hAdapter = Adapter;
    Info.Type = KMTQAITYPE_DRIVERVERSION;
    Info.pPrivateDriverData = &Version;
    Info.PrivateDriverDataSize = sizeof(Version);
    EXPECT(D3DKMTQueryAdapterInfo(&Info), STATUS_DEVICE_REMOVED);
    Info.Type = KMTQAITYPE_ADAPTERTYPE;
    Info.pPrivateDriverData = &Type;
    Info.PrivateDriverDataSize = sizeof(Type);
    EXPECT(D3DKMTQueryAdapterInfo(&Info), STATUS_DEVICE_REMOVED);
    Modes.hAdapter = Adapter;
    EXPECT(D3DKMTGetDisplayModeList(&Modes), STATUS_DEVICE_REMOVED);
    CreateDevice.hAdapter = Adapter;
    EXPECT(D3DKMTCreateDevice(&CreateDevice), STATUS_DEVICE_REMOVED);
    EXPECT(D3DKMTFlushHeapTransitions(&Flush), STATUS_SUCCESS);
    EXPECT(D3DKMTWaitForVerticalBlankEvent(&VBlank), STATUS_DEVICE_REMOVED);
    EXPECT(D3DKMTGetScanLine(&ScanLine), STATUS_DEVICE_REMOVED);
    EXPECT(D3DKMTCheckMonitorPowerState(&Power), STATUS_DEVICE_REMOVED);
    EXPECT(D3DKMTCheckOcclusion(&Occlusion), STATUS_SUCCESS);
    EXPECT(D3DKMTInvalidateActiveVidPn(&Invalidate), STATUS_DEVICE_REMOVED);
    EXPECT(D3DKMTPollDisplayChildren(&Poll), STATUS_DEVICE_REMOVED);
    Memory.hAdapter = Adapter;
    EXPECT(D3DKMTQueryVideoMemoryInfo(&Memory), STATUS_DEVICE_REMOVED);
    Statistics.Type = D3DKMT_QUERYSTATISTICS_ADAPTER;
    Statistics.AdapterLuid = Client->Gpu->Luid;
    EXPECT(D3DKMTQueryStatistics(&Statistics), STATUS_INVALID_PARAMETER);
    EXPECT(D3DKMTOpenAdapterFromLuid(&Open), STATUS_INVALID_PARAMETER);

    State.hDevice = Client->Device;
    State.StateType = D3DKMT_DEVICESTATE_EXECUTION;
    EXPECT(D3DKMTGetDeviceState(&State), STATUS_SUCCESS);
    ok(State.ExecutionState == D3DKMT_DEVICEEXECUTION_STOPPED, "The device state is %d\n", State.ExecutionState);
    State.StateType = D3DKMT_DEVICESTATE_PRESENT;
    EXPECT(D3DKMTGetDeviceState(&State), STATUS_DEVICE_REMOVED);
    State.StateType = D3DKMT_DEVICESTATE_RESET;
    EXPECT(D3DKMTGetDeviceState(&State), STATUS_SUCCESS);
    State.StateType = D3DKMT_DEVICESTATE_PAGE_FAULT;
    EXPECT(D3DKMTGetDeviceState(&State), STATUS_DEVICE_REMOVED);
    CreateContext.hDevice = Client->Device;
    CreateContext.EngineAffinity = 1;
    CreateContext.ClientHint = D3DKMT_CLIENTHINT_DX9;
    EXPECT(D3DKMTCreateContext(&CreateContext), STATUS_INVALID_PARAMETER);
    if (Client->PagingQueue)
    {
        D3DKMT_CREATECONTEXTVIRTUAL Virtual = {0};

        Virtual.hDevice = Client->Device;
        Virtual.EngineAffinity = 1;
        Virtual.ClientHint = D3DKMT_CLIENTHINT_DX12;
        EXPECT(D3DKMTCreateContextVirtual(&Virtual), STATUS_INVALID_PARAMETER);
    }
    CreateAllocation.hDevice = Client->Device;
    EXPECT(D3DKMTCreateAllocation(&CreateAllocation), STATUS_INVALID_PARAMETER);
    {
        TESTGPU_ALLOCATION_DATA Data = {0};
        D3DDDI_ALLOCATIONINFO AllocationInfo = {0};
        D3DKMT_EVICT EvictArgs = {0};
        D3DKMT_CREATEPAGINGQUEUE PagingQueue = {0};
        D3DDDI_DESTROYPAGINGQUEUE DestroyQueue = {0};
        D3DDDI_MAKERESIDENT Resident = {0};
        D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMCPU CpuSignal = {0};
        D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU CpuWait = {0};
        D3DKMT_OFFERALLOCATIONS Offer = {0};
        UINT64 Value = 1;

        Data.Size = SIZE;
        AllocationInfo.pPrivateDriverData = &Data;
        AllocationInfo.PrivateDriverDataSize = sizeof(Data);
        CreateAllocation.NumAllocations = 1;
        CreateAllocation.pAllocationInfo = &AllocationInfo;
        EXPECT(D3DKMTCreateAllocation(&CreateAllocation), STATUS_DEVICE_REMOVED);
        EvictArgs.hDevice = Client->Device;
        EvictArgs.NumAllocations = 1;
        EvictArgs.AllocationList = &Stale->Memory;
        EXPECT(D3DKMTEvict(&EvictArgs), STATUS_DEVICE_REMOVED);
        PagingQueue.hDevice = Client->Device;
        EXPECT(D3DKMTCreatePagingQueue(&PagingQueue), STATUS_DEVICE_REMOVED);
        Offer.hDevice = Client->Device;
        Offer.HandleList = &Stale->Memory;
        Offer.NumAllocations = 1;
        Offer.Priority = D3DKMT_OFFER_PRIORITY_NORMAL;
        EXPECT(D3DKMTOfferAllocations(&Offer), STATUS_DEVICE_REMOVED);
        if (Client->PagingQueue)
        {
            Resident.hPagingQueue = Client->PagingQueue;
            Resident.NumAllocations = 1;
            Resident.AllocationList = &Stale->Memory;
            EXPECT(D3DKMTMakeResident(&Resident), STATUS_DEVICE_REMOVED);
            CpuSignal.hDevice = CpuWait.hDevice = Client->Device;
            CpuSignal.ObjectCount = CpuWait.ObjectCount = 1;
            CpuSignal.ObjectHandleArray = CpuWait.ObjectHandleArray = &Client->PagingFence;
            CpuSignal.FenceValueArray = CpuWait.FenceValueArray = &Value;
            EXPECT(D3DKMTSignalSynchronizationObjectFromCpu(&CpuSignal), STATUS_DEVICE_REMOVED);
            EXPECT(D3DKMTWaitForSynchronizationObjectFromCpu(&CpuWait), STATUS_DEVICE_REMOVED);
            DestroyQueue.hPagingQueue = Client->PagingQueue;
            EXPECT(D3DKMTDestroyPagingQueue(&DestroyQueue), STATUS_SUCCESS);
            EXPECT(D3DKMTDestroyPagingQueue(&DestroyQueue), STATUS_INVALID_PARAMETER);
        }
    }
    CreateSync.hDevice = Client->Device;
    CreateSync.Info.Type = D3DDDI_FENCE;
    EXPECT(D3DKMTCreateSynchronizationObject2(&CreateSync), STATUS_DEVICE_REMOVED);
    EXPECT(WaitForIdle(Client), STATUS_DEVICE_REMOVED);
    Owner.hDevice = Client->Device;
    Owner.pType = &OwnerType;
    Owner.pVidPnSourceId = &Source;
    Owner.VidPnSourceCount = 1;
    EXPECT(D3DKMTSetVidPnSourceOwner(&Owner), STATUS_GRAPHICS_VIDPN_SOURCE_IN_USE);
    OwnerType = D3DKMT_VIDPNSOURCEOWNER_SHARED;
    EXPECT(D3DKMTSetVidPnSourceOwner(&Owner), STATUS_GRAPHICS_VIDPN_SOURCE_IN_USE);
    Owner.VidPnSourceCount = 0;
    EXPECT(D3DKMTSetVidPnSourceOwner(&Owner), STATUS_DEVICE_REMOVED);
    Lock.hDevice = Client->Device;
    Lock.hAllocation = Stale->Memory;
    EXPECT(D3DKMTLock(&Lock), STATUS_DEVICE_REMOVED);
    Unlock.hDevice = Client->Device;
    Unlock.NumAllocations = 1;
    Unlock.phAllocations = &Stale->Memory;
    EXPECT(D3DKMTUnlock(&Unlock), STATUS_SUCCESS);
    Priority.hDevice = Client->Device;
    Priority.phAllocationList = &Stale->Memory;
    Priority.AllocationCount = 1;
    Priority.pPriorities = &PriorityValue;
    EXPECT(D3DKMTSetAllocationPriority(&Priority), STATUS_DEVICE_REMOVED);
    Residency.hDevice = Client->Device;
    Residency.phAllocationList = &Stale->Memory;
    Residency.AllocationCount = 1;
    Residency.pResidencyStatus = &ResidencyStatus;
    EXPECT(D3DKMTQueryAllocationResidency(&Residency), STATUS_DEVICE_REMOVED);

    RenderArgs.hContext = Client->Context;
    RenderArgs.CommandLength = 16;
    EXPECT(D3DKMTRender(&RenderArgs), Stale->HwQueues ? STATUS_INVALID_PARAMETER : STATUS_DEVICE_REMOVED);
    Present.hContext = Client->Context;
    Present.hWindow = GetDesktopWindow();
    Present.hSource = Stale->Memory;
    Present.Flags.Blt = 1;
    EXPECT(D3DKMTPresent(&Present), STATUS_DEVICE_REMOVED);
    EXPECT(D3DKMTSetContextSchedulingPriority(&SetPriority), STATUS_DEVICE_REMOVED);
    EXPECT(D3DKMTGetContextSchedulingPriority(&GetPriority), STATUS_DEVICE_REMOVED);
    Signal.hContext = Client->Context;
    Signal.ObjectCount = 1;
    Signal.ObjectHandleArray[0] = Stale->Fence;
    Signal.Fence.FenceValue = 1;
    EXPECT(D3DKMTSignalSynchronizationObject2(&Signal), STATUS_DEVICE_REMOVED);
    Wait.hContext = Client->Context;
    Wait.ObjectCount = 1;
    Wait.ObjectHandleArray[0] = Stale->Fence;
    Wait.Fence.FenceValue = 1;
    EXPECT(D3DKMTWaitForSynchronizationObject2(&Wait), STATUS_DEVICE_REMOVED);

    DestroyAllocation.hDevice = Client->Device;
    DestroyAllocation.phAllocationList = &Unknown;
    DestroyAllocation.AllocationCount = 1;
    EXPECT(D3DKMTDestroyAllocation(&DestroyAllocation), STATUS_INVALID_PARAMETER);
    DestroyAllocation.phAllocationList = &Stale->Memory;
    EXPECT(D3DKMTDestroyAllocation(&DestroyAllocation), STATUS_SUCCESS);
    EXPECT(D3DKMTDestroyAllocation(&DestroyAllocation), STATUS_INVALID_PARAMETER);
    DestroySync.hSyncObject = Stale->Fence;
    EXPECT(D3DKMTDestroySynchronizationObject(&DestroySync), STATUS_SUCCESS);
    EXPECT(D3DKMTDestroySynchronizationObject(&DestroySync), STATUS_INVALID_PARAMETER);
    EXPECT(D3DKMTDestroyContext(&DestroyContext), STATUS_SUCCESS);
    EXPECT(D3DKMTDestroyContext(&DestroyContext), STATUS_INVALID_PARAMETER);
    EXPECT(D3DKMTDestroyDevice(&DestroyDevice), STATUS_SUCCESS);
    EXPECT(D3DKMTDestroyDevice(&DestroyDevice), STATUS_INVALID_PARAMETER);
    DestroySync.hSyncObject = Stale->Mutex;
    EXPECT(D3DKMTDestroySynchronizationObject(&DestroySync), STATUS_SUCCESS);
    EXPECT(D3DKMTCloseAdapter(&Close), STATUS_SUCCESS);
    EXPECT(D3DKMTCloseAdapter(&Close), STATUS_INVALID_PARAMETER);
    DestroyContext.hContext = Stale->SecondContext;
    DestroyDevice.hDevice = Stale->SecondDevice;
    EXPECT(D3DKMTDestroyDevice(&DestroyDevice), STATUS_SUCCESS);
    EXPECT(D3DKMTDestroyContext(&DestroyContext), STATUS_INVALID_PARAMETER);
}

START_TEST(restart)
{
    STALE Stale;
    CLIENT Client;
    DEVINST Device;
    ULONG Round;
    CALLS Calls;
    GPU Gpu, Again;

    if (!GpuOpen(&Gpu) || !FindDevice(&Device))
    {
        skip("The test GPU has no adapter\n");
        return;
    }
    CheckState(Device, TRUE, "at first");
    for (Round = 0; Round < 3; Round++)
    {
        if (!Prepare(&Stale, &Gpu))
            break;
        SwitchDevice(Device, FALSE);
        ok(!GpuOpen(&Again), "The disabled GPU still has an adapter\n");
        test_stale_handles(&Stale);
        SwitchDevice(Device, TRUE);
        GpuClose(&Gpu);
        /* Windows brings the adapter up after the enabling returns */
        while (!GpuOpen(&Gpu))
            Sleep(1);
        if (Round == 0)
        {
            Calls = GpuCalls(&Gpu, 1);
            PrintCalls(&Calls);
            CheckCalls(&Calls);
            ok(CountCalls(&Calls, TestGpuAddDevice) == 1, "The device was added %lu times\n", CountCalls(&Calls, TestGpuAddDevice));
            ok(CountCalls(&Calls, TestGpuStartDevice) == 1, "The device was started %lu times\n", CountCalls(&Calls, TestGpuStartDevice));
            FreeCalls(&Calls);
        }
        if (!CreateClient(&Client, &Gpu, 0))
            break;
        RenderAndCheck(&Client, "after");
        DestroyClient(&Client);
        ok(GpuRead(&Gpu, TESTGPU_HEAD(0, TESTGPU_HEAD_CONTROL)) != 0xFFFFFFFF, "The registers are not there\n");
    }
    GpuClose(&Gpu);
}

static void CheckWindow(const char *When)
{
    ULONG Board, Window;
    GPU Gpu;

    if (!GpuOpen(&Gpu))
    {
        ok(FALSE, "%s: the test GPU has no adapter\n", When);
        return;
    }
    Board = GpuRead(&Gpu, TESTGPU_REG_BOARD_MEMORY);
    Window = GpuRead(&Gpu, TESTGPU_REG_WINDOW);
    ok(Window == Board, "%s: the driver was given %lu of the card's %lu MB\n", When, Window, Board);
    GpuClose(&Gpu);
}

/* A card with a Resizable BAR is given its largest window: learn.microsoft.com, "System and driver support for Resizable BAR" */
START_TEST(window)
{
    DEVINST Device = 0;

    ok(GpuInstall(), "The test GPU's driver was not installed\n");
    CheckWindow("installed");
    if (!FindDevice(&Device))
    {
        skip("The test GPU was not found\n");
        return;
    }
    SwitchDevice(Device, FALSE);
    SwitchDevice(Device, TRUE);
    CheckWindow("restarted");
}

static void CheckMessages(const char *When)
{
    ULONG Messages, Mask, Engine, Index, Reports[TESTGPU_MESSAGES] = {0};
    CLIENT Client;
    LONG64 First;
    CALLS Calls;
    GPU Gpu;

    if (!GpuOpen(&Gpu))
    {
        ok(FALSE, "%s: the test GPU has no adapter\n", When);
        return;
    }
    Messages = GpuRead(&Gpu, TESTGPU_REG_MESSAGES);
    Mask = Messages ? (1u << Messages) - 1 : 1;
    ok(GpuRead(&Gpu, TESTGPU_REG_CONNECTED) == Mask, "%s: messages %lx are connected, expected %lx\n", When, GpuRead(&Gpu, TESTGPU_REG_CONNECTED), Mask);
    ok(GpuRead(&Gpu, TESTGPU_REG_SYNCHRONIZED) == Mask, "%s: the driver could synchronize with %lx, expected %lx\n", When,
       GpuRead(&Gpu, TESTGPU_REG_SYNCHRONIZED), Mask);
    First = GpuMark(&Gpu);
    for (Engine = 0; Engine < TESTGPU_ENGINES; Engine++)
    {
        if (!CreateClient(&Client, &Gpu, Engine))
            continue;
        RenderAndCheck(&Client, When);
        DestroyClient(&Client);
    }
    Calls = GpuCalls(&Gpu, First);
    CheckCalls(&Calls);
    for (Index = 0; Index < Calls.Count; Index++)
    {
        const TESTGPU_TRACE_RECORD *Record = &Calls.Records[Index];

        if (Record->Ddi != TestGpuInterrupt)
            continue;
        ok(Record->Arguments[0] < (Messages ? Messages : 1), "%s: message %I64u\n", When, Record->Arguments[0]);
        if (Record->Arguments[0] < TESTGPU_MESSAGES)
            Reports[Record->Arguments[0]]++;
    }
    for (Index = 0; Index < TESTGPU_ENGINES; Index++)
    {
        ok(Reports[Messages ? 1 + Index : 0] != 0, "%s: no interrupt came with the message of engine %lu\n", When, Index);
    }
    FreeCalls(&Calls);
    GpuClose(&Gpu);
}

/* A card with several MSI-X messages: each has its own interrupt, and the driver is told which one came */
START_TEST(messages)
{
    DEVINST Device = 0;

    ok(GpuInstall(), "The test GPU's driver was not installed\n");
    CheckMessages("installed");
    if (!FindDevice(&Device))
    {
        skip("The test GPU was not found\n");
        return;
    }
    SwitchDevice(Device, FALSE);
    SwitchDevice(Device, TRUE);
    CheckMessages("restarted");
}
