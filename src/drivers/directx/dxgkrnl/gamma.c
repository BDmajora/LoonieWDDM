/*
 * PROJECT:     LiberNT DirectX Graphics Kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Gamma ramps of devices and the ramp a video present source shows
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "dxgkrnl_private.h"
#include "vidpn.h"

/* The bits of 0.2f and 4.0f, and the first magnitude of an offset that Windows 11 refuses, 0.6f */
#define DXGKP_GAMMA_SCALE_MIN    0x3E4CCCCDU
#define DXGKP_GAMMA_SCALE_MAX    0x40800000U
#define DXGKP_GAMMA_OFFSET_LIMIT 0x3F19999AU
#define DXGKP_GAMMA_ONE          0x3F800000U
#define DXGKP_GAMMA_CHANNELS     3

typedef struct _DXGKP_DEVICE_GAMMA
{
    LIST_ENTRY Entry;
    PDXGKRNL_DEVICE Device;
    D3DDDI_VIDEO_PRESENT_SOURCE_ID SourceId;
    D3DDDI_GAMMARAMP_TYPE Type;
    PVOID Ramp;
    ULONG Scale[DXGKP_GAMMA_CHANNELS];
    ULONG Offset[DXGKP_GAMMA_CHANNELS];
} DXGKP_DEVICE_GAMMA, *PDXGKP_DEVICE_GAMMA;

C_ASSERT(sizeof(D3DDDI_GAMMA_RAMP_RGB256x3x16) == DXGKP_GAMMA_CHANNELS * 256 * sizeof(USHORT));
C_ASSERT(sizeof(D3DDDI_GAMMA_RAMP_DXGI_1) >= sizeof(D3DDDI_GAMMA_RAMP_RGB256x3x16));
C_ASSERT(FIELD_OFFSET(D3DDDI_GAMMA_RAMP_DXGI_1, GammaCurve) == 2 * DXGKP_GAMMA_CHANNELS * sizeof(ULONG));
C_ASSERT((sizeof(D3DDDI_GAMMA_RAMP_DXGI_1) - FIELD_OFFSET(D3DDDI_GAMMA_RAMP_DXGI_1, GammaCurve)) % (DXGKP_GAMMA_CHANNELS * sizeof(ULONG)) == 0);

static SIZE_T
DxgkpGammaRampSize(
    _In_ D3DDDI_GAMMARAMP_TYPE Type)
{
    ASSERT(Type == D3DDDI_GAMMARAMP_RGB256x3x16 || Type == D3DDDI_GAMMARAMP_DXGI_1);
    return Type == D3DDDI_GAMMARAMP_DXGI_1 ? sizeof(D3DDDI_GAMMA_RAMP_DXGI_1) : sizeof(D3DDDI_GAMMA_RAMP_RGB256x3x16);
}

/* Converts the bits of a float with a magnitude below 8 to fixed point; larger ones saturate */
static LONG64
DxgkpGammaToFixed(
    _In_ ULONG Bits,
    _In_ ULONG FractionBits)
{
    ULONG Exponent = (Bits >> 23) & 0xFF;
    LONG64 Value = (Bits & 0x7FFFFF) | 0x800000;
    LONG Shift = (LONG)Exponent - 150 + (LONG)FractionBits;

    ASSERT(FractionBits <= 32);
    if (Exponent >= 130)
        Value = 8LL << FractionBits;
    else if (Shift >= 0)
        Value <<= Shift;
    else
        Value = Shift > -24 ? Value >> -Shift : 0;
    return (Bits >> 31) != 0 ? -Value : Value;
}

static ULONG
DxgkpGammaFromFixed(
    _In_ LONG64 Value)
{
    ULONG Exponent = 127;

    if (Value <= 0)
        return 0;
    if (Value >= 1LL << 56)
        return DXGKP_GAMMA_ONE;
    while (Value < 1LL << 56)
    {
        Value <<= 1;
        Exponent--;
    }
    ASSERT(Exponent >= 127 - 56);
    return (Exponent << 23) + (ULONG)(((Value - (1LL << 56)) + (1LL << 32)) >> 33);
}

