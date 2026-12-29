/*
 * PROJECT:     LiberNT WDDM tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Hardware scheduling of the test GPU's miniport: hardware queues, their packets and context states
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "wddmgpu.h"

/* Marks the fences of packets from hardware queues, which the graphics kernel does not number */
#define HW_FENCE    0x80000000

C_ASSERT((WDDMGPU_HW_PACKETS & (WDDMGPU_HW_PACKETS - 1)) == 0);
C_ASSERT(WDDMGPU_HW_PACKETS > TESTGPU_ENGINE_QUEUE);

VOID GpuOfferFeature(PWDDMGPU_DEVICE Device, DXGK_FEATURE_ID Feature)
{
    DXGKARGCB_QUERYFEATURESUPPORT Query = {Device->Dxgk.DeviceHandle, Feature, FeatureState, FALSE};
    DXGKARGCB_ISFEATUREENABLED Enabled = {Device->Dxgk.DeviceHandle, Feature, FALSE};
    NTSTATUS Status = STATUS_NOT_SUPPORTED;
    ULONG Callback = 0, Allowed = 0;

    ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    if (Device->Dxgk.DxgkCbQueryFeatureSupport)
    {
        Callback = 1;
        Status = Device->Dxgk.DxgkCbQueryFeatureSupport(&Query);
        Allowed = Query.Enabled;
    }
    else if (Device->Dxgk.DxgkCbIsFeatureEnabled)
    {
        Callback = 2;
        Status = Device->Dxgk.DxgkCbIsFeatureEnabled(&Enabled);
        Allowed = Enabled.Enabled;
    }
    TraceDone(TRACE4(OfferFeature, Feature, Callback, Allowed, Status), Status);
    if (!NT_SUCCESS(Status))
        return;
    if (Feature == DXGK_FEATURE_HWSCH)
        Device->HwScheduling = Allowed != 0;
    if (Feature == DXGK_FEATURE_HWFLIPQUEUE)
        Device->HwFlips = Allowed != 0;
}

static BOOLEAN SupportsFeature(DXGK_FEATURE_ID Feature)
{
    return (Feature == DXGK_FEATURE_HWSCH && (DriverOptions & TESTGPU_OPTION_HWSCH)) ||
           (Feature == DXGK_FEATURE_HWFLIPQUEUE && (DriverOptions & TESTGPU_OPTION_FLIPS)) ||
           (Feature == DXGK_FEATURE_NATIVE_FENCE && (DriverOptions & TESTGPU_OPTION_FENCES));
}

static NTSTATUS APIENTRY GpuQueryFeatureSupport(IN_CONST_HANDLE hAdapter, INOUT_PDXGKARG_QUERYFEATURESUPPORT pArgs)
{
    PTESTGPU_TRACE_RECORD Record = TRACE4(QueryFeatureSupport, pArgs->FeatureId, pArgs->MinSupportedVersion, pArgs->MaxSupportedVersion,
                                          pArgs->AllowExperimental);

    UNREFERENCED_PARAMETER(hAdapter);
    pArgs->SupportedByDriver = SupportsFeature(pArgs->FeatureId);
    pArgs->SupportedOnCurrentConfig = pArgs->SupportedByDriver;
    if (pArgs->SupportedByDriver)
        pArgs->MinSupportedVersion = pArgs->MaxSupportedVersion = 1;
    return TraceDone(Record, STATUS_SUCCESS);
}

static NTSTATUS APIENTRY GpuQueryFeatureInterface(IN_CONST_HANDLE hAdapter, INOUT_PDXGKARG_QUERYFEATUREINTERFACE pArgs)
{
    UNREFERENCED_PARAMETER(hAdapter);
    UNREFERENCED_PARAMETER(pArgs);
    return STATUS_NOT_SUPPORTED;
}

static VOID NTAPI KeepInterface(PVOID Context)
{
    UNREFERENCED_PARAMETER(Context);
}

