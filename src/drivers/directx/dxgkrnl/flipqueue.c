/*
 * PROJECT:     LiberNT WDDM graphics kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Hardware flip queue: its logs, and the flips a driver reports through them
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "dxgkrnl_private.h"
#include "flipqueue_core.h"

#define NDEBUG
#include <debug.h>

#define TAG_DXGK_FLIP_LOG 'LFxD'

BOOLEAN
DxgkFlipQueueDdisPresent(
    _In_ PDXGKRNL_ADAPTER Adapter)
{
    return DXGK_CB_FULL(Adapter, DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay3) != NULL &&
           DXGK_CB_FULL(Adapter, DxgkDdiSetFlipQueueLogBuffer) != NULL &&
           DXGK_CB_FULL(Adapter, DxgkDdiUpdateFlipQueueLog) != NULL &&
           DXGK_CB_FULL(Adapter, DxgkDdiCancelFlips) != NULL &&
           DXGK_CB_FULL(Adapter, DxgkDdiSetInterruptTargetPresentId) != NULL;
}

static ULONG
DxgkpFlipLayers(
    _In_ PDXGKRNL_ADAPTER Adapter)
{
    return min(max(Adapter->MaxOverlayPlanes, 1), DXGKP_MPO_MAX_LAYERS);
}

static PDXGK_FLIP_LOG
DxgkpFlipLog(
    _In_ PDXGKRNL_ADAPTER Adapter,
    _In_ ULONG SourceId,
    _In_ ULONG Layer)
{
    PDXGK_FLIP_LOG Logs = ReadPointerAcquire((PVOID volatile *)&Adapter->FlipLogs);

    if (Logs == NULL || SourceId >= Adapter->NumberOfVideoPresentSources || Layer >= DxgkpFlipLayers(Adapter))
        return NULL;
    return &Logs[SourceId * DxgkpFlipLayers(Adapter) + Layer];
}

static NTSTATUS
DxgkpGiveFlipLog(
    _In_ PDXGKRNL_ADAPTER Adapter,
    _In_ ULONG SourceId,
    _In_ ULONG Layer,
    _In_opt_ PDXGK_FLIP_LOG Log)
{
    DXGKARG_SETFLIPQUEUELOGBUFFER Args;

    PAGED_CODE();
    RtlZeroMemory(&Args, sizeof(Args));
    Args.VidPnSourceId = SourceId;
    Args.LayerIndex = Layer;
    if (Log != NULL)
    {
        Args.NumberOfEntries = RTL_NUMBER_OF(Log->Entries);
        Args.LogBufferAddress = Log->Entries;
    }
    return DXGK_CB_FULL(Adapter, DxgkDdiSetFlipQueueLogBuffer)(Adapter->MiniportDeviceContext, &Args);
}

/* Gives a source's layers their logs before the first flip, and again after a reset */
NTSTATUS
DxgkFlipQueuePrepare(
    _In_ PDXGKRNL_ADAPTER Adapter,
    _In_ D3DDDI_VIDEO_PRESENT_SOURCE_ID SourceId)
{
    DXGKARG_SETINTERRUPTTARGETPRESENTID Target;
    LONG64 Generation;
    PDXGK_FLIP_LOG Log;
    NTSTATUS Status = STATUS_SUCCESS;
    ULONG Layer;

    PAGED_CODE();
    if (!Adapter->HwFlipQueueEnabled)
        return STATUS_SUCCESS;
    ASSERT(DxgkFlipQueueDdisPresent(Adapter));
    ASSERT(SourceId < Adapter->NumberOfVideoPresentSources);
    ASSERT(SourceId < RTL_NUMBER_OF(Adapter->FlipLogGeneration));
    if (!DxgkBeginKmdTransaction(Adapter))
        return STATUS_DELETE_PENDING;
    Generation = InterlockedCompareExchange64(&Adapter->VBlankResetGeneration, 0, 0) + 1;
    if (Adapter->FlipLogGeneration[SourceId] == Generation)
        goto Done;
    if (Adapter->FlipLogs == NULL)
    {
        Log = ExAllocatePoolZero(NonPagedPool, sizeof(*Log) * Adapter->NumberOfVideoPresentSources * DxgkpFlipLayers(Adapter), TAG_DXGK_FLIP_LOG);
        if (Log == NULL)
        {
            Status = STATUS_INSUFFICIENT_RESOURCES;
            goto Done;
        }
        WritePointerRelease((PVOID volatile *)&Adapter->FlipLogs, Log);
    }
    for (Layer = 0; Layer < DxgkpFlipLayers(Adapter) && NT_SUCCESS(Status); Layer++)
    {
        Log = DxgkpFlipLog(Adapter, SourceId, Layer);
        ASSERT(Log != NULL);
        /* After a reset the driver still has the log of before */
        if (Adapter->FlipLogGeneration[SourceId] != 0)
            Status = DxgkpGiveFlipLog(Adapter, SourceId, Layer, NULL);
        if (!NT_SUCCESS(Status))
            break;
        RtlZeroMemory(Log, sizeof(*Log));
        Status = DxgkpGiveFlipLog(Adapter, SourceId, Layer, Log);
        if (!NT_SUCCESS(Status))
            break;
        /* TODO: Windows 11 asks only for the blank that shows the newest flip while nothing else waits for blanks */
        Target.VidPnSourceId = SourceId;
        Target.LayerIndex = Layer;
        Target.InterruptTargetPresentId = 0;
        Status = DXGK_CB_FULL(Adapter, DxgkDdiSetInterruptTargetPresentId)(Adapter->MiniportDeviceContext, &Target);
    }
    if (NT_SUCCESS(Status))
        Adapter->FlipLogGeneration[SourceId] = Generation;
    else
        DXGKRNL_WARN("DxgkFlipQueuePrepare: source %u has no flip log: 0x%08lX\n", SourceId, Status);
Done:
    DxgkEndKmdTransaction(Adapter);
    return Status;
}