static VOID
DxgkpGammaAdjustRamp(
    _In_ D3DDDI_GAMMARAMP_TYPE Type,
    _Inout_ PVOID Ramp,
    _In_reads_(DXGKP_GAMMA_CHANNELS) CONST ULONG *Scale,
    _In_reads_(DXGKP_GAMMA_CHANNELS) CONST ULONG *Offset)
{
    PUSHORT Table = Ramp;
    PULONG Curve = (PULONG)((PUCHAR)Ramp + FIELD_OFFSET(D3DDDI_GAMMA_RAMP_DXGI_1, GammaCurve));
    LONG64 Factor, Summand, Value;
    ULONG Channel, Index, Count;

    for (Channel = 0; Channel < DXGKP_GAMMA_CHANNELS; Channel++)
    {
        if (Scale[Channel] == DXGKP_GAMMA_ONE && (Offset[Channel] & 0x7FFFFFFF) == 0)
            continue;
        if (Type == D3DDDI_GAMMARAMP_RGB256x3x16)
        {
            Factor = DxgkpGammaToFixed(Scale[Channel], 32);
            Summand = DxgkpGammaToFixed(Offset[Channel], 32) * 65535;
            for (Index = Channel * 256; Index < (Channel + 1) * 256; Index++)
            {
                Value = Table[Index] * Factor + Summand;
                Table[Index] = Value <= 0 ? 0 : (USHORT)min(Value >> 32, 65535);
            }
            continue;
        }
        Factor = DxgkpGammaToFixed(Scale[Channel], 28);
        Summand = DxgkpGammaToFixed(Offset[Channel], 28) << 28;
        Count = (sizeof(D3DDDI_GAMMA_RAMP_DXGI_1) - FIELD_OFFSET(D3DDDI_GAMMA_RAMP_DXGI_1, GammaCurve)) / sizeof(ULONG);
        for (Index = Channel; Index < Count; Index += DXGKP_GAMMA_CHANNELS)
            Curve[Index] = DxgkpGammaFromFixed(DxgkpGammaToFixed(Curve[Index], 28) * Factor + Summand);
    }
}

static BOOLEAN
DxgkpGammaSupported(
    _In_ PDXGKRNL_ADAPTER Adapter)
{
    PDXGK_DRIVERCAPS Caps;
    BOOLEAN Supported;

    PAGED_CODE();
    Caps = ExAllocatePoolWithTag(PagedPool, DXGKP_DRIVERCAPS_QUERY_SIZE, TAG_DXGK_CAPTURE);
    if (Caps == NULL)
        return FALSE;
    RtlZeroMemory(Caps, DXGKP_DRIVERCAPS_QUERY_SIZE);
    Supported = NT_SUCCESS(DxgkpGetDriverCaps(Adapter, Caps)) && Caps->GammaRampCaps.Gamma_Rgb256x3x16 != 0;
    ExFreePoolWithTag(Caps, TAG_DXGK_CAPTURE);
    return Supported;
}

static PDXGKP_DEVICE_GAMMA
DxgkpFindDeviceGammaLocked(
    _In_ PDXGKRNL_ADAPTER Adapter,
    _In_opt_ PDXGKRNL_DEVICE Device,
    _In_ D3DDDI_VIDEO_PRESENT_SOURCE_ID SourceId)
{
    PLIST_ENTRY Entry;

    ASSERT(KeReadStateMutex(&Adapter->VidPnMutex) != 1);
    for (Entry = Adapter->DeviceGammaList.Flink; Entry != &Adapter->DeviceGammaList; Entry = Entry->Flink)
    {
        PDXGKP_DEVICE_GAMMA Gamma = CONTAINING_RECORD(Entry, DXGKP_DEVICE_GAMMA, Entry);

        ASSERT(Gamma->Device != NULL);
        if (Gamma->Device == Device && Gamma->SourceId == SourceId)
            return Gamma;
    }
    return NULL;
}

