/*
 * PROJECT:     LiberNT WDDM tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Start, interrupts, monitors, capabilities and escapes of the test GPU's miniport
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "wddmgpu.h"

ULONG InterfaceVersion = DXGKDDI_INTERFACE_VERSION_WDDM2_0;
ULONG DriverVersion = DXGKDDI_WDDMv1_3;
ULONG DriverOptions;
ULONG LinkCapabilities;
static ULONG PanelLength;
static ULONG PanelAwareness;
static ULONG PanelType;
static ULONG PanelTechnology;
static ULONG PanelAcpi;
static ULONG PanelCalls;
ULONG FeatureState = DXGK_FEATURE_SUPPORT_STABLE;
static ULONG LinkInfo = TRUE;
static ULONG DisplayCaps = 4;
/* DXGK_IOMMU_CAPS: isolation and remapping */
static ULONG IommuCaps = 5;
/* The card reaches the first 2^VisibleBits bytes of memory */
static ULONG VisibleBits = 47;

#define HOTPLUG_IRQS    (TESTGPU_IRQ_HOTPLUG(0) | TESTGPU_IRQ_HOTPLUG(1))
#define VBLANK_IRQS     (TESTGPU_IRQ_VBLANK(0) | TESTGPU_IRQ_VBLANK(1))
#define ENGINE_IRQS     (TESTGPU_IRQ_ENGINE(0) | TESTGPU_IRQ_ENGINE(1) | TESTGPU_IRQ_ENGINE(2) | \
                         TESTGPU_IRQ_FAULT(0) | TESTGPU_IRQ_FAULT(1) | TESTGPU_IRQ_FAULT(2))

C_ASSERT(TESTGPU_HEADS == 2);
C_ASSERT(TESTGPU_ENGINES == 3);

static const UCHAR EdidTemplate[127] =
{
    0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x30, 0x4E, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x01, 0x24, 0x01, 0x03, 0x80, 0x28, 0x1E, 0x78, 0x0A, 0xEE, 0x91, 0xA3, 0x54, 0x4C, 0x99, 0x26,
    0x0F, 0x50, 0x54, 0x21, 0x08, 0x00, 0x81, 0xC0, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01,
    0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x64, 0x19, 0x00, 0x40, 0x41, 0x00, 0x26, 0x30, 0x18, 0x88,
    0x36, 0x00, 0x90, 0x2C, 0x11, 0x00, 0x00, 0x18, 0x00, 0x00, 0x00, 0xFC, 0x00, 'L',  'i',  'b',
    'e',  'r',  'N',  'T',  ' ',  't',  'e',  's',  't',  0x0A, 0x00, 0x00, 0x00, 0xFD, 0x00, 0x32,
    0x4B, 0x1E, 0x50, 0x0F, 0x00, 0x0A, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x00, 0x00, 0x00, 0x10,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
};

#define EDID_PRODUCT    10
#define EDID_SERIAL     12
#define EDID_MAX_VRATE  96
#define EDID_MAX_HRATE  98
#define EDID_MAX_CLOCK  99
#define EDID_LAST_BLOCK 108

/* 1024x768 at 144 Hz */
static const UCHAR EdidFastTiming[18] =
{
    0x25, 0x36, 0x00, 0xA0, 0x40, 0x00, 0x2D, 0x30, 0x30, 0x20, 0x34, 0x00, 0x90, 0x2C, 0x11, 0x00, 0x00, 0x1A
};

C_ASSERT(EDID_LAST_BLOCK + sizeof(EdidFastTiming) == sizeof(EdidTemplate) - 1);

VOID GpuEnableInterrupts(PWDDMGPU_DEVICE Device, ULONG Set, ULONG Clear)
{
    LONG Previous, Next;

    ASSERT((Set & Clear) == 0);
    do
    {
        Previous = ReadAcquire(&Device->InterruptEnable);
        Next = (Previous & ~Clear) | Set;
    } while (InterlockedCompareExchange(&Device->InterruptEnable, Next, Previous) != Previous);
    if (Set & ~Previous & VBLANK_IRQS)
        GpuWrite(Device, TESTGPU_REG_IRQ_STATUS, Set & ~Previous & VBLANK_IRQS);
    GpuWrite(Device, TESTGPU_REG_IRQ_ENABLE, ReadAcquire(&Device->InterruptEnable));
}

NTSTATUS APIENTRY GpuAddDevice(PDEVICE_OBJECT PhysicalDeviceObject, PVOID *MiniportDeviceContext)
{
    PTESTGPU_TRACE_RECORD Record = TRACE1(AddDevice, PhysicalDeviceObject);
    PWDDMGPU_DEVICE Device;

    Device = ExAllocatePoolWithTag(NonPagedPoolNx, sizeof(*Device), WDDMGPU_TAG);
    if (!Device)
        return TraceDone(Record, STATUS_NO_MEMORY);
    RtlZeroMemory(Device, sizeof(*Device));
    Device->PhysicalDevice = PhysicalDeviceObject;
    KeInitializeEvent(&Device->HotplugIdle, NotificationEvent, TRUE);
    KeInitializeSpinLock(&Device->ChangeLock);
    KeInitializeSpinLock(&Device->HwLock);
    Device->HotplugWork = IoAllocateWorkItem(PhysicalDeviceObject);
    if (!Device->HotplugWork)
    {
        ExFreePoolWithTag(Device, WDDMGPU_TAG);
        return TraceDone(Record, STATUS_NO_MEMORY);
    }
    *MiniportDeviceContext = Device;
    return TraceDone(Record, STATUS_SUCCESS);
}

static NTSTATUS MapDevice(PWDDMGPU_DEVICE Device, PCM_RESOURCE_LIST Resources)
{
    PCM_PARTIAL_RESOURCE_LIST List;
    PHYSICAL_ADDRESS Registers;
    ULONGLONG Length, Window = 0;
    ULONG Index;
    NTSTATUS Status;

    if (!Resources || Resources->Count == 0)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    Registers.QuadPart = 0;
    Device->VramAddress.QuadPart = 0;
    List = &Resources->List[0].PartialResourceList;
    for (Index = 0; Index < List->Count; Index++)
    {
        PHYSICAL_ADDRESS Start;

        if (List->PartialDescriptors[Index].Type != CmResourceTypeMemory &&
            List->PartialDescriptors[Index].Type != CmResourceTypeMemoryLarge)
        {
            continue;
        }
        Length = RtlCmDecodeMemIoResource(&List->PartialDescriptors[Index], (PULONGLONG)&Start.QuadPart);
        if (Length == TESTGPU_REGISTER_SIZE)
        {
            Registers = Start;
        }
        else if (Length >= TESTGPU_VRAM_SIZE)
        {
            Device->VramAddress = Start;
            Window = Length;
        }
    }
    if (Registers.QuadPart == 0 || Device->VramAddress.QuadPart == 0)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    Device->RegisterAddress = Registers;
    Status = Device->Dxgk.DxgkCbMapMemory(Device->Dxgk.DeviceHandle, Registers, TESTGPU_REGISTER_SIZE, FALSE, FALSE,
                                          MmNonCached, (PVOID *)&Device->Registers);
    if (NT_SUCCESS(Status))
        GpuWrite(Device, TESTGPU_REG_WINDOW, (ULONG)(Window >> 20));
    return Status;
}

static BOOLEAN NTAPI Synchronized(PVOID Context)
{
    *(PKIRQL)Context = KeGetCurrentIrql();
    return TRUE;
}

/* Of twice as many messages as the card has, those that the driver can exclude */
static VOID CountMessages(PWDDMGPU_DEVICE Device)
{
    ULONG Message, Found = 0;

    for (Message = 0; Message < 2 * TESTGPU_MESSAGES; Message++)
    {
        BOOLEAN Result = FALSE;
        KIRQL Irql = PASSIVE_LEVEL;

        if (NT_SUCCESS(Device->Dxgk.DxgkCbSynchronizeExecution(Device->Dxgk.DeviceHandle, Synchronized, &Irql, Message, &Result)) &&
            Result && Irql > DISPATCH_LEVEL)
        {
            Found |= 1u << Message;
        }
    }
    GpuWrite(Device, TESTGPU_REG_SYNCHRONIZED, Found);
}