NTSTATUS APIENTRY GpuQueryInterface(PVOID MiniportDeviceContext, PQUERY_INTERFACE QueryInterface)
{
    PTESTGPU_TRACE_RECORD Record =
        TRACE4(QueryInterface, QueryInterface->InterfaceType->Data1, QueryInterface->Size, QueryInterface->Version, QueryInterface->DeviceUid);
    DXGKDDI_FEATURE_INTERFACE *Feature = (DXGKDDI_FEATURE_INTERFACE *)QueryInterface->Interface;

    if (!IsEqualGUID(QueryInterface->InterfaceType, &GUID_WDDM_INTERFACE_FEATURE) || QueryInterface->Size < sizeof(*Feature))
        return TraceDone(Record, STATUS_NOT_SUPPORTED);
    Feature->Size = sizeof(*Feature);
    Feature->Version = DXGK_FEATURE_INTERFACE_VERSION_1;
    Feature->Context = MiniportDeviceContext;
    Feature->InterfaceReference = KeepInterface;
    Feature->InterfaceDereference = KeepInterface;
    Feature->QueryFeatureSupport = GpuQueryFeatureSupport;
    Feature->QueryFeatureInterface = GpuQueryFeatureInterface;
    return TraceDone(Record, STATUS_SUCCESS);
}

/* The way of WDDM 3.2: the graphics kernel asks GpuQueryFeatureSupport what the driver can do before it answers */
VOID GpuAskForFeatures(PWDDMGPU_DEVICE Device)
{
    static const DXGK_FEATURE_ID Features[] = {DXGK_FEATURE_HWSCH, DXGK_FEATURE_HWFLIPQUEUE, DXGK_FEATURE_NATIVE_FENCE};
    DXGK_FEATURE_INTERFACE Interface = {sizeof(Interface), DXGK_FEATURE_INTERFACE_VERSION_1};
    DXGKARGCB_ISFEATUREENABLED2 Args;
    NTSTATUS Status;
    ULONG Index;

    ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    Status = Device->Dxgk.DxgkCbQueryServices(Device->Dxgk.DeviceHandle, DxgkServicesFeature, (PINTERFACE)&Interface);
    if (!NT_SUCCESS(Status) || !Interface.IsFeatureEnabled)
    {
        TraceDone(TRACE2(FeatureEnabled, MAXULONG, Status), Status);
        return;
    }
    for (Index = 0; Index < RTL_NUMBER_OF(Features); Index++)
    {
        if (!SupportsFeature(Features[Index]))
            continue;
        RtlZeroMemory(&Args, sizeof(Args));
        Args.FeatureId = Features[Index];
        Status = Interface.IsFeatureEnabled(Device->Dxgk.DeviceHandle, &Args);
        TraceDone(TRACE6(FeatureEnabled, Features[Index], Status, Args.Result.Enabled, Args.Result.Version, Args.Result.SupportedByDriver,
                         Args.Result.SupportedOnCurrentConfig), Status);
        if (!NT_SUCCESS(Status))
            continue;
        if (Features[Index] == DXGK_FEATURE_HWSCH)
            Device->HwScheduling = Args.Result.Enabled;
        if (Features[Index] == DXGK_FEATURE_HWFLIPQUEUE)
            Device->HwFlips = Args.Result.Enabled;
        if (Features[Index] == DXGK_FEATURE_NATIVE_FENCE && Args.Result.Enabled)
        {
            Device->NativeFences = TRUE;
            GpuQueryFenceInterface(Device, &Interface);
        }
    }
}

VOID GpuCompleteHwPackets(PWDDMGPU_DEVICE Device, ULONG Node, ULONG Fence)
{
    PWDDMGPU_ENGINE Engine = &Device->Engines[Node];
    DXGKARGCB_NOTIFY_INTERRUPT_DATA Data;

    ASSERT(Fence & HW_FENCE);
    while (Engine->HwCompleted != Fence)
    {
        WDDMGPU_HW_PACKET *Packet = &Engine->HwPackets[++Engine->HwCompleted & (WDDMGPU_HW_PACKETS - 1)];

        if (Packet->Queue)
            TRACE4(NotifyFenceSignaled, Node, Packet->Queue, Packet->Value, Packet->Flags);
    }
    RtlZeroMemory(&Data, sizeof(Data));
    Data.InterruptType = DXGK_INTERRUPT_MONITORED_FENCE_SIGNALED;
    Data.MonitoredFenceSignaled.NodeOrdinal = Node;
    if (Device->NativeFences)
    {
        Data.InterruptType = DXGK_INTERRUPT_NATIVE_FENCE_SIGNALED;
        Data.NativeFenceSignaled.NodeOrdinal = Node;
        Data.Flags.EvaluateLegacyMonitoredFences = 1;
    }
    Device->Dxgk.DxgkCbNotifyInterrupt(Device->Dxgk.DeviceHandle, &Data);
}