static PDXGKP_DEVICE_GAMMA
DxgkpGetDeviceGammaLocked(
    _In_ PDXGKRNL_ADAPTER Adapter,
    _In_ PDXGKRNL_DEVICE Device,
    _In_ D3DDDI_VIDEO_PRESENT_SOURCE_ID SourceId)
{
    PDXGKP_DEVICE_GAMMA Gamma = DxgkpFindDeviceGammaLocked(Adapter, Device, SourceId);
    ULONG Channel;

    ASSERT(Device->Adapter == Adapter);
    if (Gamma != NULL)
        return Gamma;
    Gamma = ExAllocatePoolWithTag(PagedPool, sizeof(*Gamma), TAG_DXGK_ADAPTER);
    if (Gamma == NULL)
        return NULL;
    RtlZeroMemory(Gamma, sizeof(*Gamma));
    Gamma->Device = Device;
    Gamma->SourceId = SourceId;
    for (Channel = 0; Channel < DXGKP_GAMMA_CHANNELS; Channel++)
        Gamma->Scale[Channel] = DXGKP_GAMMA_ONE;
    InsertTailList(&Adapter->DeviceGammaList, &Gamma->Entry);
    return Gamma;
}

VOID
DxgkpLoadSourceGamma(
    _In_ PDXGKRNL_ADAPTER Adapter,
    _In_ D3DDDI_VIDEO_PRESENT_SOURCE_ID SourceId,
    _Out_ D3DKMDT_GAMMA_RAMP *GammaRamp)
{
    RtlZeroMemory(GammaRamp, sizeof(*GammaRamp));
    GammaRamp->Type = D3DDDI_GAMMARAMP_DEFAULT;
    if (SourceId >= DXGKP_GAMMA_SOURCES || Adapter->SourceGammaBuffer[SourceId] == NULL)
        return;
    GammaRamp->Type = Adapter->SourceGammaType[SourceId];
    GammaRamp->DataSize = DxgkpGammaRampSize(GammaRamp->Type);
    GammaRamp->Data.pRaw = Adapter->SourceGammaBuffer[SourceId];
}

static NTSTATUS
DxgkpWorkOutSourceGammaLocked(
    _In_ PDXGKRNL_ADAPTER Adapter,
    _In_ D3DDDI_VIDEO_PRESENT_SOURCE_ID SourceId)
{
    D3DDDI_GAMMARAMP_TYPE Type = D3DDDI_GAMMARAMP_RGB256x3x16;
    PDXGKP_DEVICE_GAMMA Gamma;
    PDXGKRNL_DEVICE Device;
    PUSHORT Table;
    SIZE_T Index;

    PAGED_CODE();
    ASSERT(SourceId < DXGKP_GAMMA_SOURCES);
    if (Adapter->SourceGammaBuffer[SourceId] == NULL)
    {
        Adapter->SourceGammaBuffer[SourceId] = ExAllocatePoolWithTag(PagedPool, sizeof(D3DDDI_GAMMA_RAMP_DXGI_1), TAG_DXGK_ADAPTER);
        if (Adapter->SourceGammaBuffer[SourceId] == NULL)
            return STATUS_INSUFFICIENT_RESOURCES;
    }
    Table = Adapter->SourceGammaBuffer[SourceId];
    Device = DxgkVidPnQuerySourceOwner(Adapter, SourceId, NULL);
    if (Device == NULL)
        Device = DxgkVidPnQueryGammaDevice(Adapter, SourceId);
    Gamma = DxgkpFindDeviceGammaLocked(Adapter, Device, SourceId);
    if (Gamma != NULL && Gamma->Ramp != NULL)
    {
        Type = Gamma->Type;
        RtlCopyMemory(Table, Gamma->Ramp, DxgkpGammaRampSize(Type));
    }
    else
    {
        for (Index = 0; Index < DXGKP_GAMMA_CHANNELS * 256; Index++)
            Table[Index] = (USHORT)((Index & 0xFF) * 257);
    }
    if (Gamma != NULL)
        DxgkpGammaAdjustRamp(Type, Table, Gamma->Scale, Gamma->Offset);
    Adapter->SourceGammaType[SourceId] = Type;
    return STATUS_SUCCESS;
}

