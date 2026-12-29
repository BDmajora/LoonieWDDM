/*
 * PROJECT:     LiberNT WDDM tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Hardware flip queue of the test GPU's miniport, played by its interrupt routine
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "wddmgpu.h"

/* The graphics kernel calls some of this at the level of the interrupt and some below it */
static KIRQL LockFlips(PWDDMGPU_DEVICE Device)
{
    KIRQL OldIrql;

    KeRaiseIrql(HIGH_LEVEL, &OldIrql);
    KeAcquireSpinLockAtDpcLevel(&Device->FlipLock);
    return OldIrql;
}

static VOID UnlockFlips(PWDDMGPU_DEVICE Device, KIRQL OldIrql)
{
    KeReleaseSpinLockFromDpcLevel(&Device->FlipLock);
    KeLowerIrql(OldIrql);
}

VOID GpuResetFlipQueues(PWDDMGPU_DEVICE Device)
{
    KeInitializeSpinLock(&Device->FlipLock);
    RtlZeroMemory(Device->FlipQueues, sizeof(Device->FlipQueues));
}

VOID GpuReportFlips(PWDDMGPU_DEVICE Device, ULONG Heads, BOOLEAN Enable)
{
    KIRQL OldIrql = LockFlips(Device);
    ULONG Head;

    for (Head = 0; Head < TESTGPU_HEADS; Head++)
    {
        if (Heads & TESTGPU_IRQ_VBLANK(Head))
            Device->FlipQueues[Head].Reported = Enable;
    }
    UnlockFlips(Device, OldIrql);
}

static VOID LogFlip(PWDDMGPU_DEVICE Device, ULONG Head, const WDDMGPU_FLIP *Flip, ULONG64 Time)
{
    ULONG Index;

    for (Index = 0; Index < Flip->PlaneCount; Index++)
    {
        WDDMGPU_FLIP_LOG *Log = &Device->FlipQueues[Head].Logs[Flip->Planes[Index].Layer];

        TRACE5(NotifyFlipLogged, Head, Flip->Planes[Index].Layer, Log->Next, Flip->Planes[Index].PresentId, Time);
        if (Time != DXGK_HWFLIPQUEUE_TIMESTAMP_CANCELLED)
            Log->Shown = Flip->Planes[Index].PresentId;
        if (Log->Size == 0)
            continue;
        Log->Entries[Log->Next].PresentId = Flip->Planes[Index].PresentId;
        Log->Entries[Log->Next].PresentTimestamp = Time;
        Log->Next = (Log->Next + 1) % Log->Size;
    }
}

static VOID ArmFlip(PWDDMGPU_DEVICE Device, ULONG Head, const WDDMGPU_FLIP *Flip)
{
    PWDDMGPU_FLIP_QUEUE Queue = &Device->FlipQueues[Head];
    ULONG Index;

    if (Queue->IsArmed)
        LogFlip(Device, Head, &Queue->Armed, DXGK_HWFLIPQUEUE_TIMESTAMP_CANCELLED);
    Queue->Armed = *Flip;
    for (Index = 0; Index < Flip->PlaneCount; Index++)
    {
        if (Flip->Planes[Index].Enabled)
        {
            GpuStagePlane(Device, Head, Flip->Planes[Index].Layer, Flip->Planes[Index].Address, Flip->Planes[Index].PresentId,
                          Flip->Planes[Index].Pitch, Flip->Planes[Index].Pixel, Flip->Planes[Index].Source, &Flip->Planes[Index].Shown);
        }
        else
            GpuWrite(Device, TESTGPU_PLANE(Head, Flip->Planes[Index].Layer, TESTGPU_PLANE_ENABLE), 0);
    }
    GpuWrite(Device, TESTGPU_HEAD(Head, TESTGPU_HEAD_FLIP), Flip->Immediate ? TESTGPU_FLIP_IMMEDIATE : 0);
    Queue->IsArmed = !Flip->Immediate;
    if (Flip->Immediate)
        LogFlip(Device, Head, Flip, KeQueryPerformanceCounter(NULL).QuadPart);
}

