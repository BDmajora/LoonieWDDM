/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The driver gets the ramp of the device that owns a source, adjusted as Windows 11 does it
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "drivers/directx/dxgkrnl/gamma.c"
#include <hostrt.h>

#define NORMAL 0x8080

static DXGKRNL_ADAPTER Adapter;
static DXGKRNL_MINIPORT_CONTEXT Miniport;
static DXGKRNL_DEVICE Devices[2];
static PDXGKRNL_DEVICE Owner;
static BOOLEAN OwnerExclusive;
static PDXGKRNL_DEVICE Composed;
static ULONG Updates;
static ULONG TargetUpdates[2];
static LONG Blocks, References;
static D3DDDI_GAMMARAMP_TYPE ShownType;
static USHORT ShownTable[768];

static ULONG
Bits(float Value)
{
    ULONG Result;

    memcpy(&Result, &Value, sizeof(Result));
    return Result;
}

static NTSTATUS APIENTRY
DriverUpdatePath(IN_CONST_HANDLE Context, IN_CONST_PDXGKARG_UPDATEACTIVEVIDPNPRESENTPATH_CONST Args)
{
    Updates++;
    ShownType = Args->VidPnPresentPathInfo.GammaRamp.Type;
    memcpy(ShownTable, Args->VidPnPresentPathInfo.GammaRamp.Data.pRaw, sizeof(ShownTable));
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
DriverSetTargetGamma(IN_CONST_HANDLE Context, IN_CONST_PDXGKARG_SETTARGETGAMMA Args)
{
    HOST_CHECK(Args->TargetId == 5 || Args->TargetId == 6);
    TargetUpdates[Args->TargetId - 5]++;
    ShownType = Args->GammaRamp.Type;
    memcpy(ShownTable, Args->GammaRamp.Data.pRaw, sizeof(ShownTable));
    return STATUS_SUCCESS;
}

PDXGKRNL_DEVICE
DxgkVidPnQueryGammaDevice(PDXGKRNL_ADAPTER a, D3DDDI_VIDEO_PRESENT_SOURCE_ID Source)
{
    return Source == 0 ? Composed : NULL;
}

PDXGKRNL_DEVICE
DxgkVidPnQuerySourceOwner(PDXGKRNL_ADAPTER a, D3DDDI_VIDEO_PRESENT_SOURCE_ID Source, PBOOLEAN Exclusive)
{
    if (Exclusive != NULL)
        *Exclusive = OwnerExclusive;
    return Source == 0 ? Owner : NULL;
}

NTSTATUS
DxgkpGetDriverCaps(PDXGKRNL_ADAPTER a, PDXGK_DRIVERCAPS Caps)
{
    Caps->GammaRampCaps.Gamma_Rgb256x3x16 = 1;
    return STATUS_SUCCESS;
}

NTSTATUS
DxgkpValidateDeviceHandleForIoctl(D3DKMT_HANDLE Handle, PDXGKRNL_ADAPTER *a, PDXGKRNL_DEVICE *Device)
{
    *a = &Adapter;
    *Device = &Devices[Handle - 1];
    References++;
    return STATUS_SUCCESS;
}

NTSTATUS
DxgkpValidateAdapterVidPnSourceForIoctl(D3DKMT_HANDLE Handle, D3DDDI_VIDEO_PRESENT_SOURCE_ID Source, PDXGKRNL_ADAPTER *a)
{
    *a = &Adapter;
    References++;
    return STATUS_SUCCESS;
}

VOID DxgkDereferenceDevice(PDXGKRNL_DEVICE Device) { References--; }
VOID DxgkDereferenceAdapter(PDXGKRNL_ADAPTER a) { References--; }
BOOLEAN DxgkAcquireKmdCall(PDXGKRNL_ADAPTER a) { return TRUE; }
VOID DxgkReleaseKmdCall(PDXGKRNL_ADAPTER a) { }

NTSTATUS NTAPI
DxgkpCopyFromUserBuffer(PVOID Target, CONST VOID *Source, SIZE_T Size, KPROCESSOR_MODE Mode)
{
    memcpy(Target, Source, Size);
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI
KeWaitForSingleObject(PVOID Object, KWAIT_REASON Reason, KPROCESSOR_MODE Mode, BOOLEAN Alertable, PLARGE_INTEGER Timeout)
{
    HOST_CHECK(Object == &Adapter.VidPnMutex && Adapter.VidPnMutex.Header.SignalState == 1);
    Adapter.VidPnMutex.Header.SignalState = 0;
    return STATUS_SUCCESS;
}

LONG NTAPI
KeReleaseMutex(PKMUTEX Mutex, BOOLEAN Wait)
{
    HOST_CHECK(Mutex->Header.SignalState == 0);
    Mutex->Header.SignalState = 1;
    return 0;
}

LONG NTAPI KeReadStateMutex(PKMUTEX Mutex) { return Mutex->Header.SignalState; }

PVOID NTAPI
ExAllocatePoolWithTag(POOL_TYPE Type, SIZE_T Size, ULONG Tag)
{
    Blocks++;
    return malloc(Size);
}

VOID NTAPI ExFreePoolWithTag(PVOID Block, ULONG Tag) { Blocks--; free(Block); }

static NTSTATUS
SetTable(ULONG Device, ULONG Slope)
{
    static D3DDDI_GAMMA_RAMP_RGB256x3x16 Table;
    D3DKMT_SETGAMMARAMP Args = { Device + 1, 0, D3DDDI_GAMMARAMP_RGB256x3x16 };
    ULONG Index;

    for (Index = 0; Index < 256; Index++)
        Table.Red[Index] = Table.Green[Index] = Table.Blue[Index] = (USHORT)(Index * Slope);
    Args.pGammaRampRgb256x3x16 = &Table;
    Args.Size = sizeof(Table);
    return DxgkGammaSetRamp(&Args, KernelMode);
}

static NTSTATUS
Adjust(float Scale, float Offset)
{
    RXGK_PUBLIC_OPERATION_PACKET Packet = { 0 };
    ULONG Channel;

    for (Channel = 0; Channel < 3; Channel++)
    {
        Packet.GammaScale[Channel] = Bits(Scale);
        Packet.GammaOffset[Channel] = Bits(Offset);
    }
    return DxgkGammaAdjust(&Packet);
}

static VOID
CheckArithmetic(VOID)
{
    static const float Scales[] = { 0.2f, 0.3f, 0.5f, 1, 1.7f, 4 };
    static const float Offsets[] = { -0.59f, -0.25f, 0, 0.001f, 0.25f, 0.59f };
    static D3DDDI_GAMMA_RAMP_DXGI_1 Curve;
    ULONG ScaleBits[3], OffsetBits[3];
    USHORT Table[768];
    ULONG Scale, Offset, Index, Bad = 0;
    double Wanted;
    float Got;

    for (Scale = 0; Scale < RTL_NUMBER_OF(Scales); Scale++)
    {
        for (Offset = 0; Offset < RTL_NUMBER_OF(Offsets); Offset++)
        {
            ScaleBits[0] = ScaleBits[2] = Bits(1);
            OffsetBits[0] = OffsetBits[2] = 0;
            ScaleBits[1] = Bits(Scales[Scale]);
            OffsetBits[1] = Bits(Offsets[Offset]);
            for (Index = 0; Index < 768; Index++)
                Table[Index] = (USHORT)((Index & 0xFF) * 257);
            DxgkpGammaAdjustRamp(D3DDDI_GAMMARAMP_RGB256x3x16, Table, ScaleBits, OffsetBits);
            for (Index = 0; Index < 256; Index++)
            {
                Wanted = (double)(Index * 257) * Scales[Scale] + 65535.0 * Offsets[Offset];
                Wanted = Wanted < 0 ? 0 : Wanted > 65535 ? 65535 : Wanted;
                Bad += Table[256 + Index] != (USHORT)Wanted || Table[Index] != Index * 257 || Table[512 + Index] != Index * 257;
            }
            for (Index = 0; Index < 1025; Index++)
            {
                Curve.GammaCurve[Index].Red = -2;
                Curve.GammaCurve[Index].Green = Index / 512.0f - 0.5f;
            }
            DxgkpGammaAdjustRamp(D3DDDI_GAMMARAMP_DXGI_1, &Curve, ScaleBits, OffsetBits);
            for (Index = 0; Index < 1025; Index++)
            {
                Wanted = (double)(Index / 512.0f - 0.5f) * Scales[Scale] + Offsets[Offset];
                if (Scales[Scale] != 1 || Offsets[Offset] != 0)
                    Wanted = Wanted < 0 ? 0 : Wanted > 1 ? 1 : Wanted;
                Got = Curve.GammaCurve[Index].Green;
                Bad += !(Got - Wanted < 1e-7 && Wanted - Got < 1e-7) || Curve.GammaCurve[Index].Red != -2;
            }
        }
    }
    HOST_CHECK_MSG(Bad == 0, "%u adjusted entries are wrong", Bad);
}

int main(void)
{
    static ULONG64 Topology[(sizeof(DXGKP_VIDPN) + 2 * sizeof(D3DKMDT_VIDPN_PRESENT_PATH)) / sizeof(ULONG64) + 1];
    PDXGKP_VIDPN VidPn = (PDXGKP_VIDPN)Topology;
    D3DKMDT_GAMMA_RAMP Loaded;
    ULONG Before;

    CheckArithmetic();

    Miniport.InitData.s.Version = DXGKDDI_INTERFACE_VERSION_WDDM1_3;
    Miniport.InitData.s.DxgkDdiUpdateActiveVidPnPresentPath = DriverUpdatePath;
    Adapter.MiniportContext = &Miniport;
    Adapter.NumberOfVideoPresentSources = 2;
    Adapter.VidPnMutex.Header.SignalState = 1;
    InitializeListHead(&Adapter.DeviceGammaList);
    Devices[0].Adapter = Devices[1].Adapter = &Adapter;
    VidPn->NumPaths = 1;
    VidPn->Paths[0].VidPnSourceId = 0;
    Adapter.VidPn = (PVOID)VidPn;
    Adapter.VidPnCommitted = TRUE;

    DxgkpLoadSourceGamma(&Adapter, 0, &Loaded);
    HOST_CHECK_MSG(Loaded.Type == D3DDDI_GAMMARAMP_DEFAULT, "a source nobody touched has the default ramp");

    Owner = &Devices[0];
    OwnerExclusive = TRUE;
    HOST_CHECK(SetTable(0, 50) == STATUS_SUCCESS);
    HOST_CHECK_MSG(ShownTable[384] == 6400, "the owner's table is shown, not %x", ShownTable[384]);
    HOST_CHECK(SetTable(1, 60) == STATUS_SUCCESS);
    HOST_CHECK_MSG(ShownTable[384] == 6400, "another device's table is kept, not shown");
    HOST_CHECK(Adjust(0.5f, 0.25f) == STATUS_SUCCESS);
    HOST_CHECK_MSG(ShownTable[384] == 0x4C7F, "Windows 11 shows 4c7f, not %x", ShownTable[384]);
    Before = Updates;
    HOST_CHECK(Adjust(0.1999f, 0) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Adjust(4.0001f, 0) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Adjust(1, 0.6f) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Adjust(1, -0.6f) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Adjust(__builtin_nanf(""), 0) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Adjust(1, __builtin_nanf("")) == STATUS_INVALID_PARAMETER);
    HOST_CHECK_MSG(Updates == Before, "a refused adjustment doesn't reach the driver");
    HOST_CHECK(Adjust(0.2f, 0.599f) == STATUS_SUCCESS);
    HOST_CHECK(Adjust(4, -0.599f) == STATUS_SUCCESS);
    HOST_CHECK(Adjust(0.5f, 0.25f) == STATUS_SUCCESS);

    Owner = &Devices[1];
    DxgkGammaOwnersChanged(&Adapter, 1);
    HOST_CHECK_MSG(ShownTable[384] == 7680, "the new owner's table is shown, without the adjustment of the other device");
    Owner = NULL;
    OwnerExclusive = FALSE;
    DxgkGammaOwnersChanged(&Adapter, 3);
    HOST_CHECK_MSG(ShownType == D3DDDI_GAMMARAMP_RGB256x3x16 && ShownTable[384] == NORMAL, "a source given back shows the normal ramp");
    HOST_CHECK(Adjust(1, 0) == STATUS_INVALID_PARAMETER);
    Owner = &Devices[0];
    DxgkGammaOwnersChanged(&Adapter, 1);
    HOST_CHECK_MSG(ShownTable[384] == 0x4C7F, "a device that shares the source shows its adjusted table");
    HOST_CHECK_MSG(Adjust(1, 0) == STATUS_INVALID_PARAMETER, "a shared source can't be adjusted");
    HOST_CHECK(VidPn->Paths[0].GammaRamp.Data.pRaw == Adapter.SourceGammaBuffer[0]);

    Composed = &Devices[1];
    DxgkGammaOwnersChanged(&Adapter, 1);
    HOST_CHECK_MSG(ShownTable[384] == 0x4C7F, "the owner's table comes before that of a composed game");
    Owner = NULL;
    DxgkGammaOwnersChanged(&Adapter, 1);
    HOST_CHECK_MSG(ShownTable[384] == 7680, "a composed game's table is shown, not %x", ShownTable[384]);

    Miniport.InitData.s.DxgkDdiSetTargetGamma = DriverSetTargetGamma;
    VidPn->NumPaths = 2;
    VidPn->Paths[1].VidPnSourceId = 0;
    VidPn->Paths[0].VidPnTargetId = 5;
    VidPn->Paths[1].VidPnTargetId = 6;
    Before = Updates;
    HOST_CHECK(SetTable(1, 70) == STATUS_SUCCESS);
    HOST_CHECK_MSG(Updates == Before, "a driver with DxgkDdiSetTargetGamma gets no path update");
    HOST_CHECK_MSG(TargetUpdates[0] == 1 && TargetUpdates[1] == 1, "%u and %u updates for two monitors of a source", TargetUpdates[0], TargetUpdates[1]);
    HOST_CHECK_MSG(ShownTable[384] == 8960, "the target gets the table, not %x", ShownTable[384]);
    ShownTable[384] = 0;
    DxgkGammaTimingsSet(&Adapter, VidPn);
    HOST_CHECK_MSG(TargetUpdates[0] == 2 && TargetUpdates[1] == 2 && ShownTable[384] == 8960, "new timings are followed by the ramp");
    Composed = NULL;
    DxgkGammaOwnersChanged(&Adapter, 1);
    HOST_CHECK_MSG(ShownType == D3DDDI_GAMMARAMP_RGB256x3x16 && ShownTable[384] == NORMAL, "the desktop has the normal ramp again");

    Devices[1].Destroying = 1;
    HOST_CHECK_MSG(SetTable(1, 1) == STATUS_DEVICE_REMOVED, "a device that is going away keeps no table");
    Owner = NULL;
    DxgkGammaReleaseDevice(&Devices[0]);
    DxgkGammaReleaseDevice(&Devices[1]);
    HOST_CHECK(IsListEmpty(&Adapter.DeviceGammaList));
    DxgkGammaStopAdapter(&Adapter);
    HOST_CHECK_MSG(Blocks == 0 && References == 0, "%d blocks and %d references left", Blocks, References);
    HOST_CHECK(Adapter.VidPnMutex.Header.SignalState == 1);
    return HOST_CHECK_DONE();
}