static NTSTATUS
DxgkpHandGammaToDriver(
    _In_ PDXGKRNL_ADAPTER Adapter,
    _In_ PDXGKP_VIDPN VidPn,
    _In_ D3DDDI_VIDEO_PRESENT_SOURCE_ID SourceId)
{
    PDXGKDDI_UPDATE_ACTIVE_VIDPN_PRESENT_PATH UpdatePath = DXGK_CB_FULL(Adapter, DxgkDdiUpdateActiveVidPnPresentPath);
    PDXGKDDI_SETTARGETGAMMA SetTargetGamma = DXGK_CB_FULL(Adapter, DxgkDdiSetTargetGamma);
    DXGKARG_UPDATEACTIVEVIDPNPRESENTPATH UpdateArgs;
    DXGKARG_SETTARGETGAMMA TargetArgs;
    NTSTATUS Status = STATUS_SUCCESS;
    SIZE_T Index;

    PAGED_CODE();
    ASSERT(VidPn != NULL);
    if (UpdatePath == NULL && SetTargetGamma == NULL)
        return STATUS_SUCCESS;
    for (Index = 0; NT_SUCCESS(Status) && Index < VidPn->NumPaths; Index++)
    {
        if (VidPn->Paths[Index].VidPnSourceId != SourceId)
            continue;
        DxgkpLoadSourceGamma(Adapter, SourceId, &VidPn->Paths[Index].GammaRamp);
        RtlZeroMemory(&UpdateArgs, sizeof(UpdateArgs));
        UpdateArgs.VidPnPresentPathInfo = VidPn->Paths[Index];
        RtlZeroMemory(&TargetArgs, sizeof(TargetArgs));
        TargetArgs.TargetId = VidPn->Paths[Index].VidPnTargetId;
        TargetArgs.GammaRamp = VidPn->Paths[Index].GammaRamp;
        if (!DxgkAcquireKmdCall(Adapter))
            return STATUS_DELETE_PENDING;
        _SEH2_TRY
        {
            Status = SetTargetGamma != NULL ? SetTargetGamma(Adapter->MiniportDeviceContext, &TargetArgs) :
                                              UpdatePath(Adapter->MiniportDeviceContext, &UpdateArgs);
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            Status = _SEH2_GetExceptionCode();
        }
        _SEH2_END;
        DxgkReleaseKmdCall(Adapter);
        if (SetTargetGamma == NULL)
            break;
    }
    return Status;
}

static NTSTATUS
DxgkpRefreshSourceGammaLocked(
    _In_ PDXGKRNL_ADAPTER Adapter,
    _In_ D3DDDI_VIDEO_PRESENT_SOURCE_ID SourceId)
{
    NTSTATUS Status;

    PAGED_CODE();
    Status = DxgkpWorkOutSourceGammaLocked(Adapter, SourceId);
    if (!NT_SUCCESS(Status) || Adapter->VidPn == NULL || !Adapter->VidPnCommitted || Adapter->MiniportContext == NULL)
        return Status;
    return DxgkpHandGammaToDriver(Adapter, (PDXGKP_VIDPN)Adapter->VidPn, SourceId);
}

VOID
DxgkGammaTimingsSet(
    _In_ PDXGKRNL_ADAPTER Adapter,
    _In_ PDXGKP_VIDPN VidPn)
{
    D3DDDI_VIDEO_PRESENT_SOURCE_ID SourceId;
    ULONG Sources = 0;
    NTSTATUS Status;
    SIZE_T Index;

    PAGED_CODE();
    ASSERT(VidPn != NULL);
    for (Index = 0; Index < VidPn->NumPaths; Index++)
    {
        if (VidPn->Paths[Index].VidPnSourceId < DXGKP_GAMMA_SOURCES)
            Sources |= 1UL << VidPn->Paths[Index].VidPnSourceId;
    }
    if (Sources == 0 || DXGK_CB_FULL(Adapter, DxgkDdiSetTargetGamma) == NULL || !DxgkpGammaSupported(Adapter))
        return;
    (VOID)KeWaitForSingleObject(&Adapter->VidPnMutex, Executive, KernelMode, FALSE, NULL);
    for (SourceId = 0; SourceId < DXGKP_GAMMA_SOURCES; SourceId++)
    {
        if ((Sources & (1UL << SourceId)) == 0)
            continue;
        Status = DxgkpWorkOutSourceGammaLocked(Adapter, SourceId);
        if (NT_SUCCESS(Status))
            Status = DxgkpHandGammaToDriver(Adapter, VidPn, SourceId);
        if (!NT_SUCCESS(Status))
            DXGKRNL_WARN("DxgkGammaTimingsSet: source %lu 0x%08lX\n", SourceId, Status);
    }
    KeReleaseMutex(&Adapter->VidPnMutex, FALSE);
}