/* Of the flips whose time comes before the next vertical blank only the last is shown */
static VOID ArmDueFlips(PWDDMGPU_DEVICE Device, ULONG Head)
{
    PWDDMGPU_FLIP_QUEUE Queue = &Device->FlipQueues[Head];
    ULONG Rate = GpuRead(Device, TESTGPU_HEAD(Head, TESTGPU_HEAD_REFRESH));
    LARGE_INTEGER Frequency;
    LONG64 Next = KeQueryPerformanceCounter(&Frequency).QuadPart;

    if (Queue->LastBlank != 0 && Rate != 0)
        Next = max(Next, Queue->LastBlank + Frequency.QuadPart * 1000 / Rate);
    while (Queue->Count != 0 && Queue->Waiting[0].Target <= (ULONG64)Next)
    {
        ArmFlip(Device, Head, &Queue->Waiting[0]);
        Queue->Count--;
        RtlMoveMemory(&Queue->Waiting[0], &Queue->Waiting[1], Queue->Count * sizeof(Queue->Waiting[0]));
    }
}

NTSTATUS GpuQueueFlip(PWDDMGPU_DEVICE Device, DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 *Args)
{
    PWDDMGPU_FLIP_QUEUE Queue = &Device->FlipQueues[Args->VidPnSourceId];
    PTESTGPU_TRACE_RECORD Record =
        TRACE5(FlipTarget, Args->VidPnSourceId, Args->PlaneCount ? Args->ppPlanes[0]->PresentId : 0, Args->TargetFlipTime,
               KeQueryPerformanceCounter(NULL).QuadPart, Args->Duration);
    PWDDMGPU_ALLOCATION Allocation;
    PWDDMGPU_FLIP Flip;
    KIRQL OldIrql;
    ULONG Index;

    for (Index = 0; Index < Args->PlaneCount; Index++)
    {
        if (Args->ppPlanes[Index]->LayerIndex >= TESTGPU_PLANES ||
            (Args->ppPlanes[Index]->InputFlags.Enabled && Args->ppPlanes[Index]->ContextCount == 0))
        {
            return TraceDone(Record, STATUS_INVALID_PARAMETER);
        }
    }
    OldIrql = LockFlips(Device);
    Record->Arguments[5] = Queue->Count;
    Record->Arguments[6] = Queue->IsArmed;
    if (Queue->Count == TESTGPU_FLIPS)
    {
        UnlockFlips(Device, OldIrql);
        Args->OutputFlags.HwFlipQueueDrainNeeded = 1;
        return TraceDone(Record, STATUS_RETRY);
    }
    Flip = &Queue->Waiting[Queue->Count++];
    RtlZeroMemory(Flip, sizeof(*Flip));
    Flip->Target = Args->TargetFlipTime;
    Flip->PlaneCount = Args->PlaneCount;
    for (Index = 0; Index < Args->PlaneCount; Index++)
    {
        const DXGK_MULTIPLANE_OVERLAY_PLANE3 *Plane = Args->ppPlanes[Index];

        Flip->Immediate |= Plane->InputFlags.FlipImmediate;
        Flip->Planes[Index].Layer = Plane->LayerIndex;
        Flip->Planes[Index].PresentId = Plane->PresentId;
        Flip->Planes[Index].Enabled = Plane->InputFlags.Enabled;
        if (!Plane->InputFlags.Enabled)
            continue;
        Allocation = Plane->ppContextData[0]->hAllocation;
        Flip->Planes[Index].Address = Plane->ppContextData[0]->SegmentAddress.QuadPart;
        Flip->Planes[Index].Pitch = Allocation ? Allocation->Data.Pitch : Device->Heads[Args->VidPnSourceId].Pitch;
        Flip->Planes[Index].Pixel = Allocation ? BytesPerPixel((D3DDDIFORMAT)Allocation->Data.Format) : sizeof(ULONG);
        Flip->Planes[Index].Source.x = Plane->PlaneAttributes.SrcRect.left;
        Flip->Planes[Index].Source.y = Plane->PlaneAttributes.SrcRect.top;
        Flip->Planes[Index].Shown = Plane->PlaneAttributes.DstRect;
    }
    ArmDueFlips(Device, Args->VidPnSourceId);
    UnlockFlips(Device, OldIrql);
    return TraceDone(Record, STATUS_SUCCESS);
}