/* Takes the logs back from a driver that is about to be stopped, after its last flip */
VOID
DxgkFlipQueueStop(
    _In_ PDXGKRNL_ADAPTER Adapter)
{
    ULONG SourceId, Layer;

    PAGED_CODE();
    if (Adapter->FlipLogs == NULL)
        return;
    ASSERT(Adapter->KmdExclusiveOwnerThread == PsGetCurrentThread());
    ASSERT(!Adapter->MiniportDeviceStopped);
    for (SourceId = 0; SourceId < min(Adapter->NumberOfVideoPresentSources, RTL_NUMBER_OF(Adapter->FlipLogGeneration)); SourceId++)
    {
        if (Adapter->FlipLogGeneration[SourceId] == 0)
            continue;
        for (Layer = 0; Layer < DxgkpFlipLayers(Adapter); Layer++)
            (VOID)DxgkpGiveFlipLog(Adapter, SourceId, Layer, NULL);
        Adapter->FlipLogGeneration[SourceId] = 0;
    }
}

/* Once the driver can neither write its logs nor report them */
VOID
DxgkFlipQueueFree(
    _In_ PDXGKRNL_ADAPTER Adapter)
{
    PVOID Logs = InterlockedExchangePointer((PVOID volatile *)&Adapter->FlipLogs, NULL);

    Adapter->HwFlipQueueEnabled = FALSE;
    if (Logs == NULL)
        return;
    ExFreePoolWithTag(Logs, TAG_DXGK_FLIP_LOG);
    RtlZeroMemory(Adapter->FlipLogGeneration, sizeof(Adapter->FlipLogGeneration));
    RtlZeroMemory((PVOID)Adapter->FlipShownAt, sizeof(Adapter->FlipShownAt));
    /* The presents of the next start are numbered from the beginning */
    RtlZeroMemory((PVOID)Adapter->VsyncScanoutPresentId, sizeof(Adapter->VsyncScanoutPresentId));
}