/* The caller changed the owners of Sources and holds no lock */
VOID
DxgkGammaOwnersChanged(
    _In_ PDXGKRNL_ADAPTER Adapter,
    _In_ ULONG Sources)
{
    D3DDDI_VIDEO_PRESENT_SOURCE_ID SourceId;
    NTSTATUS Status;

    PAGED_CODE();
    if (Sources == 0 || !DxgkpGammaSupported(Adapter))
        return;
    (VOID)KeWaitForSingleObject(&Adapter->VidPnMutex, Executive, KernelMode, FALSE, NULL);
    for (SourceId = 0; SourceId < DXGKP_GAMMA_SOURCES; SourceId++)
    {
        if ((Sources & (1UL << SourceId)) == 0)
            continue;
        Status = DxgkpRefreshSourceGammaLocked(Adapter, SourceId);
        if (!NT_SUCCESS(Status))
            DXGKRNL_WARN("DxgkGammaOwnersChanged: source %lu 0x%08lX\n", SourceId, Status);
    }
    KeReleaseMutex(&Adapter->VidPnMutex, FALSE);
}

VOID
DxgkGammaReleaseDevice(
    _In_ PDXGKRNL_DEVICE Device)
{
    PDXGKRNL_ADAPTER Adapter = Device->Adapter;
    PLIST_ENTRY Entry, Next;

    PAGED_CODE();
    (VOID)KeWaitForSingleObject(&Adapter->VidPnMutex, Executive, KernelMode, FALSE, NULL);
    for (Entry = Adapter->DeviceGammaList.Flink; Entry != &Adapter->DeviceGammaList; Entry = Next)
    {
        PDXGKP_DEVICE_GAMMA Gamma = CONTAINING_RECORD(Entry, DXGKP_DEVICE_GAMMA, Entry);

        Next = Entry->Flink;
        if (Gamma->Device != Device)
            continue;
        ASSERT(DxgkVidPnQuerySourceOwner(Adapter, Gamma->SourceId, NULL) != Device);
        RemoveEntryList(Entry);
        if (Gamma->Ramp != NULL)
            ExFreePoolWithTag(Gamma->Ramp, TAG_DXGK_ADAPTER);
        ExFreePoolWithTag(Gamma, TAG_DXGK_ADAPTER);
    }
    KeReleaseMutex(&Adapter->VidPnMutex, FALSE);
}

VOID
DxgkGammaStopAdapter(
    _In_ PDXGKRNL_ADAPTER Adapter)
{
    ULONG SourceId;

    PAGED_CODE();
    ASSERT(IsListEmpty(&Adapter->DeviceGammaList));
    for (SourceId = 0; SourceId < DXGKP_GAMMA_SOURCES; SourceId++)
    {
        if (Adapter->SourceGammaBuffer[SourceId] != NULL)
            ExFreePoolWithTag(Adapter->SourceGammaBuffer[SourceId], TAG_DXGK_ADAPTER);
        Adapter->SourceGammaBuffer[SourceId] = NULL;
    }
}