VOID GpuAdvanceFlips(PWDDMGPU_DEVICE Device, ULONG Head)
{
    PWDDMGPU_FLIP_QUEUE Queue = &Device->FlipQueues[Head];
    DXGK_MULTIPLANE_OVERLAY_VSYNC_INFO3 Planes[TESTGPU_PLANES];
    DXGKARGCB_NOTIFY_INTERRUPT_DATA Data;
    LARGE_INTEGER Now, Frequency;
    BOOLEAN Wanted = FALSE;
    ULONG Index, Count = 0;
    KIRQL OldIrql;

    OldIrql = LockFlips(Device);
    Now = KeQueryPerformanceCounter(&Frequency);
    Queue->LastBlank = Now.QuadPart;
    if (Queue->IsArmed && !(GpuRead(Device, TESTGPU_HEAD(Head, TESTGPU_HEAD_STATUS)) & TESTGPU_STATUS_FLIP_ARMED))
    {
        Queue->IsArmed = FALSE;
        LogFlip(Device, Head, &Queue->Armed, Now.QuadPart);
    }
    ArmDueFlips(Device, Head);
    RtlZeroMemory(Planes, sizeof(Planes));
    for (Index = 0; Index < TESTGPU_PLANES; Index++)
    {
        const WDDMGPU_FLIP_LOG *Log = &Queue->Logs[Index];

        if (Log->Size == 0)
            continue;
        Planes[Count].LayerIndex = Index;
        Planes[Count].FirstFreeFlipQueueLogEntryIndex = Log->Next;
        Count++;
        Wanted |= Log->Shown >= Log->InterruptTarget;
    }
    Wanted = Queue->Reported && (Wanted || Count == 0);
    UnlockFlips(Device, OldIrql);
    if (!Wanted)
        return;
    TRACE5(NotifyVSync, Head, Count, Planes[0].LayerIndex, Planes[0].FirstFreeFlipQueueLogEntryIndex, Now.QuadPart);
    RtlZeroMemory(&Data, sizeof(Data));
    Data.InterruptType = DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY3;
    Data.CrtcVsyncWithMultiPlaneOverlay3.VidPnTargetId = Head;
    Data.CrtcVsyncWithMultiPlaneOverlay3.PhysicalAdapterMask = 1;
    Data.CrtcVsyncWithMultiPlaneOverlay3.MultiPlaneOverlayVsyncInfoCount = Count;
    Data.CrtcVsyncWithMultiPlaneOverlay3.pMultiPlaneOverlayVsyncInfo = Planes;
    Data.CrtcVsyncWithMultiPlaneOverlay3.GpuFrequency = Frequency.QuadPart;
    Data.CrtcVsyncWithMultiPlaneOverlay3.GpuClockCounter = Now.QuadPart;
    Device->Dxgk.DxgkCbNotifyInterrupt(Device->Dxgk.DeviceHandle, &Data);
}