NTSTATUS APIENTRY GpuStartDevice(PVOID MiniportDeviceContext, PDXGK_START_INFO DxgkStartInfo, PDXGK_INTERFACE DxgkInterface,
                                 PULONG NumberOfVideoPresentSources, PULONG NumberOfChildren)
{
    PTESTGPU_TRACE_RECORD Record =
        TRACE6(StartDevice, DxgkStartInfo->RequiredDmaQueueEntry, DxgkInterface->Size, DxgkInterface->Version, InterfaceVersion,
               DriverVersion, DriverOptions);
    PWDDMGPU_DEVICE Device = MiniportDeviceContext;
    DXGK_DEVICE_INFO Info;
    NTSTATUS Status;

    ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    ASSERT(Device->Registers == NULL);
    RtlZeroMemory(&Device->Dxgk, sizeof(Device->Dxgk));
    RtlCopyMemory(&Device->Dxgk, DxgkInterface, min(DxgkInterface->Size, sizeof(Device->Dxgk)));
    Status = Device->Dxgk.DxgkCbGetDeviceInformation(Device->Dxgk.DeviceHandle, &Info);
    if (NT_SUCCESS(Status))
        Status = MapDevice(Device, Info.TranslatedResourceList);
    if (!NT_SUCCESS(Status))
        return TraceDone(Record, Status);
    if (GpuRead(Device, TESTGPU_REG_ID) != TESTGPU_ID || GpuRead(Device, TESTGPU_REG_VERSION) != TESTGPU_VERSION)
    {
        Device->Dxgk.DxgkCbUnmapMemory(Device->Dxgk.DeviceHandle, Device->Registers);
        Device->Registers = NULL;
        return TraceDone(Record, STATUS_DEVICE_CONFIGURATION_ERROR);
    }
    GpuWrite(Device, TESTGPU_REG_RESET, 1);
    Device->Messages = GpuRead(Device, TESTGPU_REG_MESSAGES);
    CountMessages(Device);
    TraceAttach(Device->Registers);
    if (DriverOptions & TESTGPU_OPTION_PANEL)
        GpuWrite(Device, TESTGPU_HEAD(TESTGPU_PANEL, TESTGPU_HEAD_CONNECTED), 1);
    RtlZeroMemory(Device->Engines, sizeof(Device->Engines));
    RtlZeroMemory(Device->Heads, sizeof(Device->Heads));
    GpuResetHwQueues(Device);
    Device->HwScheduling = FALSE;
    if (DriverOptions & TESTGPU_OPTION_HWSCH)
        GpuOfferFeature(Device, DXGK_FEATURE_HWSCH);
    Device->HwFlips = FALSE;
    GpuResetFlipQueues(Device);
    Device->NativeFences = FALSE;
    if (DriverOptions & TESTGPU_OPTION_FLIPS)
        GpuOfferFeature(Device, DXGK_FEATURE_HWFLIPQUEUE);
    if (DriverOptions & (TESTGPU_OPTION_FLIPS | TESTGPU_OPTION_FENCES))
        GpuAskForFeatures(Device);
    if (Device->HwFlips)
        GpuEnableInterrupts(Device, VBLANK_IRQS, 0);
    GpuEnableInterrupts(Device, HOTPLUG_IRQS | ENGINE_IRQS, 0);
    *NumberOfVideoPresentSources = TESTGPU_HEADS;
    *NumberOfChildren = TESTGPU_HEADS;
    return TraceDone(Record, STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuStopDevice(PVOID MiniportDeviceContext)
{
    PTESTGPU_TRACE_RECORD Record = TRACE0(StopDevice);
    PWDDMGPU_DEVICE Device = MiniportDeviceContext;

    ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    if (Device->Registers)
    {
        GpuEnableInterrupts(Device, 0, HOTPLUG_IRQS | VBLANK_IRQS | ENGINE_IRQS);
        KeFlushQueuedDpcs();
        InterlockedExchange(&Device->HotplugPending, 0);
        KeWaitForSingleObject(&Device->HotplugIdle, Executive, KernelMode, FALSE, NULL);
        GpuWrite(Device, TESTGPU_REG_STOP_LEFT, ReadAcquire(&Device->Allocations));
        TraceAttach(NULL);
        Device->Dxgk.DxgkCbUnmapMemory(Device->Dxgk.DeviceHandle, Device->Registers);
        Device->Registers = NULL;
    }
    return TraceDone(Record, STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuRemoveDevice(PVOID MiniportDeviceContext)
{
    PTESTGPU_TRACE_RECORD Record = TRACE0(RemoveDevice);
    PWDDMGPU_DEVICE Device = MiniportDeviceContext;

    ASSERT(Device->Registers == NULL);
    IoFreeWorkItem(Device->HotplugWork);
    ExFreePoolWithTag(Device, WDDMGPU_TAG);
    return TraceDone(Record, STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuDispatchIoRequest(PVOID MiniportDeviceContext, ULONG VidPnSourceId, PVIDEO_REQUEST_PACKET VideoRequestPacket)
{
    UNREFERENCED_PARAMETER(MiniportDeviceContext);
    UNREFERENCED_PARAMETER(VidPnSourceId);
    UNREFERENCED_PARAMETER(VideoRequestPacket);
    return STATUS_NOT_SUPPORTED;
}

static VOID NotifyEngine(PWDDMGPU_DEVICE Device, ULONG Index, BOOLEAN Faulted)
{
    PWDDMGPU_ENGINE Engine = &Device->Engines[Index];
    ULONG Completed = GpuRead(Device, TESTGPU_ENGINE(Index, TESTGPU_ENGINE_COMPLETED));
    ULONG Preempted = GpuRead(Device, TESTGPU_ENGINE(Index, TESTGPU_ENGINE_PREEMPTED));
    DXGKARGCB_NOTIFY_INTERRUPT_DATA Data;

    if (Completed != Engine->Completed && (Completed & 0x80000000) && Device->HwScheduling)
    {
        Engine->Completed = Completed;
        GpuCompleteHwPackets(Device, Index, Completed);
    }
    else if (Completed != Engine->Completed)
    {
        Engine->Completed = Completed;
        TRACE2(NotifyCompleted, Index, Completed);
        RtlZeroMemory(&Data, sizeof(Data));
        Data.InterruptType = DXGK_INTERRUPT_DMA_COMPLETED;
        Data.DmaCompleted.SubmissionFenceId = Completed;
        Data.DmaCompleted.NodeOrdinal = Index;
        Device->Dxgk.DxgkCbNotifyInterrupt(Device->Dxgk.DeviceHandle, &Data);
    }
    if (Preempted != Engine->Preempted)
    {
        Engine->Preempted = Preempted;
        TRACE3(NotifyPreempted, Index, Preempted, Completed);
        RtlZeroMemory(&Data, sizeof(Data));
        Data.InterruptType = DXGK_INTERRUPT_DMA_PREEMPTED;
        Data.DmaPreempted.PreemptionFenceId = Preempted;
        Data.DmaPreempted.LastCompletedFenceId = Completed;
        Data.DmaPreempted.NodeOrdinal = Index;
        Device->Dxgk.DxgkCbNotifyInterrupt(Device->Dxgk.DeviceHandle, &Data);
    }
    if (Faulted && GpuRead(Device, TESTGPU_ENGINE(Index, TESTGPU_ENGINE_FAULT_CAUSE)) != TESTGPU_FAULT_ADDRESS &&
        (DriverOptions & TESTGPU_OPTION_GPU_MMU))
    {
        ULONG Fence = GpuRead(Device, TESTGPU_ENGINE(Index, TESTGPU_ENGINE_CURRENT));

        if (GpuNotifyHwPageFault(Device, Index, Fence))
            return;
        RtlZeroMemory(&Data, sizeof(Data));
        Data.InterruptType = DXGK_INTERRUPT_DMA_PAGE_FAULTED;
        Data.DmaPageFaulted.FaultedFenceId = GpuRead(Device, TESTGPU_ENGINE(Index, TESTGPU_ENGINE_CURRENT));
        Data.DmaPageFaulted.FaultedPipelineStage = DXGK_RENDER_PIPELINE_STAGE_UNKNOWN;
        if (GpuRead(Device, TESTGPU_ENGINE(Index, TESTGPU_ENGINE_FAULT_CAUSE)) == TESTGPU_FAULT_READ_ONLY)
            Data.DmaPageFaulted.PageFaultFlags = DXGK_PAGE_FAULT_WRITE;
        Data.DmaPageFaulted.FaultedVirtualAddress = GpuRead(Device, TESTGPU_ENGINE(Index, TESTGPU_ENGINE_FAULT_LOW)) |
            (ULONG64)GpuRead(Device, TESTGPU_ENGINE(Index, TESTGPU_ENGINE_FAULT_HIGH)) << 32;
        Data.DmaPageFaulted.NodeOrdinal = Index;
        Data.DmaPageFaulted.FaultErrorCode.GeneralErrorCode = DXGK_GENERAL_ERROR_PAGE_FAULT;
        TRACE4(NotifyPageFaulted, Index, Data.DmaPageFaulted.FaultedFenceId, Data.DmaPageFaulted.FaultedVirtualAddress,
               Data.DmaPageFaulted.PageFaultFlags);
        Device->Dxgk.DxgkCbNotifyInterrupt(Device->Dxgk.DeviceHandle, &Data);
        GpuWrite(Device, TESTGPU_ENGINE(Index, TESTGPU_ENGINE_SKIP), 1);
    }
    else if (Faulted)
    {
        RtlZeroMemory(&Data, sizeof(Data));
        Data.InterruptType = DXGK_INTERRUPT_DMA_FAULTED;
        Data.DmaFaulted.FaultedFenceId = GpuRead(Device, TESTGPU_ENGINE(Index, TESTGPU_ENGINE_CURRENT));
        Data.DmaFaulted.Status = STATUS_ACCESS_VIOLATION;
        Data.DmaFaulted.NodeOrdinal = Index;
        TRACE2(NotifyFaulted, Index, Data.DmaFaulted.FaultedFenceId);
        Device->Dxgk.DxgkCbNotifyInterrupt(Device->Dxgk.DeviceHandle, &Data);
        GpuWrite(Device, TESTGPU_ENGINE(Index, TESTGPU_ENGINE_SKIP), 1);
    }
}

BOOLEAN APIENTRY GpuInterrupt(PVOID MiniportDeviceContext, ULONG MessageNumber)
{
    PWDDMGPU_DEVICE Device = MiniportDeviceContext;
    ULONG Pending, Index, Bits;
    BOOLEAN Ours = FALSE;

    if (!Device->Registers)
        return FALSE;
    Bits = Device->Messages && MessageNumber < Device->Messages ? TESTGPU_MESSAGE_BITS(MessageNumber) : TESTGPU_ALWAYS;
    while ((Pending = GpuRead(Device, TESTGPU_REG_IRQ_STATUS) & ReadAcquire(&Device->InterruptEnable) & Bits) != 0)
    {
        if (!Ours)
            TRACE2(Interrupt, MessageNumber, Pending);
        Ours = TRUE;
        GpuWrite(Device, TESTGPU_REG_IRQ_STATUS, Pending);
        for (Index = 0; Index < TESTGPU_ENGINES; Index++)
        {
            if (Pending & (TESTGPU_IRQ_ENGINE(Index) | TESTGPU_IRQ_FAULT(Index)))
                NotifyEngine(Device, Index, (Pending & TESTGPU_IRQ_FAULT(Index)) != 0);
        }
        for (Index = 0; Index < TESTGPU_HEADS; Index++)
        {
            if (Pending & TESTGPU_IRQ_VBLANK(Index))
                GpuNotifyVSync(Device, Index);
        }
        if (Pending & HOTPLUG_IRQS)
            InterlockedOr(&Device->HotplugPending, Pending & HOTPLUG_IRQS);
    }
    if (Ours)
        Device->Dxgk.DxgkCbQueueDpc(Device->Dxgk.DeviceHandle);
    return Ours;
}

VOID GpuQueueChange(PWDDMGPU_DEVICE Device, ULONG Entry, DXGK_CONNECTION_STATUS Status)
{
    KIRQL OldIrql;

    KeAcquireSpinLock(&Device->ChangeLock, &OldIrql);
    Device->Changes[Entry].Id = ++Device->LastChange;
    Device->Changes[Entry].Status = Status;
    Device->Changes[Entry].Pending = TRUE;
    KeReleaseSpinLock(&Device->ChangeLock, OldIrql);
}

/* A poll reports every head again, an interrupt the one it came from */
static VOID QueueMonitor(PWDDMGPU_DEVICE Device, ULONG Head)
{
    GpuQueueChange(Device, Head, GpuRead(Device, TESTGPU_HEAD(Head, TESTGPU_HEAD_CONNECTED)) ? MonitorStatusConnected : MonitorStatusDisconnected);
}

VOID GpuDescribeChange(PWDDMGPU_DEVICE Device, ULONG Entry, DXGK_CONNECTION_CHANGE *Change)
{
    RtlZeroMemory(Change, sizeof(*Change));
    Change->ConnectionChangeId = Device->Changes[Entry].Id;
    Change->TargetId = Entry % TESTGPU_HEADS;
    Change->ConnectionStatus = Device->Changes[Entry].Status;
    if (Change->ConnectionStatus == MonitorStatusConnected)
        Change->MonitorConnect.LinkTargetType = D3DKMDT_VOT_DISPLAYPORT_EXTERNAL;
}

NTSTATUS APIENTRY GpuQueryConnectionChange(IN_CONST_HANDLE hAdapter, IN_PDXGKARG_QUERYCONNECTIONCHANGE pQueryConnectionChange)
{
    PWDDMGPU_DEVICE Device = (PWDDMGPU_DEVICE)hAdapter;
    PTESTGPU_TRACE_RECORD Record = TRACE0(QueryConnectionChange);
    ULONG Entry, Oldest = RTL_NUMBER_OF(Device->Changes);
    KIRQL OldIrql;

    KeAcquireSpinLock(&Device->ChangeLock, &OldIrql);
    for (Entry = 0; Entry < RTL_NUMBER_OF(Device->Changes); Entry++)
    {
        if (Device->Changes[Entry].Pending && (Oldest == RTL_NUMBER_OF(Device->Changes) || Device->Changes[Entry].Id < Device->Changes[Oldest].Id))
            Oldest = Entry;
    }
    if (Oldest != RTL_NUMBER_OF(Device->Changes))
    {
        Device->Changes[Oldest].Pending = FALSE;
        GpuDescribeChange(Device, Oldest, &pQueryConnectionChange->ConnectionChange);
        Record->Arguments[0] = Oldest % TESTGPU_HEADS;
        Record->Arguments[1] = Device->Changes[Oldest].Status;
        Record->Arguments[2] = Device->Changes[Oldest].Id;
    }
    KeReleaseSpinLock(&Device->ChangeLock, OldIrql);
    return TraceDone(Record, Oldest != RTL_NUMBER_OF(Device->Changes) ? STATUS_SUCCESS : STATUS_ALREADY_COMPLETE);
}

NTSTATUS APIENTRY GpuDisplayDetectControl(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_DISPLAYDETECTCONTROL pDisplayDetectControl)
{
    PWDDMGPU_DEVICE Device = (PWDDMGPU_DEVICE)hAdapter;
    PTESTGPU_TRACE_RECORD Record =
        TRACE3(DisplayDetectControl, pDisplayDetectControl->Type, pDisplayDetectControl->TargetId, pDisplayDetectControl->NonDestructiveOnly);
    ULONG Head;

    if (pDisplayDetectControl->Type != DXGK_DDCT_POLLONE && pDisplayDetectControl->Type != DXGK_DDCT_POLLALL)
        return TraceDone(Record, STATUS_SUCCESS);
    for (Head = 0; Head < TESTGPU_HEADS; Head++)
    {
        if (pDisplayDetectControl->Type == DXGK_DDCT_POLLALL || pDisplayDetectControl->TargetId == Head)
            QueueMonitor(Device, Head);
    }
    return TraceDone(Record, Device->Dxgk.DxgkCbIndicateConnectorChange(Device->Dxgk.DeviceHandle));
}

static IO_WORKITEM_ROUTINE ReportHotplug;
static VOID NTAPI ReportHotplug(PDEVICE_OBJECT DeviceObject, PVOID Context)
{
    PWDDMGPU_DEVICE Device = Context;
    PTESTGPU_TRACE_RECORD Record;
    DXGK_CHILD_STATUS Child;
    ULONG Pending, Index;

    UNREFERENCED_PARAMETER(DeviceObject);

    do
    {
        Pending = InterlockedExchange(&Device->HotplugPending, 0);
        for (Index = 0; Index < TESTGPU_HEADS; Index++)
        {
            if (!(Pending & TESTGPU_IRQ_HOTPLUG(Index)) || ((DriverOptions & TESTGPU_OPTION_PANEL) && Index == TESTGPU_PANEL))
                continue;
            RtlZeroMemory(&Child, sizeof(Child));
            Child.Type = StatusConnection;
            Child.ChildUid = Index;
            Child.HotPlug.Connected = GpuRead(Device, TESTGPU_HEAD(Index, TESTGPU_HEAD_CONNECTED)) != 0;
            Record = TRACE2(NotifyHotplug, Index, Child.HotPlug.Connected);
            if (DriverOptions & TESTGPU_OPTION_TIMINGS)
            {
                QueueMonitor(Device, Index);
                TraceDone(Record, Device->Dxgk.DxgkCbIndicateConnectorChange(Device->Dxgk.DeviceHandle));
                continue;
            }
            TraceDone(Record, Device->Dxgk.DxgkCbIndicateChildStatus(Device->Dxgk.DeviceHandle, &Child));
        }
        KeSetEvent(&Device->HotplugIdle, IO_NO_INCREMENT, FALSE);
    } while (ReadAcquire(&Device->HotplugPending) != 0 && KeResetEvent(&Device->HotplugIdle) != 0);
}

VOID APIENTRY GpuDpc(PVOID MiniportDeviceContext)
{
    PWDDMGPU_DEVICE Device = MiniportDeviceContext;

    ASSERT(KeGetCurrentIrql() == DISPATCH_LEVEL);
    Device->Dxgk.DxgkCbNotifyDpc(Device->Dxgk.DeviceHandle);
    if (ReadAcquire(&Device->HotplugPending) != 0 && KeResetEvent(&Device->HotplugIdle) != 0)
        IoQueueWorkItem(Device->HotplugWork, ReportHotplug, DelayedWorkQueue, Device);
}

#define EDID_BLOCK 128

NTSTATUS APIENTRY GpuQueryChildRelations(PVOID MiniportDeviceContext, PDXGK_CHILD_DESCRIPTOR ChildRelations, ULONG ChildRelationsSize)
{
    PTESTGPU_TRACE_RECORD Record = TRACE1(QueryChildRelations, ChildRelationsSize / sizeof(*ChildRelations));
    ULONG Index;

    UNREFERENCED_PARAMETER(MiniportDeviceContext);

    if (ChildRelationsSize < TESTGPU_HEADS * sizeof(*ChildRelations))
        return TraceDone(Record, STATUS_BUFFER_TOO_SMALL);
    for (Index = 0; Index < TESTGPU_HEADS; Index++)
    {
        ChildRelations[Index].ChildDeviceType = TypeVideoOutput;
        ChildRelations[Index].ChildCapabilities.Type.VideoOutput.InterfaceTechnology = D3DKMDT_VOT_DISPLAYPORT_EXTERNAL;
        ChildRelations[Index].ChildCapabilities.Type.VideoOutput.MonitorOrientationAwareness = D3DKMDT_MOA_NONE;
        ChildRelations[Index].ChildCapabilities.Type.VideoOutput.SupportsSdtvModes = FALSE;
        ChildRelations[Index].ChildCapabilities.HpdAwareness = (DriverOptions & TESTGPU_OPTION_FIXED_HEADS) ? HpdAwarenessAlwaysConnected : HpdAwarenessInterruptible;
        ChildRelations[Index].AcpiUid = 0;
        ChildRelations[Index].ChildUid = Index;
        if ((DriverOptions & TESTGPU_OPTION_PANEL) && Index == TESTGPU_PANEL)
        {
            ChildRelations[Index].ChildDeviceType = PanelType;
            ChildRelations[Index].AcpiUid = PanelAcpi;
            RtlZeroMemory(&ChildRelations[Index].ChildCapabilities, sizeof(ChildRelations[Index].ChildCapabilities));
            ChildRelations[Index].ChildCapabilities.Type.IntegratedDisplayChild.InterfaceTechnology = PanelTechnology;
            ChildRelations[Index].ChildCapabilities.Type.IntegratedDisplayChild.DescriptorLength = (USHORT)PanelLength;
            ChildRelations[Index].ChildCapabilities.HpdAwareness = PanelAwareness;
        }
    }
    return TraceDone(Record, STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuQueryChildStatus(PVOID MiniportDeviceContext, PDXGK_CHILD_STATUS ChildStatus, BOOLEAN NonDestructiveOnly)
{
    PTESTGPU_TRACE_RECORD Record = TRACE3(QueryChildStatus, ChildStatus->Type, ChildStatus->ChildUid, NonDestructiveOnly);
    PWDDMGPU_DEVICE Device = MiniportDeviceContext;

    if (ChildStatus->ChildUid >= TESTGPU_HEADS)
        return TraceDone(Record, STATUS_INVALID_PARAMETER);
    if (ChildStatus->Type != StatusConnection)
        return TraceDone(Record, STATUS_NOT_SUPPORTED);
    ChildStatus->HotPlug.Connected = GpuRead(Device, TESTGPU_HEAD(ChildStatus->ChildUid, TESTGPU_HEAD_CONNECTED)) != 0;
    return TraceDone(Record, STATUS_SUCCESS);
}

/* d3dkmdt.h names these values for C++ only */
#define DISPLAY_TECHNOLOGY_LCD  2
#define DISPLAY_USAGE_GENERIC   1
#define DISPLAY_DESCRIPTOR_EDID 1

#define EDID_REVISION        19
#define EDID_INPUT           20
#define EDID_DIGITAL_10_BITS 0xB5
#define EDID_EXTENSIONS      126

/* CTA-861: BT.2020 colors, and the HDR metadata block with SDR and SMPTE ST 2084 */
static const UCHAR PanelExtension[] = {0x02, 0x03, 0x0C, 0x00, 0xE3, 0x05, 0xC0, 0x00, 0xE3, 0x06, 0x05, 0x01};

static VOID SealBlock(PUCHAR Block, ULONG Length)
{
    UCHAR Sum = 0;
    ULONG Index;

    for (Index = 0; Index + 1 < Length; Index++)
        Sum += Block[Index];
    Block[Length - 1] = (UCHAR)(0 - Sum);
}

NTSTATUS APIENTRY GpuQueryDeviceDescriptor(PVOID MiniportDeviceContext, ULONG ChildUid, PDXGK_DEVICE_DESCRIPTOR DeviceDescriptor)
{
    PTESTGPU_TRACE_RECORD Record =
        TRACE3(QueryDeviceDescriptor, ChildUid, DeviceDescriptor->DescriptorOffset, DeviceDescriptor->DescriptorLength);
    PWDDMGPU_DEVICE Device = MiniportDeviceContext;
    UCHAR Edid[TESTGPU_DESCRIPTOR_SIZE] = {0};
    ULONG Length = EDID_BLOCK;

    if (ChildUid >= TESTGPU_HEADS)
        return TraceDone(Record, STATUS_INVALID_PARAMETER);
    if (Device->DescriptorLength[ChildUid])
    {
        Length = Device->DescriptorLength[ChildUid];
        RtlCopyMemory(Edid, Device->Descriptor[ChildUid], Length);
    }
    else
    {
        RtlCopyMemory(Edid, EdidTemplate, sizeof(EdidTemplate));
        Edid[EDID_PRODUCT] = (UCHAR)(ChildUid + 1);
        Edid[EDID_SERIAL] = (UCHAR)(ChildUid + 1);
        if ((DriverOptions & TESTGPU_OPTION_CLONE) && ChildUid == 0)
        {
            Edid[EDID_MAX_VRATE] = 150;
            Edid[EDID_MAX_HRATE] = 160;
            Edid[EDID_MAX_CLOCK] = 30;
            RtlCopyMemory(Edid + EDID_LAST_BLOCK, EdidFastTiming, sizeof(EdidFastTiming));
        }
        if ((DriverOptions & TESTGPU_OPTION_PANEL) && ChildUid == TESTGPU_PANEL)
        {
            Edid[EDID_REVISION] = 4;
            Edid[EDID_INPUT] = EDID_DIGITAL_10_BITS;
            Edid[EDID_EXTENSIONS] = 1;
            RtlCopyMemory(Edid + EDID_BLOCK, PanelExtension, sizeof(PanelExtension));
            SealBlock(Edid + EDID_BLOCK, EDID_BLOCK);
            Length = 2 * EDID_BLOCK;
        }
        SealBlock(Edid, EDID_BLOCK);
    }
    if (DeviceDescriptor->DescriptorOffset >= Length)
        return TraceDone(Record, STATUS_MONITOR_NO_MORE_DESCRIPTOR_DATA);
    DeviceDescriptor->DescriptorLength = min(DeviceDescriptor->DescriptorLength, Length - DeviceDescriptor->DescriptorOffset);
    RtlCopyMemory(DeviceDescriptor->DescriptorBuffer, Edid + DeviceDescriptor->DescriptorOffset,
                  DeviceDescriptor->DescriptorLength);
    return TraceDone(Record, STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuUpdateMonitorLinkInfo(IN_CONST_HANDLE hAdapter, INOUT_PDXGKARG_UPDATEMONITORLINKINFO pUpdateMonitorLinkInfoArg)
{
    PTESTGPU_TRACE_RECORD Record =
        TRACE5(UpdateMonitorLinkInfo, pUpdateMonitorLinkInfoArg->VideoPresentTargetId, pUpdateMonitorLinkInfoArg->MonitorLinkInfo.UsageHints.Value,
               pUpdateMonitorLinkInfoArg->MonitorLinkInfo.Capabilities.Value, pUpdateMonitorLinkInfoArg->MonitorLinkInfo.DitheringSupport.Value,
               LinkCapabilities);

    UNREFERENCED_PARAMETER(hAdapter);
    if (pUpdateMonitorLinkInfoArg->VideoPresentTargetId >= TESTGPU_HEADS)
        return TraceDone(Record, STATUS_INVALID_PARAMETER);
    if (!(DriverOptions & TESTGPU_OPTION_PANEL) || pUpdateMonitorLinkInfoArg->VideoPresentTargetId != TESTGPU_PANEL)
        pUpdateMonitorLinkInfoArg->MonitorLinkInfo.Capabilities.Value |= LinkCapabilities;
    return TraceDone(Record, STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuSetPowerState(PVOID MiniportDeviceContext, ULONG DeviceUid, DEVICE_POWER_STATE DevicePowerState,
                                   POWER_ACTION ActionType)
{
    PTESTGPU_TRACE_RECORD Record = TRACE3(SetPowerState, DeviceUid, DevicePowerState, ActionType);

    UNREFERENCED_PARAMETER(MiniportDeviceContext);
    return TraceDone(Record, STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuNotifyAcpiEvent(PVOID MiniportDeviceContext, DXGK_EVENT_TYPE EventType, ULONG Event, PVOID Argument, PULONG AcpiFlags)
{
    PTESTGPU_TRACE_RECORD Record = TRACE2(NotifyAcpiEvent, EventType, Event);

    UNREFERENCED_PARAMETER(MiniportDeviceContext);
    UNREFERENCED_PARAMETER(Argument);
    if (AcpiFlags)
        *AcpiFlags = 0;
    return TraceDone(Record, STATUS_SUCCESS);
}

VOID APIENTRY GpuResetDevice(PVOID MiniportDeviceContext)
{
    PWDDMGPU_DEVICE Device = MiniportDeviceContext;

    TraceDone(TRACE0(ResetDevice), STATUS_SUCCESS);
    if (Device->Registers)
        GpuWrite(Device, TESTGPU_REG_RESET, 1);
}

VOID APIENTRY GpuUnload(VOID)
{
    TraceDone(TRACE0(Unload), STATUS_SUCCESS);
    TraceDelete();
}

static NTSTATUS QueryDriverCaps(PWDDMGPU_DEVICE Device, PVOID Output, ULONG Size)
{
    DXGK_DRIVERCAPS Caps;

    if (Size < FIELD_OFFSET(DXGK_DRIVERCAPS, PreemptionCaps))
        return STATUS_BUFFER_TOO_SMALL;
    RtlZeroMemory(&Caps, sizeof(Caps));
    Caps.HighestAcceptableAddress.QuadPart = -1;
    Caps.MaxAllocationListSlotId = 16;
    Caps.MaxQueuedFlipOnVSync = 1;
    Caps.FlipCaps.FlipOnVSyncMmIo = 1;
    Caps.FlipCaps.FlipImmediateMmIo = !(DriverOptions & TESTGPU_OPTION_NO_IMMEDIATE);
    Caps.FlipCaps.FlipIndependent = (DriverOptions & TESTGPU_OPTION_TIMINGS) != 0;
    Caps.SchedulingCaps.MultiEngineAware = 1;
    Caps.SchedulingCaps.VSyncPowerSaveAware = 1;
    Caps.SchedulingCaps.PreemptionAware = 1;
    Caps.MemoryManagementCaps.PagingNode = 1;
    Caps.GpuEngineTopology.NbAsymetricProcessingNodes = TESTGPU_ENGINES;
    Caps.WDDMVersion = DriverVersion;
    Caps.PreemptionCaps.GraphicsPreemptionGranularity = (DriverOptions & TESTGPU_OPTION_FINE_PREEMPT) ?
        D3DKMDT_GRAPHICS_PREEMPTION_PIXEL_BOUNDARY : D3DKMDT_GRAPHICS_PREEMPTION_DMA_BUFFER_BOUNDARY;
    Caps.PreemptionCaps.ComputePreemptionGranularity = (DriverOptions & TESTGPU_OPTION_FINE_PREEMPT) ?
        D3DKMDT_COMPUTE_PREEMPTION_THREAD_BOUNDARY : D3DKMDT_COMPUTE_PREEMPTION_DMA_BUFFER_BOUNDARY;
    if (DriverOptions & TESTGPU_OPTION_GPU_MMU)
    {
        Caps.MemoryManagementCaps.VirtualAddressingSupported = 1;
        Caps.MemoryManagementCaps.GpuMmuSupported = 1;
    }
    Caps.MemoryManagementCaps.MapAperture2Supported = (DriverOptions & TESTGPU_OPTION_IOMMU) != 0;
    if (DriverOptions & TESTGPU_OPTION_POINTER)
    {
        Caps.MaxPointerWidth = 64;
        Caps.MaxPointerHeight = 64;
        Caps.PointerCaps.Color = 1;
    }
    Caps.SupportRuntimePowerManagement = (DriverOptions & TESTGPU_OPTION_POWER) != 0;
    Caps.GammaRampCaps.Gamma_Rgb256x3x16 = 1;
    Caps.SupportNonVGA = TRUE;
    Caps.SupportPerEngineTDR = (DriverOptions & TESTGPU_OPTION_ENGINE_TDR) != 0;
    Caps.SupportDirectFlip = (DriverOptions & TESTGPU_OPTION_MPO) != 0;
    Caps.SupportMultiPlaneOverlay = (DriverOptions & TESTGPU_OPTION_MPO) != 0;
    if (DriverOptions & TESTGPU_OPTION_MPO)
    {
        Caps.MaxOverlayPlanes = TESTGPU_PLANES;
        Caps.SupportMultiPlaneOverlayImmediateFlip = !(DriverOptions & TESTGPU_OPTION_NO_IMMEDIATE);
        Caps.MaxQueuedMultiPlaneOverlayFlipVSync = 1;
    }
    if (Device->HwFlips)
        Caps.MaxHwQueuedFlips = TESTGPU_FLIPS;
    Caps.SchedulingCaps.NativeGpuFence = Device->NativeFences;
    RtlZeroMemory(Output, Size);
    RtlCopyMemory(Output, &Caps, min(Size, sizeof(Caps)));
    return STATUS_SUCCESS;
}

static ULONG PowerComponents = TESTGPU_ALWAYS, PowerStates, PowerFlags, PowerSegment, PowerMemory = DXGK_POWER_COMPONENT_MEMORY;

static NTSTATUS DescribePowerComponent(UINT Index, DXGK_POWER_RUNTIME_COMPONENT *Component)
{
    static const GUID Id = {0x6f1cf0a1, 0x2d53, 0x4c0b, {0x9d, 0x0e, 0x54, 0x47, 0x50, 0x55, 0x00, 0x00}};

    if (Index > TESTGPU_POWER_D3)
        return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(Component, sizeof(*Component));
    Component->StateCount = 2;
    Component->Flags.Value = PowerFlags;
    Component->States[0].NominalPower = 1000000;
    Component->States[1].TransitionLatency = 1000;
    Component->States[1].NominalPower = 1000;
    Component->ComponentGuid = Id;
    Component->ComponentGuid.Data4[7] = (UCHAR)Index;
    Component->ComponentName[0] = (UCHAR)('0' + Index);
    if (Index < TESTGPU_ENGINES)
    {
        Component->ComponentMapping.ComponentType = DXGK_POWER_COMPONENT_ENGINE;
        Component->ComponentMapping.EngineDesc.NodeIndex = Index;
    }
    else if (Index == TESTGPU_POWER_MEMORY)
    {
        Component->ComponentMapping.ComponentType = PowerMemory;
        /* Windows 11 counts these from 0, unlike the segment identifiers of all other calls */
        Component->ComponentMapping.MemoryDesc.SegmentID = PowerSegment;
    }
    else
    {
        Component->ComponentMapping.ComponentType = Index == TESTGPU_POWER_D3 ? DXGK_POWER_COMPONENT_D3_TRANSITION : DXGK_POWER_COMPONENT_OTHER;
    }
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY GpuSetPowerComponentFState(IN_CONST_HANDLE DriverContext, UINT ComponentIndex, UINT FState)
{
    PTESTGPU_TRACE_RECORD Record = TRACE2(SetPowerComponentFState, ComponentIndex, FState);

    UNREFERENCED_PARAMETER(DriverContext);
    return TraceDone(Record, STATUS_SUCCESS);
}

/* Windows 11 calls this, performance states or not, and does not check that the driver has it */
NTSTATUS APIENTRY GpuSetPowerPState(IN_CONST_HANDLE DriverContext, UINT ComponentIndex, UINT RequestedComponentPState)
{
    PTESTGPU_TRACE_RECORD Record = TRACE2(SetPowerPState, ComponentIndex, RequestedComponentPState);

    UNREFERENCED_PARAMETER(DriverContext);
    return TraceDone(Record, STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuPowerRuntimeControlRequest(IN_CONST_HANDLE DriverContext, LPCGUID PowerControlCode, PVOID InBuffer, SIZE_T InBufferSize,
                                                PVOID OutBuffer, SIZE_T OutBufferSize, PSIZE_T BytesReturned)
{
    PTESTGPU_TRACE_RECORD Record = TRACE3(PowerRuntimeControlRequest, PowerControlCode->Data1, InBufferSize, OutBufferSize);

    UNREFERENCED_PARAMETER(DriverContext);
    UNREFERENCED_PARAMETER(InBuffer);
    UNREFERENCED_PARAMETER(OutBuffer);
    if (BytesReturned)
        *BytesReturned = 0;
    return TraceDone(Record, STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuPowerRuntimeSetDeviceHandle(IN_CONST_HANDLE DriverContext, HANDLE PoFxDevice)
{
    PTESTGPU_TRACE_RECORD Record = TRACE1(PowerRuntimeSetDeviceHandle, PoFxDevice != NULL);

    UNREFERENCED_PARAMETER(DriverContext);
    return TraceDone(Record, STATUS_SUCCESS);
}

#define FILL_APERTURE(Descriptor) \
do { \
    (Descriptor)->Flags.Value = 0; \
    (Descriptor)->Flags.Aperture = 1; \
    (Descriptor)->Flags.CacheCoherent = 1; \
    (Descriptor)->BaseAddress.QuadPart = TESTGPU_APERTURE_BASE; \
    (Descriptor)->Size = TESTGPU_APERTURE_SIZE; \
    (Descriptor)->CommitLimit = TESTGPU_APERTURE_SIZE; \
} while (0)

#define FILL_SEGMENTS(Device, Out, Descriptor) \
do { \
    (Out)->NbSegment = (DriverOptions & TESTGPU_OPTION_GPU_MMU) ? 2 : 1; \
    (Out)->PagingBufferSegmentId = (DriverOptions & TESTGPU_OPTION_GPU_MMU) ? TESTGPU_SEGMENT_APERTURE : 0; \
    (Out)->PagingBufferSize = WDDMGPU_DMA_SIZE; \
    (Out)->PagingBufferPrivateDataSize = 0; \
    if (Descriptor) \
    { \
        (Descriptor)->Flags.Value = 0; \
        (Descriptor)->Flags.CpuVisible = 1; \
        (Descriptor)->BaseAddress.QuadPart = TESTGPU_SEGMENT_BASE; \
        (Descriptor)->CpuTranslatedAddress = (Device)->VramAddress; \
        (Descriptor)->Size = TESTGPU_VRAM_SIZE; \
        (Descriptor)->CommitLimit = TESTGPU_VRAM_SIZE; \
    } \
} while (0)

static NTSTATUS QuerySegments(PWDDMGPU_DEVICE Device, IN_CONST_PDXGKARG_QUERYADAPTERINFO Query)
{
    PDXGK_QUERYSEGMENTOUT Out = Query->pOutputData;
    PDXGK_QUERYSEGMENTOUT3 Out3 = Query->pOutputData;
    PDXGK_QUERYSEGMENTOUT4 Out4 = Query->pOutputData;
    PDXGK_SEGMENTDESCRIPTOR4 Descriptor4;

    switch (Query->Type)
    {
        case DXGKQAITYPE_QUERYSEGMENT:
            if (Query->OutputDataSize < sizeof(*Out))
                return STATUS_BUFFER_TOO_SMALL;
            FILL_SEGMENTS(Device, Out, Out->pSegmentDescriptor);
            if (Out->pSegmentDescriptor && Out->NbSegment > 1)
                FILL_APERTURE(&Out->pSegmentDescriptor[1]);
            return STATUS_SUCCESS;

        case DXGKQAITYPE_QUERYSEGMENT3:
            if (Query->OutputDataSize < sizeof(*Out3))
                return STATUS_BUFFER_TOO_SMALL;
            FILL_SEGMENTS(Device, Out3, Out3->pSegmentDescriptor);
            if (Out3->pSegmentDescriptor && Out3->NbSegment > 1)
                FILL_APERTURE(&Out3->pSegmentDescriptor[1]);
            return STATUS_SUCCESS;

        default:
            if (Query->OutputDataSize < sizeof(*Out4))
                return STATUS_BUFFER_TOO_SMALL;
            Descriptor4 = (PDXGK_SEGMENTDESCRIPTOR4)Out4->pSegmentDescriptor;
            FILL_SEGMENTS(Device, Out4, Descriptor4);
            if (Descriptor4 && Out4->NbSegment > 1)
            {
                Descriptor4 = (PDXGK_SEGMENTDESCRIPTOR4)(Out4->pSegmentDescriptor + Out4->SegmentDescriptorStride);
                FILL_APERTURE(Descriptor4);
            }
            return STATUS_SUCCESS;
    }
}

NTSTATUS APIENTRY GpuQueryAdapterInfo(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_QUERYADAPTERINFO pQueryAdapterInfo)
{
    PTESTGPU_TRACE_RECORD Record = TRACE4(QueryAdapterInfo, pQueryAdapterInfo->Type, pQueryAdapterInfo->OutputDataSize,
                                          pQueryAdapterInfo->InputDataSize,
                                          pQueryAdapterInfo->pInputData && pQueryAdapterInfo->InputDataSize >= sizeof(ULONG) ?
                                          *(const ULONG *)pQueryAdapterInfo->pInputData : 0);
    PWDDMGPU_DEVICE Device = (PWDDMGPU_DEVICE)hAdapter;
    DXGK_PHYSICALADAPTERCAPS *Physical = pQueryAdapterInfo->pOutputData;
    DXGK_QUERYINTEGRATEDDISPLAYOUT2 *Panel = pQueryAdapterInfo->pOutputData;

    switch (pQueryAdapterInfo->Type)
    {
        case DXGKQAITYPE_UMDRIVERPRIVATE:
            RtlZeroMemory(pQueryAdapterInfo->pOutputData, pQueryAdapterInfo->OutputDataSize);
            if (pQueryAdapterInfo->OutputDataSize >= sizeof(ULONG))
                *(ULONG *)pQueryAdapterInfo->pOutputData = DriverOptions;
            return TraceDone(Record, STATUS_SUCCESS);

        case DXGKQAITYPE_DRIVERCAPS:
            return TraceDone(Record, QueryDriverCaps(Device, pQueryAdapterInfo->pOutputData, pQueryAdapterInfo->OutputDataSize));

        case DXGKQAITYPE_QUERYSEGMENT:
        case DXGKQAITYPE_QUERYSEGMENT3:
        case DXGKQAITYPE_QUERYSEGMENT4:
            return TraceDone(Record, QuerySegments(Device, pQueryAdapterInfo));

        case DXGKQAITYPE_NATIVE_FENCE_CAPS:
            if (!Device->NativeFences)
                return TraceDone(Record, STATUS_NOT_SUPPORTED);
            return TraceDone(Record, GpuQueryFenceCaps(pQueryAdapterInfo->pOutputData, pQueryAdapterInfo->OutputDataSize));

        case DXGKQAITYPE_NUMPOWERCOMPONENTS:
            if (!(DriverOptions & TESTGPU_OPTION_POWER))
                return TraceDone(Record, STATUS_NOT_SUPPORTED);
            if (pQueryAdapterInfo->OutputDataSize < sizeof(UINT))
                return TraceDone(Record, STATUS_BUFFER_TOO_SMALL);
            *(PUINT)pQueryAdapterInfo->pOutputData = min(PowerComponents, (DriverOptions & TESTGPU_OPTION_D3) ? TESTGPU_POWER_D3 + 1u : TESTGPU_POWER_OTHER + 1u);
            return TraceDone(Record, STATUS_SUCCESS);

        case DXGKQAITYPE_POWERCOMPONENTINFO:
            if (pQueryAdapterInfo->OutputDataSize < sizeof(DXGK_POWER_RUNTIME_COMPONENT) || pQueryAdapterInfo->InputDataSize < sizeof(UINT))
                return TraceDone(Record, STATUS_BUFFER_TOO_SMALL);
            return TraceDone(Record, DescribePowerComponent(*(PUINT)pQueryAdapterInfo->pInputData, pQueryAdapterInfo->pOutputData));

        /* Without performance states; Windows 11 starts no driver that has power components and fails this */
        case DXGKQAITYPE_POWERCOMPONENTPSTATEINFO:
            if (!(DriverOptions & TESTGPU_OPTION_POWER))
                return TraceDone(Record, STATUS_NOT_SUPPORTED);
            if (pQueryAdapterInfo->OutputDataSize < sizeof(DXGK_POWER_P_COMPONENT))
                return TraceDone(Record, STATUS_BUFFER_TOO_SMALL);
            RtlZeroMemory(pQueryAdapterInfo->pOutputData, sizeof(DXGK_POWER_P_COMPONENT));
            ((DXGK_POWER_P_COMPONENT *)pQueryAdapterInfo->pOutputData)->StateCount = PowerStates;
            ((DXGK_POWER_P_COMPONENT *)pQueryAdapterInfo->pOutputData)->States[0].OperatingFrequency = PowerStates ? 1000 : 0;
            return TraceDone(Record, STATUS_SUCCESS);

        case DXGKQAITYPE_GPUMMUCAPS:
            if (!(DriverOptions & TESTGPU_OPTION_GPU_MMU))
                return TraceDone(Record, STATUS_NOT_SUPPORTED);
            if (pQueryAdapterInfo->OutputDataSize < sizeof(DXGK_GPUMMUCAPS))
                return TraceDone(Record, STATUS_BUFFER_TOO_SMALL);
            GpuQueryMmuCaps(pQueryAdapterInfo->pOutputData);
            return TraceDone(Record, STATUS_SUCCESS);

        case DXGKQAITYPE_PAGETABLELEVELDESC:
            if (!(DriverOptions & TESTGPU_OPTION_GPU_MMU))
                return TraceDone(Record, STATUS_NOT_SUPPORTED);
            if (pQueryAdapterInfo->OutputDataSize < sizeof(DXGK_PAGE_TABLE_LEVEL_DESC) ||
                pQueryAdapterInfo->InputDataSize < sizeof(DXGK_QUERYPAGETABLELEVELDESCIN))
            {
                return TraceDone(Record, STATUS_BUFFER_TOO_SMALL);
            }
            return TraceDone(Record, GpuQueryPageTableLevel(((const DXGK_QUERYPAGETABLELEVELDESCIN *)pQueryAdapterInfo->pInputData)->LevelIndex,
                                                            pQueryAdapterInfo->pOutputData));

        case DXGKQAITYPE_PHYSICALADAPTERCAPS:
            if (pQueryAdapterInfo->OutputDataSize < RTL_SIZEOF_THROUGH_FIELD(DXGK_PHYSICALADAPTERCAPS, DxgkPhysicalAdapterHandle))
                return TraceDone(Record, STATUS_BUFFER_TOO_SMALL);
            RtlZeroMemory(Physical, pQueryAdapterInfo->OutputDataSize);
            Physical->NumExecutionNodes = TESTGPU_ENGINES;
            Physical->PagingNodeIndex = 1;
            Physical->DxgkPhysicalAdapterHandle = Device->Dxgk.DeviceHandle;
            if ((DriverOptions & TESTGPU_OPTION_GPU_MMU) &&
                pQueryAdapterInfo->OutputDataSize >= RTL_SIZEOF_THROUGH_FIELD(DXGK_PHYSICALADAPTERCAPS, Flags))
            {
                Physical->Flags.GpuMmuSupported = 1;
            }
            return TraceDone(Record, STATUS_SUCCESS);

        case DXGKQAITYPE_DISPLAY_DRIVERCAPS_EXTENSION:
            if (!(DriverOptions & TESTGPU_OPTION_TIMINGS))
                return TraceDone(Record, STATUS_NOT_SUPPORTED);
            if (pQueryAdapterInfo->OutputDataSize < sizeof(DXGK_DISPLAY_DRIVERCAPS_EXTENSION))
                return TraceDone(Record, STATUS_BUFFER_TOO_SMALL);
            RtlZeroMemory(pQueryAdapterInfo->pOutputData, pQueryAdapterInfo->OutputDataSize);
            ((DXGK_DISPLAY_DRIVERCAPS_EXTENSION *)pQueryAdapterInfo->pOutputData)->Value = DisplayCaps;
            return TraceDone(Record, STATUS_SUCCESS);

        case DXGKQAITYPE_INTEGRATED_DISPLAY_DESCRIPTOR2:
            if (!(DriverOptions & TESTGPU_OPTION_PANEL))
                return TraceDone(Record, STATUS_NOT_SUPPORTED);
            if (pQueryAdapterInfo->OutputDataSize < sizeof(*Panel) || pQueryAdapterInfo->InputDataSize < sizeof(DXGK_QUERYINTEGRATEDDISPLAYIN))
                return TraceDone(Record, STATUS_BUFFER_TOO_SMALL);
            if (((const DXGK_QUERYINTEGRATEDDISPLAYIN *)pQueryAdapterInfo->pInputData)->TargetId != TESTGPU_PANEL)
                return TraceDone(Record, STATUS_INVALID_PARAMETER);
            RtlZeroMemory(Panel, sizeof(*Panel));
            Panel->LinkCapabilities.HighColorSpace = 1;
            Panel->DisplayTechnology = DISPLAY_TECHNOLOGY_LCD;
            Panel->IntendedUsage = DISPLAY_USAGE_GENERIC;
            Panel->DescriptorType = DISPLAY_DESCRIPTOR_EDID;
            return TraceDone(Record, STATUS_SUCCESS);

        case DXGKQAITYPE_WDDMDEVICECAPS:
            if (pQueryAdapterInfo->OutputDataSize < sizeof(DXGK_WDDMDEVICECAPS))
                return TraceDone(Record, STATUS_BUFFER_TOO_SMALL);
            RtlZeroMemory(pQueryAdapterInfo->pOutputData, sizeof(DXGK_WDDMDEVICECAPS));
            ((DXGK_WDDMDEVICECAPS *)pQueryAdapterInfo->pOutputData)->WDDMVersion = DriverVersion;
            return TraceDone(Record, STATUS_SUCCESS);

        case DXGKQAITYPE_PHYSICAL_MEMORY_CAPS:
            if (!(DriverOptions & TESTGPU_OPTION_IOMMU))
                return TraceDone(Record, STATUS_NOT_SUPPORTED);
            if (pQueryAdapterInfo->OutputDataSize < sizeof(DXGK_PHYSICAL_MEMORY_CAPS))
                return TraceDone(Record, STATUS_BUFFER_TOO_SMALL);
            ((DXGK_PHYSICAL_MEMORY_CAPS *)pQueryAdapterInfo->pOutputData)->HighestVisibleAddress.QuadPart = (1ll << VisibleBits) - 1;
            return TraceDone(Record, STATUS_SUCCESS);

        case DXGKQAITYPE_IOMMU_CAPS:
            if (!(DriverOptions & TESTGPU_OPTION_IOMMU))
                return TraceDone(Record, STATUS_NOT_SUPPORTED);
            if (pQueryAdapterInfo->OutputDataSize < sizeof(DXGK_IOMMU_CAPS))
                return TraceDone(Record, STATUS_BUFFER_TOO_SMALL);
            ((DXGK_IOMMU_CAPS *)pQueryAdapterInfo->pOutputData)->Value = IommuCaps;
            return TraceDone(Record, STATUS_SUCCESS);

        default:
            return TraceDone(Record, STATUS_NOT_SUPPORTED);
    }
}

static NTSTATUS APIENTRY GpuBeginExclusiveAccess(IN_CONST_HANDLE hAdapter, IN_PDXGKARG_BEGINEXCLUSIVEACCESS pBeginExclusiveAccess)
{
    UNREFERENCED_PARAMETER(hAdapter);
    UNREFERENCED_PARAMETER(pBeginExclusiveAccess);
    return TraceDone(TRACE0(BeginExclusiveAccess), STATUS_SUCCESS);
}

static NTSTATUS APIENTRY GpuEndExclusiveAccess(IN_CONST_HANDLE hAdapter, IN_PDXGKARG_ENDEXCLUSIVEACCESS pEndExclusiveAccess)
{
    UNREFERENCED_PARAMETER(hAdapter);
    UNREFERENCED_PARAMETER(pEndExclusiveAccess);
    return TraceDone(TRACE0(EndExclusiveAccess), STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuGetNodeMetadata(IN_CONST_HANDLE hAdapter, UINT NodeOrdinalAndAdapterIndex,
                                     OUT_PDXGKARG_GETNODEMETADATA pGetNodeMetadata)
{
    PTESTGPU_TRACE_RECORD Record = TRACE1(GetNodeMetadata, NodeOrdinalAndAdapterIndex);
    static const DXGK_ENGINE_TYPE Types[TESTGPU_ENGINES] = {DXGK_ENGINE_TYPE_3D, DXGK_ENGINE_TYPE_COPY, DXGK_ENGINE_TYPE_OTHER};
    ULONG Node = NodeOrdinalAndAdapterIndex & 0xFFFF;

    if (Node >= TESTGPU_ENGINES)
        return TraceDone(Record, STATUS_INVALID_PARAMETER);
    RtlZeroMemory(pGetNodeMetadata, sizeof(*pGetNodeMetadata));
    pGetNodeMetadata->EngineType = Types[Node];
    pGetNodeMetadata->GpuMmuSupported = (DriverOptions & TESTGPU_OPTION_GPU_MMU) != 0;
    pGetNodeMetadata->Flags.ContextSchedulingSupported = ((PWDDMGPU_DEVICE)hAdapter)->HwScheduling;
    if (Types[Node] == DXGK_ENGINE_TYPE_OTHER)
        RtlCopyMemory(pGetNodeMetadata->FriendlyName, L"Test", sizeof(L"Test"));
    return TraceDone(Record, STATUS_SUCCESS);
}

static VOID UnmapFromProcess(PWDDMGPU_DEVICE Device)
{
    PAGED_CODE();
    if (Device->UserRegisters)
        Device->Dxgk.DxgkCbUnmapMemory(Device->Dxgk.DeviceHandle, Device->UserRegisters);
    if (Device->UserTrace)
        MmUnmapLockedPages(Device->UserTrace, Device->TraceMdl);
    if (Device->TraceMdl)
        IoFreeMdl(Device->TraceMdl);
    Device->UserRegisters = NULL;
    Device->UserTrace = NULL;
    Device->TraceMdl = NULL;
}

static NTSTATUS MapIntoProcess(PWDDMGPU_DEVICE Device, PTESTGPU_ESCAPE Escape)
{
    NTSTATUS Status;

    PAGED_CODE();
    /* The mapping of a process that is gone went with it */
    if (Device->TraceMdl)
        IoFreeMdl(Device->TraceMdl);
    Device->UserRegisters = NULL;
    Device->UserTrace = NULL;
    Device->TraceMdl = TraceDescribe();
    if (!Device->TraceMdl)
        return STATUS_INSUFFICIENT_RESOURCES;
    Status = Device->Dxgk.DxgkCbMapMemory(Device->Dxgk.DeviceHandle, Device->RegisterAddress, TESTGPU_REGISTER_SIZE, FALSE, TRUE,
                                          MmNonCached, &Device->UserRegisters);
    if (NT_SUCCESS(Status))
    {
        _SEH2_TRY
        {
            Device->UserTrace = MmMapLockedPagesSpecifyCache(Device->TraceMdl, UserMode, MmCached, NULL, FALSE,
                                                             NormalPagePriority | MdlMappingNoExecute);
            if (!Device->UserTrace)
                Status = STATUS_INSUFFICIENT_RESOURCES;
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            Status = _SEH2_GetExceptionCode();
        }
        _SEH2_END;
    }
    if (!NT_SUCCESS(Status))
    {
        UnmapFromProcess(Device);
        return Status;
    }
    Escape->First = (LONG64)(ULONG_PTR)Device->UserRegisters;
    Escape->Last = (LONG64)(ULONG_PTR)Device->UserTrace;
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY GpuEscape(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_ESCAPE pEscape)
{
    PWDDMGPU_DEVICE Device = (PWDDMGPU_DEVICE)hAdapter;
    PTESTGPU_ESCAPE Escape = pEscape->pPrivateDriverData;
    ULONG Header = FIELD_OFFSET(TESTGPU_ESCAPE, Records);

    if (!Escape || pEscape->PrivateDriverDataSize < Header || Escape->Magic != TESTGPU_ESCAPE_MAGIC)
        return STATUS_INVALID_PARAMETER;
    switch (Escape->Operation)
    {
        case TESTGPU_ESCAPE_READ:
        case TESTGPU_ESCAPE_WRITE:
            if (!Device->Registers)
                return STATUS_DEVICE_NOT_READY;
            if (Escape->Offset > TESTGPU_REGISTER_SIZE - sizeof(ULONG) || (Escape->Offset & (sizeof(ULONG) - 1)))
                return STATUS_INVALID_PARAMETER;
            if (Escape->Operation == TESTGPU_ESCAPE_READ)
                Escape->Value = GpuRead(Device, Escape->Offset);
            else
                GpuWrite(Device, Escape->Offset, Escape->Value);
            return STATUS_SUCCESS;

        case TESTGPU_ESCAPE_TRACE:
            TraceRead(Escape, (pEscape->PrivateDriverDataSize - Header) / sizeof(TESTGPU_TRACE_RECORD));
            return STATUS_SUCCESS;

        case TESTGPU_ESCAPE_MAP:
            if (!Device->Registers)
                return STATUS_DEVICE_NOT_READY;
            return MapIntoProcess(Device, Escape);

        case TESTGPU_ESCAPE_UNMAP:
            UnmapFromProcess(Device);
            return STATUS_SUCCESS;

        case TESTGPU_ESCAPE_DESCRIPTOR:
            if (Escape->Offset >= TESTGPU_HEADS || Escape->Count > TESTGPU_DESCRIPTOR_SIZE || Escape->Count % EDID_BLOCK ||
                pEscape->PrivateDriverDataSize - Header < Escape->Count)
            {
                return STATUS_INVALID_PARAMETER;
            }
            RtlCopyMemory(Device->Descriptor[Escape->Offset], Escape->Records, Escape->Count);
            Device->DescriptorLength[Escape->Offset] = Escape->Count;
            Device->RecommendedRate[Escape->Offset] = Escape->Value;
            return STATUS_SUCCESS;

        default:
            return STATUS_INVALID_PARAMETER;
    }
}

static NTSTATUS ControlVSync(PWDDMGPU_DEVICE Device, DXGK_INTERRUPT_TYPE Type, ULONG Heads, BOOLEAN Enable)
{
    switch (Type)
    {
        case DXGK_INTERRUPT_CRTC_VSYNC:
        case DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY:
        case DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2:
        case DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY3:
            /* Queued flips need every vertical blank, reported or not */
            if (Device->HwFlips)
                GpuReportFlips(Device, Heads, Enable);
            else
                GpuEnableInterrupts(Device, Enable ? Heads : 0, Enable ? 0 : Heads);
            return STATUS_SUCCESS;

        default:
            return STATUS_NOT_SUPPORTED;
    }
}

NTSTATUS APIENTRY GpuControlInterrupt(IN_CONST_HANDLE hAdapter, IN_CONST_DXGK_INTERRUPT_TYPE InterruptType, IN_BOOLEAN EnableInterrupt)
{
    PTESTGPU_TRACE_RECORD Record = TRACE2(ControlInterrupt, InterruptType, EnableInterrupt);

    return TraceDone(Record, ControlVSync((PWDDMGPU_DEVICE)hAdapter, InterruptType, VBLANK_IRQS, EnableInterrupt));
}

/* Windows 11 starts no driver of WDDM 2.0 without this and GpuSetStablePowerState */
NTSTATUS APIENTRY GpuCalibrateGpuClock(IN_CONST_HANDLE hAdapter, UINT32 NodeOrdinal, UINT32 EngineOrdinal,
                                       OUT_PDXGKARG_CALIBRATEGPUCLOCK pClockCalibration)
{
    PTESTGPU_TRACE_RECORD Record = TRACE2(CalibrateGpuClock, NodeOrdinal, EngineOrdinal);
    LARGE_INTEGER Frequency;
    LARGE_INTEGER Counter;

    UNREFERENCED_PARAMETER(hAdapter);
    if (NodeOrdinal >= TESTGPU_ENGINES || EngineOrdinal != 0)
        return TraceDone(Record, STATUS_INVALID_PARAMETER);
    Counter = KeQueryPerformanceCounter(&Frequency);
    pClockCalibration->GpuFrequency = Frequency.QuadPart;
    pClockCalibration->GpuClockCounter = Counter.QuadPart;
    pClockCalibration->CpuClockCounter = Counter.QuadPart;
    return TraceDone(Record, STATUS_SUCCESS);
}

VOID APIENTRY GpuSetStablePowerState(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_SETSTABLEPOWERSTATE pArgs)
{
    UNREFERENCED_PARAMETER(hAdapter);
    TRACE1(SetStablePowerState, pArgs->Enabled);
}

NTSTATUS APIENTRY GpuControlInterrupt2(IN_CONST_HANDLE hAdapter, IN_CONST_DXGKARG_CONTROLINTERRUPT2 InterruptControl)
{
    PTESTGPU_TRACE_RECORD Record = TRACE2(ControlInterrupt2, InterruptControl.InterruptType, InterruptControl.CrtcVsyncState);

    return TraceDone(Record, ControlVSync((PWDDMGPU_DEVICE)hAdapter, InterruptControl.InterruptType, VBLANK_IRQS,
                                          InterruptControl.CrtcVsyncState == DXGK_VSYNC_ENABLE));
}

NTSTATUS APIENTRY GpuControlInterrupt3(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_CONTROLINTERRUPT3 InterruptControl)
{
    PTESTGPU_TRACE_RECORD Record =
        TRACE3(ControlInterrupt3, InterruptControl->InterruptType, InterruptControl->CrtcVsyncState, InterruptControl->VidPnSourceId);

    if (InterruptControl->VidPnSourceId >= TESTGPU_HEADS && InterruptControl->VidPnSourceId != D3DDDI_ID_ALL)
        return TraceDone(Record, STATUS_INVALID_PARAMETER);
    return TraceDone(Record, ControlVSync((PWDDMGPU_DEVICE)hAdapter, InterruptControl->InterruptType,
                                          InterruptControl->VidPnSourceId == D3DDDI_ID_ALL ? VBLANK_IRQS :
                                          TESTGPU_IRQ_VBLANK(InterruptControl->VidPnSourceId),
                                          InterruptControl->CrtcVsyncState == DXGK_VSYNC_ENABLE));
}

static ULONG ReadOption(PUNICODE_STRING RegistryPath, PCWSTR Name, ULONG Default)
{
    RTL_QUERY_REGISTRY_TABLE Table[2];
    ULONG Value = Default;
    WCHAR Path[260];

    if (RegistryPath->Length >= sizeof(Path))
        return Default;
    RtlCopyMemory(Path, RegistryPath->Buffer, RegistryPath->Length);
    Path[RegistryPath->Length / sizeof(WCHAR)] = UNICODE_NULL;
    RtlZeroMemory(Table, sizeof(Table));
    Table[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK;
    Table[0].Name = (PWSTR)Name;
    Table[0].EntryContext = &Value;
    Table[0].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_DWORD;
    Table[0].DefaultData = &Default;
    Table[0].DefaultLength = sizeof(Default);
    if (!NT_SUCCESS(RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, Path, Table, NULL, NULL)))
        return Default;
    return Value;
}

DRIVER_INITIALIZE DriverEntry;
NTSTATUS NTAPI DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    DRIVER_INITIALIZATION_DATA Data;
    NTSTATUS Status;

    Status = TraceCreate();
    if (!NT_SUCCESS(Status))
        return Status;
    InterfaceVersion = ReadOption(RegistryPath, L"InterfaceVersion", InterfaceVersion);
    DriverVersion = ReadOption(RegistryPath, L"DriverVersion", DriverVersion);
    DriverOptions = ReadOption(RegistryPath, L"DriverOptions", 0);
    FeatureState = ReadOption(RegistryPath, L"FeatureState", FeatureState);
    LinkInfo = ReadOption(RegistryPath, L"LinkInfo", LinkInfo);
    LinkCapabilities = ReadOption(RegistryPath, L"LinkCapabilities", 0);
    PowerComponents = ReadOption(RegistryPath, L"PowerComponents", PowerComponents);
    PowerStates = ReadOption(RegistryPath, L"PowerStates", PowerStates);
    PowerFlags = ReadOption(RegistryPath, L"PowerFlags", 0);
    PowerSegment = ReadOption(RegistryPath, L"PowerSegment", PowerSegment);
    PowerMemory = ReadOption(RegistryPath, L"PowerMemory", PowerMemory);
    PanelLength = ReadOption(RegistryPath, L"PanelLength", 0);
    PanelType = ReadOption(RegistryPath, L"PanelType", TypeIntegratedDisplay);
    PanelTechnology = ReadOption(RegistryPath, L"PanelTechnology", D3DKMDT_VOT_INTERNAL);
    PanelCalls = ReadOption(RegistryPath, L"PanelCalls", 3);
    PanelAcpi = ReadOption(RegistryPath, L"PanelAcpi", 0);
    PanelAwareness = ReadOption(RegistryPath, L"PanelAwareness", HpdAwarenessAlwaysConnected);
    DisplayCaps = ReadOption(RegistryPath, L"DisplayCaps", DisplayCaps);
    if (DriverOptions & TESTGPU_OPTION_DEEP)
        LinkCapabilities |= 4;
    if (DriverOptions & (TESTGPU_OPTION_LINK | TESTGPU_OPTION_TIMINGS))
        InterfaceVersion = ReadOption(RegistryPath, L"InterfaceVersion", DXGKDDI_INTERFACE_VERSION_WDDM2_6);
    if (DriverOptions & TESTGPU_OPTION_GPU_MMU)
        DriverVersion = max(DriverVersion, DXGKDDI_WDDMv2);
    if (DriverOptions & TESTGPU_OPTION_TIMINGS)
        DriverVersion = ReadOption(RegistryPath, L"DriverVersion", DXGKDDI_WDDMv2_2);
    if (DriverOptions & TESTGPU_OPTION_IOMMU)
    {
        InterfaceVersion = ReadOption(RegistryPath, L"InterfaceVersion", DXGKDDI_INTERFACE_VERSION_WDDM3_0);
        DriverVersion = ReadOption(RegistryPath, L"DriverVersion", DXGKDDI_WDDMv3_0);
        IommuCaps = ReadOption(RegistryPath, L"IommuCaps", IommuCaps);
        VisibleBits = min(ReadOption(RegistryPath, L"VisibleBits", VisibleBits), 62);
    }

    RtlZeroMemory(&Data, sizeof(Data));
    Data.Version = InterfaceVersion;
    Data.DxgkDdiAddDevice = GpuAddDevice;
    Data.DxgkDdiStartDevice = GpuStartDevice;
    Data.DxgkDdiStopDevice = GpuStopDevice;
    Data.DxgkDdiRemoveDevice = GpuRemoveDevice;
    Data.DxgkDdiDispatchIoRequest = GpuDispatchIoRequest;
    Data.DxgkDdiInterruptRoutine = GpuInterrupt;
    Data.DxgkDdiDpcRoutine = GpuDpc;
    Data.DxgkDdiQueryChildRelations = GpuQueryChildRelations;
    Data.DxgkDdiQueryChildStatus = GpuQueryChildStatus;
    Data.DxgkDdiQueryDeviceDescriptor = GpuQueryDeviceDescriptor;
    Data.DxgkDdiSetPowerState = GpuSetPowerState;
    Data.DxgkDdiResetDevice = GpuResetDevice;
    Data.DxgkDdiUnload = GpuUnload;
    Data.DxgkDdiQueryAdapterInfo = GpuQueryAdapterInfo;
    Data.DxgkDdiCreateDevice = GpuCreateDevice;
    Data.DxgkDdiCreateAllocation = GpuCreateAllocation;
    Data.DxgkDdiDestroyAllocation = GpuDestroyAllocation;
    Data.DxgkDdiDescribeAllocation = GpuDescribeAllocation;
    Data.DxgkDdiGetStandardAllocationDriverData = GpuGetStandardAllocation;
    Data.DxgkDdiPatch = GpuPatch;
    Data.DxgkDdiSubmitCommand = GpuSubmitCommand;
    Data.DxgkDdiPreemptCommand = GpuPreemptCommand;
    Data.DxgkDdiBuildPagingBuffer = GpuBuildPagingBuffer;
    Data.DxgkDdiSetPalette = GpuSetPalette;
    Data.DxgkDdiSetPointerPosition = GpuSetPointerPosition;
    Data.DxgkDdiSetPointerShape = GpuSetPointerShape;
    Data.DxgkDdiResetFromTimeout = GpuResetFromTimeout;
    Data.DxgkDdiRestartFromTimeout = GpuRestartFromTimeout;
    Data.DxgkDdiEscape = GpuEscape;
    Data.DxgkDdiCollectDbgInfo = GpuCollectDbgInfo;
    Data.DxgkDdiQueryCurrentFence = GpuQueryCurrentFence;
    Data.DxgkDdiIsSupportedVidPn = GpuIsSupportedVidPn;
    Data.DxgkDdiRecommendFunctionalVidPn = GpuRecommendFunctionalVidPn;
    Data.DxgkDdiEnumVidPnCofuncModality = GpuEnumVidPnCofuncModality;
    Data.DxgkDdiSetVidPnSourceAddress = GpuSetVidPnSourceAddress;
    Data.DxgkDdiSetVidPnSourceVisibility = GpuSetVidPnSourceVisibility;
    Data.DxgkDdiCommitVidPn = GpuCommitVidPn;
    Data.DxgkDdiUpdateActiveVidPnPresentPath = GpuUpdateActiveVidPnPresentPath;
    Data.DxgkDdiRecommendMonitorModes = GpuRecommendMonitorModes;
    Data.DxgkDdiRecommendVidPnTopology = GpuRecommendVidPnTopology;
    Data.DxgkDdiGetScanLine = GpuGetScanLine;
    Data.DxgkDdiControlInterrupt = GpuControlInterrupt;
    Data.DxgkDdiDestroyDevice = GpuDestroyDevice;
    Data.DxgkDdiOpenAllocation = GpuOpenAllocation;
    Data.DxgkDdiCloseAllocation = GpuCloseAllocation;
    Data.DxgkDdiRender = GpuRender;
    Data.DxgkDdiPresent = GpuPresent;
    Data.DxgkDdiCreateContext = GpuCreateContext;
    Data.DxgkDdiDestroyContext = GpuDestroyContext;
    Data.DxgkDdiQueryVidPnHWCapability = GpuQueryVidPnHWCapability;
    Data.DxgkDdiQueryDependentEngineGroup = GpuQueryDependentEngineGroup;
    Data.DxgkDdiQueryEngineStatus = GpuQueryEngineStatus;
    Data.DxgkDdiResetEngine = GpuResetEngine;
    Data.DxgkDdiCancelCommand = GpuCancelCommand;
    Data.DxgkDdiGetNodeMetadata = GpuGetNodeMetadata;
    Data.DxgkDdiControlInterrupt2 = GpuControlInterrupt2;
    if (DriverOptions & TESTGPU_OPTION_MPO)
    {
        Data.DxgkDdiCheckMultiPlaneOverlaySupport = GpuCheckMpoSupport;
        Data.DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay = GpuSetVidPnSourceAddressMpo;
    }
    Data.DxgkDdiControlInterrupt3 = GpuControlInterrupt3;
    Data.DxgkDdiCalibrateGpuClock = GpuCalibrateGpuClock;
    Data.DxgkDdiSetStablePowerState = GpuSetStablePowerState;
    if (DriverOptions & TESTGPU_OPTION_IOMMU)
    {
        Data.DxgkDdiBeginExclusiveAccess = GpuBeginExclusiveAccess;
        Data.DxgkDdiEndExclusiveAccess = GpuEndExclusiveAccess;
    }
    if (DriverOptions & TESTGPU_OPTION_POWER)
    {
        Data.DxgkDdiSetPowerComponentFState = GpuSetPowerComponentFState;
        Data.DxgkDdiSetPowerPState = GpuSetPowerPState;
        Data.DxgkDdiPowerRuntimeControlRequest = GpuPowerRuntimeControlRequest;
        Data.DxgkDdiPowerRuntimeSetDeviceHandle = GpuPowerRuntimeSetDeviceHandle;
    }
    if (DriverOptions & TESTGPU_OPTION_GPU_MMU)
    {
        Data.DxgkDdiCreateProcess = GpuCreateProcess;
        Data.DxgkDdiDestroyProcess = GpuDestroyProcess;
        Data.DxgkDdiGetRootPageTableSize = GpuGetRootPageTableSize;
        Data.DxgkDdiSetRootPageTable = GpuSetRootPageTable;
        Data.DxgkDdiSubmitCommandVirtual = GpuSubmitCommandVirtual;
    }
    if (LinkInfo && ((DriverOptions & TESTGPU_OPTION_LINK) || DriverVersion >= DXGKDDI_WDDMv3_2))
        Data.DxgkDdiUpdateMonitorLinkInfo = GpuUpdateMonitorLinkInfo;
    if (DriverOptions & TESTGPU_OPTION_HWSCH)
    {
        Data.DxgkDdiCreateHwContext = GpuCreateHwContext;
        Data.DxgkDdiDestroyHwContext = GpuDestroyHwContext;
        Data.DxgkDdiCreateHwQueue = GpuCreateHwQueue;
        Data.DxgkDdiDestroyHwQueue = GpuDestroyHwQueue;
        Data.DxgkDdiSubmitCommandToHwQueue = GpuSubmitCommandToHwQueue;
        Data.DxgkDdiSwitchToHwContextList = GpuSwitchToHwContextList;
        Data.DxgkDdiUpdateHwContextState = GpuUpdateHwContextState;
        Data.DxgkDdiResetHwEngine = GpuResetHwEngine;
        Data.DxgkDdiResumeHwEngine = GpuResumeHwEngine;
        Data.DxgkDdiSetSchedulingLogBuffer = GpuSetSchedulingLogBuffer;
        Data.DxgkDdiSetupPriorityBands = GpuSetupPriorityBands;
        Data.DxgkDdiNotifyFocusPresent = GpuNotifyFocusPresent;
        Data.DxgkDdiSetContextSchedulingProperties = GpuSetContextSchedulingProperties;
        Data.DxgkDdiSuspendContext = GpuSuspendContext;
        Data.DxgkDdiResumeContext = GpuResumeContext;
        Data.DxgkDdiPresentToHwQueue = GpuPresentToHwQueue;
        Data.DxgkDdiSignalMonitoredFence = GpuSignalMonitoredFence;
    }
    if ((DriverOptions & TESTGPU_OPTION_PANEL) && (PanelCalls & 2))
        Data.DxgkDdiNotifyAcpiEvent = GpuNotifyAcpiEvent;
    if ((DriverOptions & (TESTGPU_OPTION_FLIPS | TESTGPU_OPTION_FENCES)) || ((DriverOptions & TESTGPU_OPTION_PANEL) && (PanelCalls & 1)))
        Data.DxgkDdiQueryInterface = GpuQueryInterface;
    if (DriverOptions & TESTGPU_OPTION_FENCES)
    {
        Data.DxgkDdiCreateNativeFence = GpuCreateNativeFence;
        Data.DxgkDdiDestroyNativeFence = GpuDestroyNativeFence;
        Data.DxgkDdiOpenNativeFence = GpuOpenNativeFence;
        Data.DxgkDdiCloseNativeFence = GpuCloseNativeFence;
        Data.DxgkDdiUpdateMonitoredValues = GpuUpdateMonitoredValues;
        Data.DxgkDdiUpdateCurrentValuesFromCpu = GpuUpdateCurrentValues;
        Data.DxgkDdiSetNativeFenceLogBuffer = GpuSetNativeFenceLogBuffer;
        Data.DxgkDdiUpdateNativeFenceLogs = GpuUpdateNativeFenceLogs;
    }
    if (DriverOptions & TESTGPU_OPTION_FLIPS)
    {
        Data.DxgkDdiSetFlipQueueLogBuffer = GpuSetFlipQueueLogBuffer;
        Data.DxgkDdiUpdateFlipQueueLog = GpuUpdateFlipQueueLog;
        Data.DxgkDdiCancelFlips = GpuCancelFlips;
        Data.DxgkDdiSetInterruptTargetPresentId = GpuSetInterruptTargetPresentId;
    }
    if (DriverOptions & TESTGPU_OPTION_TIMINGS)
    {
        Data.DxgkDdiSetTimingsFromVidPn = GpuSetTimings;
        Data.DxgkDdiDisplayDetectControl = GpuDisplayDetectControl;
        Data.DxgkDdiQueryConnectionChange = GpuQueryConnectionChange;
        Data.DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay3 = GpuSetVidPnSourceAddressMpo3;
        Data.DxgkDdiCheckMultiPlaneOverlaySupport3 = GpuCheckMpoSupport3;
        Data.DxgkDdiPostMultiPlaneOverlayPresent = GpuPostMpoPresent;
        Data.DxgkDdiValidateUpdateAllocationProperty = GpuValidateAllocationProperty;
        Data.DxgkDdiGetMultiPlaneOverlayCaps = GpuGetMpoCaps;
        Data.DxgkDdiGetPostCompositionCaps = GpuGetPostCompositionCaps;
        Data.DxgkDdiSetTargetGamma = GpuSetTargetGamma;
        Data.DxgkDdiSetTargetContentType = GpuSetTargetContentType;
        Data.DxgkDdiSetTargetAnalogCopyProtection = GpuSetTargetCopyProtection;
        Data.DxgkDdiSetTargetAdjustedColorimetry = GpuSetTargetColorimetry;
        Data.DxgkDdiControlModeBehavior = GpuControlModeBehavior;
    }
    return DxgkInitialize(DriverObject, RegistryPath, &Data);
}