NTSTATUS
DxgkGammaSetRamp(
    _In_ CONST D3DKMT_SETGAMMARAMP *pData,
    _In_ KPROCESSOR_MODE BufferMode)
{
    PDXGKP_DEVICE_GAMMA Gamma;
    PDXGKRNL_ADAPTER Adapter;
    PDXGKRNL_DEVICE Device;
    PVOID Ramp = NULL;
    PVOID Previous;
    SIZE_T RampSize;
    NTSTATUS Status;

    PAGED_CODE();
    if (pData == NULL)
        return STATUS_INVALID_PARAMETER;
    Status = DxgkpValidateDeviceHandleForIoctl(pData->hDevice, &Adapter, &Device);
    if (!NT_SUCCESS(Status))
        return Status;
    if ((pData->Type != D3DDDI_GAMMARAMP_RGB256x3x16 && pData->Type != D3DDDI_GAMMARAMP_DXGI_1) ||
        pData->Size != DxgkpGammaRampSize(pData->Type) || pData->pGammaRampRgb256x3x16 == NULL ||
        pData->VidPnSourceId >= Adapter->NumberOfVideoPresentSources || pData->VidPnSourceId >= DXGKP_GAMMA_SOURCES)
    {
        Status = STATUS_INVALID_PARAMETER;
        goto Cleanup;
    }
    if (!DxgkpGammaSupported(Adapter))
    {
        /* TODO: a DXGI ramp on a driver without 256 entry tables; accepted without effect */
        Status = pData->Type == D3DDDI_GAMMARAMP_DXGI_1 ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
        goto Cleanup;
    }
    RampSize = DxgkpGammaRampSize(pData->Type);
    Ramp = ExAllocatePoolWithTag(PagedPool, RampSize, TAG_DXGK_ADAPTER);
    if (Ramp == NULL)
    {
        Status = STATUS_INSUFFICIENT_RESOURCES;
        goto Cleanup;
    }
    Status = DxgkpCopyFromUserBuffer(Ramp, pData->pGammaRampRgb256x3x16, RampSize, BufferMode);
    if (!NT_SUCCESS(Status))
        goto Cleanup;

    (VOID)KeWaitForSingleObject(&Adapter->VidPnMutex, Executive, KernelMode, FALSE, NULL);
    if (InterlockedCompareExchange(&Device->Destroying, 0, 0) != 0)
        Status = STATUS_DEVICE_REMOVED;
    else if ((Gamma = DxgkpGetDeviceGammaLocked(Adapter, Device, pData->VidPnSourceId)) == NULL)
        Status = STATUS_INSUFFICIENT_RESOURCES;
    else
    {
        Previous = Gamma->Ramp;
        Gamma->Ramp = Ramp;
        Gamma->Type = pData->Type;
        Ramp = Previous;
        Status = DxgkpRefreshSourceGammaLocked(Adapter, pData->VidPnSourceId);
    }
    KeReleaseMutex(&Adapter->VidPnMutex, FALSE);

Cleanup:
    if (Ramp != NULL)
        ExFreePoolWithTag(Ramp, TAG_DXGK_ADAPTER);
    DxgkDereferenceDevice(Device);
    return Status;
}

NTSTATUS
DxgkGammaAdjust(
    _In_ CONST RXGK_PUBLIC_OPERATION_PACKET *Packet)
{
    PDXGKP_DEVICE_GAMMA Gamma;
    PDXGKRNL_ADAPTER Adapter;
    PDXGKRNL_DEVICE Owner;
    BOOLEAN Exclusive;
    ULONG Channel;
    NTSTATUS Status;

    PAGED_CODE();
    for (Channel = 0; Channel < DXGKP_GAMMA_CHANNELS; Channel++)
    {
        if (Packet->GammaScale[Channel] < DXGKP_GAMMA_SCALE_MIN || Packet->GammaScale[Channel] > DXGKP_GAMMA_SCALE_MAX ||
            (Packet->GammaOffset[Channel] & 0x7FFFFFFF) >= DXGKP_GAMMA_OFFSET_LIMIT)
        {
            return STATUS_INVALID_PARAMETER;
        }
    }
    Status = DxgkpValidateAdapterVidPnSourceForIoctl(Packet->Handle0, Packet->Handle1, &Adapter);
    if (!NT_SUCCESS(Status))
        return STATUS_INVALID_PARAMETER;
    if (Packet->Handle1 >= DXGKP_GAMMA_SOURCES || !DxgkpGammaSupported(Adapter))
    {
        DxgkDereferenceAdapter(Adapter);
        return STATUS_INVALID_PARAMETER;
    }
    (VOID)KeWaitForSingleObject(&Adapter->VidPnMutex, Executive, KernelMode, FALSE, NULL);
    Owner = DxgkVidPnQuerySourceOwner(Adapter, Packet->Handle1, &Exclusive);
    if (Owner == NULL || !Exclusive)
        Status = STATUS_INVALID_PARAMETER;
    else if ((Gamma = DxgkpGetDeviceGammaLocked(Adapter, Owner, Packet->Handle1)) == NULL)
        Status = STATUS_INSUFFICIENT_RESOURCES;
    else
    {
        RtlCopyMemory(Gamma->Scale, Packet->GammaScale, sizeof(Gamma->Scale));
        RtlCopyMemory(Gamma->Offset, Packet->GammaOffset, sizeof(Gamma->Offset));
        Status = DxgkpRefreshSourceGammaLocked(Adapter, Packet->Handle1);
    }
    KeReleaseMutex(&Adapter->VidPnMutex, FALSE);
    DxgkDereferenceAdapter(Adapter);
    return Status;
}