NTSTATUS APIENTRY GpuSetFlipQueueLogBuffer(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_SETFLIPQUEUELOGBUFFER pSetFlipQueueLogBuffer)
{
    PWDDMGPU_DEVICE Device = (PWDDMGPU_DEVICE)hAdapter;
    PTESTGPU_TRACE_RECORD Record =
        TRACE4(SetFlipQueueLogBuffer, pSetFlipQueueLogBuffer->VidPnSourceId, pSetFlipQueueLogBuffer->LayerIndex,
               pSetFlipQueueLogBuffer->NumberOfEntries, pSetFlipQueueLogBuffer->LogBufferAddress);
    WDDMGPU_FLIP_LOG *Log;
    KIRQL OldIrql;

    if (pSetFlipQueueLogBuffer->VidPnSourceId >= TESTGPU_HEADS || pSetFlipQueueLogBuffer->LayerIndex >= TESTGPU_PLANES)
        return TraceDone(Record, STATUS_INVALID_PARAMETER);
    Log = &Device->FlipQueues[pSetFlipQueueLogBuffer->VidPnSourceId].Logs[pSetFlipQueueLogBuffer->LayerIndex];
    OldIrql = LockFlips(Device);
    Log->Entries = pSetFlipQueueLogBuffer->LogBufferAddress;
    Log->Size = Log->Entries ? pSetFlipQueueLogBuffer->NumberOfEntries : 0;
    Log->Next = 0;
    UnlockFlips(Device, OldIrql);
    return TraceDone(Record, STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuUpdateFlipQueueLog(IN_CONST_HANDLE hAdapter, INOUT_PDXGKARG_UPDATEFLIPQUEUELOG pUpdateFlipQueueLog)
{
    PWDDMGPU_DEVICE Device = (PWDDMGPU_DEVICE)hAdapter;
    PTESTGPU_TRACE_RECORD Record = TRACE3(UpdateFlipQueueLog, pUpdateFlipQueueLog->VidPnSourceId, pUpdateFlipQueueLog->LayerIndex,
                                          pUpdateFlipQueueLog->FirstFreeFlipQueueLogEntryIndex);
    KIRQL OldIrql;

    if (pUpdateFlipQueueLog->VidPnSourceId >= TESTGPU_HEADS || pUpdateFlipQueueLog->LayerIndex >= TESTGPU_PLANES)
        return TraceDone(Record, STATUS_INVALID_PARAMETER);
    OldIrql = LockFlips(Device);
    pUpdateFlipQueueLog->FirstFreeFlipQueueLogEntryIndex =
        Device->FlipQueues[pUpdateFlipQueueLog->VidPnSourceId].Logs[pUpdateFlipQueueLog->LayerIndex].Next;
    UnlockFlips(Device, OldIrql);
    Record->Arguments[3] = pUpdateFlipQueueLog->FirstFreeFlipQueueLogEntryIndex;
    return TraceDone(Record, STATUS_SUCCESS);
}

/* The flip the head already has is not taken back */
NTSTATUS APIENTRY GpuCancelFlips(IN_CONST_HANDLE hAdapter, INOUT_PDXGKARG_CANCELFLIPS pCancelFlips)
{
    PWDDMGPU_DEVICE Device = (PWDDMGPU_DEVICE)hAdapter;
    PTESTGPU_TRACE_RECORD Record =
        TRACE4(CancelFlips, pCancelFlips->VidPnSourceId, pCancelFlips->PlaneCount,
               pCancelFlips->PlaneCount ? pCancelFlips->ppPlanes[0]->LayerIndex : 0,
               pCancelFlips->PlaneCount ? pCancelFlips->ppPlanes[0]->PresentIdCancelRequested : 0);
    PWDDMGPU_FLIP_QUEUE Queue;
    ULONG Index, Plane, First;
    KIRQL OldIrql;

    if (pCancelFlips->VidPnSourceId >= TESTGPU_HEADS || pCancelFlips->PlaneCount == 0)
        return TraceDone(Record, STATUS_INVALID_PARAMETER);
    Queue = &Device->FlipQueues[pCancelFlips->VidPnSourceId];
    OldIrql = LockFlips(Device);
    for (Index = 0; Index < pCancelFlips->PlaneCount; Index++)
        pCancelFlips->ppPlanes[Index]->PresentIdCancelled = 0;
    for (First = 0; First < Queue->Count; First++)
    {
        if (Queue->Waiting[First].PlaneCount != 0 &&
            Queue->Waiting[First].Planes[0].PresentId >= pCancelFlips->ppPlanes[0]->PresentIdCancelRequested)
            break;
    }
    if (First < Queue->Count)
    {
        for (Index = 0; Index < pCancelFlips->PlaneCount; Index++)
        {
            for (Plane = 0; Plane < Queue->Waiting[First].PlaneCount; Plane++)
            {
                if (Queue->Waiting[First].Planes[Plane].Layer == pCancelFlips->ppPlanes[Index]->LayerIndex)
                    pCancelFlips->ppPlanes[Index]->PresentIdCancelled = Queue->Waiting[First].Planes[Plane].PresentId;
            }
        }
        for (Index = First; Index < Queue->Count; Index++)
            LogFlip(Device, pCancelFlips->VidPnSourceId, &Queue->Waiting[Index], DXGK_HWFLIPQUEUE_TIMESTAMP_CANCELLED);
        Queue->Count = First;
    }
    UnlockFlips(Device, OldIrql);
    Record->Arguments[4] = pCancelFlips->ppPlanes[0]->PresentIdCancelled;
    return TraceDone(Record, STATUS_SUCCESS);
}

NTSTATUS APIENTRY GpuSetInterruptTargetPresentId(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_SETINTERRUPTTARGETPRESENTID pTarget)
{
    PWDDMGPU_DEVICE Device = (PWDDMGPU_DEVICE)hAdapter;
    PTESTGPU_TRACE_RECORD Record = TRACE3(SetInterruptTargetPresentId, pTarget->VidPnSourceId, pTarget->LayerIndex, pTarget->InterruptTargetPresentId);
    KIRQL OldIrql;

    if (pTarget->VidPnSourceId >= TESTGPU_HEADS || pTarget->LayerIndex >= TESTGPU_PLANES)
        return TraceDone(Record, STATUS_INVALID_PARAMETER);
    OldIrql = LockFlips(Device);
    Device->FlipQueues[pTarget->VidPnSourceId].Logs[pTarget->LayerIndex].InterruptTarget = pTarget->InterruptTargetPresentId;
    UnlockFlips(Device, OldIrql);
    return TraceDone(Record, STATUS_SUCCESS);
}