/* Runs at the interrupt's level, under its lock */
BOOLEAN
DxgkFlipQueueReport(
    _In_ PDXGKRNL_ADAPTER Adapter,
    _In_ ULONG SourceId,
    _In_ ULONG Layer,
    _In_ ULONG FirstFree,
    _Out_ PLONG64 PresentId)
{
    PDXGK_FLIP_LOG Log = DxgkpFlipLog(Adapter, SourceId, Layer);
    ULONGLONG Shown, ShownAt = 0;

    ASSERT(KeGetCurrentIrql() >= DISPATCH_LEVEL);
    *PresentId = 0;
    if (Log == NULL || Layer != 0)
        return FALSE;
    ASSERT(SourceId < RTL_NUMBER_OF(Adapter->VsyncScanoutPresentId));
    Shown = (ULONGLONG)InterlockedCompareExchange64(&Adapter->VsyncScanoutPresentId[SourceId], 0, 0);
    if (!DxgkFlipQueueCoreRead(Log, FirstFree, &Shown, &ShownAt))
        return FALSE;
    if (ShownAt != 0)
    {
        InterlockedExchange64(&Adapter->FlipShownAt[SourceId], (LONG64)ShownAt);
        InterlockedExchange64(&Adapter->VsyncScanoutPresentId[SourceId], (LONG64)Shown);
    }
    *PresentId = (LONG64)Shown;
    return TRUE;
}

ULONGLONG
DxgkFlipQueueTarget(
    _In_ PDXGKRNL_ADAPTER Adapter,
    _In_ D3DDDI_VIDEO_PRESENT_SOURCE_ID SourceId,
    _In_ ULONG LastInterval)
{
    D3DKMT_CURRENTDISPLAYMODE Mode;
    LARGE_INTEGER Frequency;
    ULONGLONG Period;

    PAGED_CODE();
    ASSERT(SourceId < RTL_NUMBER_OF(Adapter->FlipShownAt));
    if (!Adapter->HwFlipQueueEnabled)
        return 0;
    RtlZeroMemory(&Mode, sizeof(Mode));
    Mode.VidPnSourceId = SourceId;
    if (!NT_SUCCESS(DxgkVidPnQueryCurrentDisplayMode(Adapter, &Mode)))
        return 0;
    Period = DxgkPresentVBlankSynthesizedPeriod(Mode.DisplayMode.RefreshRate.Numerator, Mode.DisplayMode.RefreshRate.Denominator);
    (VOID)KeQueryPerformanceCounter(&Frequency);
    ASSERT(Frequency.QuadPart > 0);
    return DxgkFlipQueueCoreTarget((ULONGLONG)InterlockedCompareExchange64(&Adapter->FlipShownAt[SourceId], 0, 0), LastInterval,
                                   Period * Frequency.QuadPart / 10000000);
}

typedef struct _DXGKP_FLIP_CATCH_UP
{
    PDXGKRNL_ADAPTER Adapter;
    D3DDDI_VIDEO_PRESENT_SOURCE_ID SourceId;
    LONG64 PresentId;
} DXGKP_FLIP_CATCH_UP;

static BOOLEAN NTAPI
DxgkpCatchUpFlips(
    _In_ PVOID Context)
{
    DXGKP_FLIP_CATCH_UP *CatchUp = Context;
    DXGKARG_UPDATEFLIPQUEUELOG Args;

    RtlZeroMemory(&Args, sizeof(Args));
    Args.VidPnSourceId = CatchUp->SourceId;
    if (!NT_SUCCESS(DXGK_CB_FULL(CatchUp->Adapter, DxgkDdiUpdateFlipQueueLog)(CatchUp->Adapter->MiniportDeviceContext, &Args)))
        return FALSE;
    return DxgkFlipQueueReport(CatchUp->Adapter, CatchUp->SourceId, 0, Args.FirstFreeFlipQueueLogEntryIndex, &CatchUp->PresentId);
}

/* Asks the driver for the flips it showed without an interrupt */
BOOLEAN
DxgkFlipQueueShown(
    _In_ PDXGKRNL_ADAPTER Adapter,
    _In_ D3DDDI_VIDEO_PRESENT_SOURCE_ID SourceId,
    _In_ ULONG64 PresentId)
{
    DXGKP_FLIP_CATCH_UP CatchUp = {Adapter, SourceId, 0};
    BOOLEAN Read = FALSE;

    PAGED_CODE();
    ASSERT(PresentId != 0);
    if (!Adapter->HwFlipQueueEnabled || !DxgkBeginKmdTransaction(Adapter))
        return FALSE;
    if (!NT_SUCCESS(DxgkSynchronizeScanoutExecution(Adapter, DxgkpCatchUpFlips, &CatchUp, &Read)))
        Read = FALSE;
    DxgkEndKmdTransaction(Adapter);
    return Read && (LONG64)((ULONG64)CatchUp.PresentId - PresentId) >= 0;
}
