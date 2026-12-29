/*
 * PROJECT:     LiberNT WDDM tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Native GPU fences of the test GPU's miniport
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "wddmgpu.h"

VOID GpuQueryFenceInterface(PWDDMGPU_DEVICE Device, DXGK_FEATURE_INTERFACE *Interface)
{
    DXGKARGCB_FEATURE_NATIVEFENCE_CAPS_1 Caps = {0};
    DXGKCBINT_FEATURE_NATIVEFENCE_1 Fences = {0};
    DXGKARGCB_QUERYFEATUREINTERFACE Args;
    NTSTATUS Status;

    ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    RtlZeroMemory(&Args, sizeof(Args));
    Args.FeatureId = DXGK_FEATURE_NATIVE_FENCE;
    Args.Version = 1;
    Args.InterfaceSize = sizeof(Fences);
    Args.Interface = &Fences;
    Status = Interface->QueryFeatureInterface(Device->Dxgk.DeviceHandle, &Args);
    if (NT_SUCCESS(Status) && Fences.GetOSCaps)
        Status = Fences.GetOSCaps(&Caps);
    TraceDone(TRACE4(FenceInterface, Status, Fences.GetOSCaps != NULL, Caps.SupportOptimizedDefaultFenceType, Caps.SupportIntraGpuFenceType),
              Status);
}

NTSTATUS GpuQueryFenceCaps(PVOID Output, ULONG Size)
{
    DXGK_NATIVE_FENCE_CAPS *Caps = Output;

    if (Size < sizeof(*Caps))
        return STATUS_BUFFER_TOO_SMALL;
    RtlZeroMemory(Caps, sizeof(*Caps));
    Caps->MonitoredValueStride = TESTGPU_FENCE_STRIDE;
    Caps->MaximumAddress = ~0ull;
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY GpuCreateNativeFence(IN_CONST_HANDLE hAdapter, INOUT_PDXGKARG_CREATENATIVEFENCE pCreateNativeFence)
{
    PTESTGPU_TRACE_RECORD Record =
        TRACE6(CreateNativeFence, pCreateNativeFence->hGlobalNativeFence, pCreateNativeFence->Type,
               pCreateNativeFence->CurrentValueSystemProcessGpuVa, pCreateNativeFence->MonitoredValueSystemProcessGpuVa,
               pCreateNativeFence->Flags.Value, pCreateNativeFence->pPrivateDriverData[0]);
    PWDDMGPU_FENCE Fence = ExAllocatePoolWithTag(NonPagedPoolNx, sizeof(*Fence), WDDMGPU_TAG);

    UNREFERENCED_PARAMETER(hAdapter);
    if (!Fence)
        return TraceDone(Record, STATUS_NO_MEMORY);
    Fence->System = pCreateNativeFence->hGlobalNativeFence;
    pCreateNativeFence->hGlobalNativeFence = Fence;
    pCreateNativeFence->pPrivateDriverData[0]++;
    return TraceDone(Record, STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuDestroyNativeFence(INOUT_PDXGKARG_DESTROYNATIVEFENCE pDestroyNativeFence)
{
    PTESTGPU_TRACE_RECORD Record = TRACE2(DestroyNativeFence, pDestroyNativeFence->hGlobalNativeFence, pDestroyNativeFence->Flags.Value);

    ExFreePoolWithTag(pDestroyNativeFence->hGlobalNativeFence, WDDMGPU_TAG);
    return TraceDone(Record, STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuOpenNativeFence(IN_CONST_HANDLE hAdapter, INOUT_PDXGKARG_OPENNATIVEFENCE pOpenNativeFence)
{
    PTESTGPU_TRACE_RECORD Record =
        TRACE7(OpenNativeFence, pOpenNativeFence->hGlobalNativeFence, pOpenNativeFence->hLocalNativeFence, pOpenNativeFence->hDevice,
               pOpenNativeFence->CurrentValueGpuVa, pOpenNativeFence->MonitoredValueGpuVa, pOpenNativeFence->Flags.Value,
               pOpenNativeFence->pPrivateDriverData[0]);

    UNREFERENCED_PARAMETER(hAdapter);
    /* A second allocation, so that each open has a handle of its own */
    pOpenNativeFence->hLocalNativeFence = ExAllocatePoolWithTag(NonPagedPoolNx, sizeof(WDDMGPU_FENCE), WDDMGPU_TAG);
    if (!pOpenNativeFence->hLocalNativeFence)
        return TraceDone(Record, STATUS_NO_MEMORY);
    pOpenNativeFence->pPrivateDriverData[1]++;
    return TraceDone(Record, STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuCloseNativeFence(IN_CONST_HANDLE hAdapter, INOUT_PDXGKARG_CLOSENATIVEFENCE pCloseNativeFence)
{
    PTESTGPU_TRACE_RECORD Record = TRACE2(CloseNativeFence, pCloseNativeFence->hLocalNativeFence, pCloseNativeFence->Flags.Value);

    UNREFERENCED_PARAMETER(hAdapter);
    ExFreePoolWithTag(pCloseNativeFence->hLocalNativeFence, WDDMGPU_TAG);
    return TraceDone(Record, STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuUpdateMonitoredValues(IN_CONST_PDXGKARG_UPDATEMONITOREDVALUES pUpdateMonitoredValues)
{
    ULONG Index;

    for (Index = 0; Index < pUpdateMonitoredValues->NumFences; Index++)
    {
        TraceDone(TRACE5(UpdateMonitoredValues, pUpdateMonitoredValues->NativeFenceArray[Index], pUpdateMonitoredValues->UpdatedValueArray[Index],
                         pUpdateMonitoredValues->MonitoredValueKernelCpuVa[Index], pUpdateMonitoredValues->Flags.Value,
                         pUpdateMonitoredValues->NumFences), STATUS_SUCCESS);
        InterlockedExchange64(pUpdateMonitoredValues->MonitoredValueKernelCpuVa[Index], pUpdateMonitoredValues->UpdatedValueArray[Index]);
    }
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY GpuUpdateCurrentValues(IN_CONST_PDXGKARG_UPDATECURRENTVALUESFROMCPU pUpdateCurrentValuesFromCpu)
{
    ULONG Index;

    for (Index = 0; Index < pUpdateCurrentValuesFromCpu->NumFences; Index++)
    {
        TraceDone(TRACE5(UpdateCurrentValues, pUpdateCurrentValuesFromCpu->NativeFenceArray[Index],
                         pUpdateCurrentValuesFromCpu->UpdatedValueArray[Index], pUpdateCurrentValuesFromCpu->CurrentValueKernelCpuVa[Index],
                         pUpdateCurrentValuesFromCpu->Flags.Value, pUpdateCurrentValuesFromCpu->NumFences), STATUS_SUCCESS);
        if (!pUpdateCurrentValuesFromCpu->Flags.NotificationOnly)
        {
            InterlockedExchange64(pUpdateCurrentValuesFromCpu->CurrentValueKernelCpuVa[Index],
                                  pUpdateCurrentValuesFromCpu->UpdatedValueArray[Index]);
        }
    }
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY GpuSetNativeFenceLogBuffer(IN_CONST_PDXGKARG_SETNATIVEFENCELOGBUFFER pSetNativeFenceLogBuffer)
{
    return TraceDone(TRACE6(SetNativeFenceLogBuffer, pSetNativeFenceLogBuffer->hHwQueue, pSetNativeFenceLogBuffer->NumberOfEntries,
                            pSetNativeFenceLogBuffer->LogBufferCpuVa, pSetNativeFenceLogBuffer->LogBufferGpuVa,
                            pSetNativeFenceLogBuffer->LogBufferSystemProcessGpuVa,
                            pSetNativeFenceLogBuffer->LogBufferCpuVa ? pSetNativeFenceLogBuffer->LogBufferCpuVa->Header.Type : 0),
                     STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuUpdateNativeFenceLogs(IN_CONST_PDXGKARG_UPDATENATIVEFENCELOGS pUpdateNativeFenceLog)
{
    return TraceDone(TRACE2(UpdateNativeFenceLogs, pUpdateNativeFenceLog->NumberOfQueues,
                            pUpdateNativeFenceLog->NumberOfQueues ? pUpdateNativeFenceLog->hHWQueue[0] : NULL), STATUS_SUCCESS);
}