/* The engine then leaves the packet out, as after other faults, but the fence of its queue stays behind */
BOOLEAN GpuNotifyHwPageFault(PWDDMGPU_DEVICE Device, ULONG Node, ULONG Fence)
{
    const WDDMGPU_HW_PACKET *Packet = &Device->Engines[Node].HwPackets[Fence & (WDDMGPU_HW_PACKETS - 1)];
    DXGKARGCB_NOTIFY_INTERRUPT_DATA Data;

    if (!(Fence & HW_FENCE))
        return FALSE;
    RtlZeroMemory(&Data, sizeof(Data));
    Data.InterruptType = DXGK_INTERRUPT_HWQUEUE_PAGE_FAULTED;
    Data.HwQueuePageFaulted.FaultedFenceId = Packet->Value;
    Data.HwQueuePageFaulted.FaultedVirtualAddress = GpuRead(Device, TESTGPU_ENGINE(Node, TESTGPU_ENGINE_FAULT_LOW)) |
        (ULONG64)GpuRead(Device, TESTGPU_ENGINE(Node, TESTGPU_ENGINE_FAULT_HIGH)) << 32;
    Data.HwQueuePageFaulted.FaultedHwQueue = ((PWDDMGPU_HW_QUEUE)Packet->Queue)->System;
    Data.HwQueuePageFaulted.NodeOrdinal = Node;
    Data.HwQueuePageFaulted.FaultedPipelineStage = DXGK_RENDER_PIPELINE_STAGE_UNKNOWN;
    if (GpuRead(Device, TESTGPU_ENGINE(Node, TESTGPU_ENGINE_FAULT_CAUSE)) == TESTGPU_FAULT_READ_ONLY)
        Data.HwQueuePageFaulted.PageFaultFlags = DXGK_PAGE_FAULT_WRITE;
    Data.HwQueuePageFaulted.FaultErrorCode.GeneralErrorCode = DXGK_GENERAL_ERROR_PAGE_FAULT;
    TRACE5(NotifyPageFaulted, Node, Packet->Value, Data.HwQueuePageFaulted.FaultedVirtualAddress,
           Data.HwQueuePageFaulted.PageFaultFlags, Packet->Queue);
    Device->Dxgk.DxgkCbNotifyInterrupt(Device->Dxgk.DeviceHandle, &Data);
    GpuWrite(Device, TESTGPU_ENGINE(Node, TESTGPU_ENGINE_SKIP), 1);
    return TRUE;
}

NTSTATUS APIENTRY GpuCreateHwContext(IN_CONST_HANDLE hDevice, INOUT_PDXGKARG_CREATEHWCONTEXT pCreateContext)
{
    PTESTGPU_TRACE_RECORD Record = TRACE4(CreateHwContext, pCreateContext->NodeOrdinal, pCreateContext->EngineAffinity,
                                          pCreateContext->Flags.Value, pCreateContext->PrivateDriverDataSize);

    UNREFERENCED_PARAMETER(hDevice);
    return TraceDone(Record, STATUS_NOT_SUPPORTED);
}

NTSTATUS APIENTRY GpuDestroyHwContext(IN_CONST_HANDLE hHwContext)
{
    return TraceDone(TRACE1(DestroyHwContext, hHwContext), STATUS_NOT_SUPPORTED);
}

NTSTATUS APIENTRY GpuCreateHwQueue(IN_CONST_HANDLE hHwContext, INOUT_PDXGKARG_CREATEHWQUEUE pCreateHwQueue)
{
    PWDDMGPU_CONTEXT Context = (PWDDMGPU_CONTEXT)hHwContext;
    PTESTGPU_TRACE_RECORD Record =
        TRACE7(CreateHwQueue, Context, Context->Node, pCreateHwQueue->Flags.Value, pCreateHwQueue->PrivateDriverDataSize,
               pCreateHwQueue->hHwQueueProgressFence, pCreateHwQueue->HwQueueProgressFenceCPUVirtualAddress,
               pCreateHwQueue->HwQueueProgressFenceGPUVirtualAddress);
    PWDDMGPU_HW_QUEUE Queue = ExAllocatePoolWithTag(NonPagedPoolNx, sizeof(*Queue), WDDMGPU_TAG);

    if (!Queue)
        return TraceDone(Record, STATUS_NO_MEMORY);
    Queue->Context = Context;
    Queue->System = pCreateHwQueue->hHwQueue;
    pCreateHwQueue->hHwQueue = Queue;
    return TraceDone(Record, STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuDestroyHwQueue(IN_CONST_HANDLE hHwQueue)
{
    PWDDMGPU_HW_QUEUE Queue = (PWDDMGPU_HW_QUEUE)hHwQueue;
    PTESTGPU_TRACE_RECORD Record = TRACE2(DestroyHwQueue, Queue, Queue->Context->Node);

    ExFreePoolWithTag(Queue, WDDMGPU_TAG);
    return TraceDone(Record, STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuSubmitCommandToHwQueue(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_SUBMITCOMMANDTOHWQUEUE pSubmitCommand)
{
    PWDDMGPU_DEVICE Device = (PWDDMGPU_DEVICE)hAdapter;
    PWDDMGPU_HW_QUEUE Queue = (PWDDMGPU_HW_QUEUE)pSubmitCommand->hHwQueue;
    PWDDMGPU_CONTEXT Context = Queue->Context;
    PWDDMGPU_ENGINE Engine = &Device->Engines[Context->Node];
    PTESTGPU_TRACE_RECORD Record =
        TRACE7(SubmitCommandToHwQueue, Queue, Context->Node, pSubmitCommand->HwQueueProgressFenceId, pSubmitCommand->Flags.Value,
               pSubmitCommand->DmaBufferSize, pSubmitCommand->DmaBufferVirtualAddress, Context->Root);
    WDDMGPU_HW_PACKET *Packet;
    KIRQL OldIrql;

    KeAcquireSpinLock(&Device->HwLock, &OldIrql);
    Packet = &Engine->HwPackets[++Engine->HwSubmitted & (WDDMGPU_HW_PACKETS - 1)];
    Packet->Queue = Queue;
    Packet->Value = pSubmitCommand->HwQueueProgressFenceId;
    Packet->Flags = pSubmitCommand->Flags.Value;
    Packet->Length = pSubmitCommand->DmaBufferSize;
    Packet->Address = pSubmitCommand->DmaBufferVirtualAddress;
    Packet->Root = Context->Root;
    KeMemoryBarrier();
    GpuSubmit(Device, Context->Node, pSubmitCommand->DmaBufferVirtualAddress, Context->Root, pSubmitCommand->DmaBufferSize,
              Engine->HwSubmitted);
    KeReleaseSpinLock(&Device->HwLock, OldIrql);
    return TraceDone(Record, STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuSwitchToHwContextList(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_SWITCHTOHWCONTEXTLIST pHwContextList)
{
    UNREFERENCED_PARAMETER(hAdapter);
    return TraceDone(TRACE4(SwitchToHwContextList, pHwContextList->NodeOrdinal, pHwContextList->EngineOrdinal,
                            pHwContextList->hHwContextFirst, pHwContextList->hHwContextSecond), STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuUpdateHwContextState(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_UPDATEHWCONTEXTSTATE pUpdateHwContextState)
{
    UNREFERENCED_PARAMETER(hAdapter);
    return TraceDone(TRACE4(UpdateHwContextState, pUpdateHwContextState->hHwContext, pUpdateHwContextState->ContextSwitchFence,
                            pUpdateHwContextState->Priority, pUpdateHwContextState->Flags.Value), STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuResetHwEngine(IN_CONST_HANDLE hAdapter, INOUT_PDXGKARG_RESETHWENGINE pResetHwEngine)
{
    PWDDMGPU_DEVICE Device = (PWDDMGPU_DEVICE)hAdapter;
    PTESTGPU_TRACE_RECORD Record = TRACE2(ResetHwEngine, pResetHwEngine->NodeOrdinal, pResetHwEngine->EngineOrdinal);

    PWDDMGPU_ENGINE Engine;
    DXGKARGCB_INVALIDATEHWCONTEXT Invalid = {0};
    PWDDMGPU_CONTEXT Guilty = NULL;
    WDDMGPU_HW_PACKET *Packet;
    NTSTATUS Status;
    KIRQL OldIrql;
    ULONG Index;

    ASSERT(pResetHwEngine->NodeOrdinal < TESTGPU_ENGINES);
    Engine = &Device->Engines[pResetHwEngine->NodeOrdinal];
    KeAcquireSpinLock(&Device->HwLock, &OldIrql);
    GpuWrite(Device, TESTGPU_ENGINE(pResetHwEngine->NodeOrdinal, TESTGPU_ENGINE_RESET), 1);
    /* The oldest packet ran. All of its context leave the engine, those of others wait for GpuResumeHwEngine */
    for (Index = Engine->HwCompleted; Index != Engine->HwSubmitted;)
    {
        Packet = &Engine->HwPackets[++Index & (WDDMGPU_HW_PACKETS - 1)];
        if (!Packet->Queue)
            continue;
        if (!Guilty)
            Guilty = ((PWDDMGPU_HW_QUEUE)Packet->Queue)->Context;
        if (((PWDDMGPU_HW_QUEUE)Packet->Queue)->Context == Guilty)
            Packet->Queue = NULL;
    }
    KeReleaseSpinLock(&Device->HwLock, OldIrql);
    if (Guilty)
    {
        Invalid.hAdapter = Device->Dxgk.DeviceHandle;
        Invalid.hHwContext = Guilty->System;
        Status = Device->Dxgk.DxgkCbInvalidateHwContext(&Invalid);
        TraceDone(TRACE3(InvalidateHwContext, Guilty, Guilty->System, Status), Status);
    }
    return TraceDone(Record, STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuResumeHwEngine(IN_CONST_HANDLE hAdapter, INOUT_PDXGKARG_RESUMEHWENGINE pResumeHwEngine)
{
    PWDDMGPU_DEVICE Device = (PWDDMGPU_DEVICE)hAdapter;
    PTESTGPU_TRACE_RECORD Record = TRACE2(ResumeHwEngine, pResumeHwEngine->NodeOrdinal, pResumeHwEngine->EngineOrdinal);
    PWDDMGPU_ENGINE Engine = &Device->Engines[pResumeHwEngine->NodeOrdinal];
    KIRQL OldIrql;
    ULONG Index;

    KeAcquireSpinLock(&Device->HwLock, &OldIrql);
    for (Index = Engine->HwCompleted; Index != Engine->HwSubmitted;)
    {
        const WDDMGPU_HW_PACKET *Packet = &Engine->HwPackets[++Index & (WDDMGPU_HW_PACKETS - 1)];

        if (Packet->Queue)
            GpuSubmit(Device, pResumeHwEngine->NodeOrdinal, Packet->Address, Packet->Root, Packet->Length, Index);
    }
    KeReleaseSpinLock(&Device->HwLock, OldIrql);
    return TraceDone(Record, STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuSetSchedulingLogBuffer(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_SETSCHEDULINGLOGBUFFER pSetSchedulingLogBuffer)
{
    UNREFERENCED_PARAMETER(hAdapter);
    return TraceDone(TRACE6(SetSchedulingLogBuffer, pSetSchedulingLogBuffer->NodeOrdinal, pSetSchedulingLogBuffer->EngineOrdinal,
                            pSetSchedulingLogBuffer->NumberOfEntries, pSetSchedulingLogBuffer->LogBufferCpuVa,
                            pSetSchedulingLogBuffer->LogBufferGpuVa, pSetSchedulingLogBuffer->InterruptEntry), STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuSetupPriorityBands(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_SETUPPRIORITYBANDS pSetupPriorityBands)
{
    ULONG Band;

    UNREFERENCED_PARAMETER(hAdapter);
    for (Band = 0; Band < DXGK_SCHEDULING_PRIORITY_BAND_COUNT; Band++)
    {
        TraceDone(TRACE5(SetupPriorityBands, Band, pSetupPriorityBands->gracePeriodForBand[Band],
                         pSetupPriorityBands->processQuantumForBand[Band], pSetupPriorityBands->processGracePeriodForBand[Band],
                         pSetupPriorityBands->targetNormalBandPercentage), STATUS_SUCCESS);
    }
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY GpuNotifyFocusPresent(IN_CONST_HANDLE hAdapter)
{
    UNREFERENCED_PARAMETER(hAdapter);
    return TraceDone(TRACE0(NotifyFocusPresent), STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuSetContextSchedulingProperties(IN_CONST_HANDLE hAdapter,
                                                    IN_CONST_PDXGKARG_SETCONTEXTSCHEDULINGPROPERTIES pProperties)
{
    UNREFERENCED_PARAMETER(hAdapter);
    return TraceDone(TRACE7(SetContextSchedulingProperties, pProperties->hContext, pProperties->priorityBand,
                            (LONG64)pProperties->realtimeBandPriorityLevel, (LONG64)pProperties->inProcessPriority, pProperties->quantum,
                            pProperties->gracePeriodSamePriority, pProperties->gracePeriodLowerPriority), STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuSuspendContext(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_SUSPENDCONTEXT pSuspendContext)
{
    UNREFERENCED_PARAMETER(hAdapter);
    return TraceDone(TRACE2(SuspendContext, pSuspendContext->hContext, pSuspendContext->contextSuspendFence), STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuResumeContext(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_RESUMECONTEXT pResumeContext)
{
    UNREFERENCED_PARAMETER(hAdapter);
    return TraceDone(TRACE1(ResumeContext, pResumeContext->hContext), STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuPresentToHwQueue(IN_CONST_HANDLE hHwQueue, INOUT_PDXGKARG_PRESENT pPresent)
{
    PWDDMGPU_HW_QUEUE Queue = (PWDDMGPU_HW_QUEUE)hHwQueue;

    return GpuBuildPresent(Queue->Context, pPresent, TRACE7(PresentToHwQueue, Queue, pPresent->Flags.Value, pPresent->DmaSize,
                           pPresent->FlipInterval, pPresent->SubRectCnt, pPresent->PatchLocationListOutSize, pPresent->MultipassOffset));
}

NTSTATUS APIENTRY GpuSignalMonitoredFence(IN_CONST_HANDLE hContext, INOUT_PDXGKARG_SIGNALMONITOREDFENCE pSignalMonitoredFence)
{
    PTESTGPU_TRACE_RECORD Record =
        TRACE7(SignalMonitoredFence, hContext, pSignalMonitoredFence->KernelSubmissionType, pSignalMonitoredFence->DmaSize,
               pSignalMonitoredFence->DmaBufferGpuVirtualAddress, pSignalMonitoredFence->MonitoredFenceGpuVa,
               pSignalMonitoredFence->MonitoredFenceValue, pSignalMonitoredFence->hHwQueue);
    PTESTGPU_COMMAND Command = pSignalMonitoredFence->pDmaBuffer;
    ULONG Half;

    if (pSignalMonitoredFence->DmaSize < 2 * sizeof(*Command))
        return TraceDone(Record, STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER);
    RtlZeroMemory(Command, 2 * sizeof(*Command));
    /* The lower half first: a reader never sees a value above the new one */
    for (Half = 0; Half < 2; Half++, Command++)
    {
        Command->Operation = TESTGPU_CMD_WRITE;
        Command->Length = sizeof(ULONG);
        Command->Rows = 1;
        Command->Target = pSignalMonitoredFence->MonitoredFenceGpuVa + (Half ? sizeof(ULONG) : 0);
        Command->Value = (ULONG)(pSignalMonitoredFence->MonitoredFenceValue >> (Half ? 32 : 0));
    }
    pSignalMonitoredFence->pDmaBuffer = Command;
    return TraceDone(Record, STATUS_SUCCESS);
}

VOID GpuResetHwQueues(PWDDMGPU_DEVICE Device)
{
    ULONG Node;

    for (Node = 0; Node < TESTGPU_ENGINES; Node++)
        Device->Engines[Node].HwSubmitted = Device->Engines[Node].HwCompleted = HW_FENCE;
}
