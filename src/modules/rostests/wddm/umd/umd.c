/*
 * PROJECT:     LiberNT WDDM tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Direct3D user-mode driver of the test GPU: resources, clears, copies and presents, without shaders
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <windef.h>
#include <winbase.h>
#include <winerror.h>
#include <winuser.h>
#include <string.h>
#include <d3dumddi.h>
#include <d3d10umddi.h>
#include "../testgpu_driver.h"

#define FEATURE_LEVELS (D3D11DDI_ENCODE_3DPIPELINESUPPORT_CAP(D3D11DDI_3DPIPELINELEVEL_10_0) | \
                           D3D11DDI_ENCODE_3DPIPELINESUPPORT_CAP(D3D11DDI_3DPIPELINELEVEL_10_1) | \
                           D3D11DDI_ENCODE_3DPIPELINESUPPORT_CAP(D3D11DDI_3DPIPELINELEVEL_11_0))

/* The functions this driver leaves out all go to one that ignores its arguments, whatever their number */
C_ASSERT(sizeof(void *) == 8);

typedef struct _ADAPTER
{
    HANDLE Runtime;
    ULONG Options;
} ADAPTER;

typedef struct _DEVICE
{
    HANDLE Runtime;
    D3D10DDI_HRTCORELAYER Core;
    PFND3D10DDI_SETERROR_CB SetError;
    const D3DDDI_DEVICECALLBACKS *Kernel;
    const DXGI_DDI_BASE_CALLBACKS *Dxgi;
    HANDLE Context;
    D3DKMT_HANDLE PagingQueue;
    D3DKMT_HANDLE PagingFence;
    TESTGPU_USER_COMMAND *Commands;
    D3DDDI_ALLOCATIONLIST *Allocations;
    D3DDDI_PATCHLOCATIONLIST *Patches;
    UINT CommandSize;
    UINT AllocationSize;
    UINT PatchSize;
} DEVICE;

/* The part of a resource that DXGI moves from one back buffer to the next */
typedef struct _STORAGE
{
    D3DKMT_HANDLE Allocation;
    BYTE *Memory;
} STORAGE;

typedef struct _RESOURCE
{
    STORAGE Storage;
    HANDLE Runtime;
    BOOL Mappable;
    DXGI_FORMAT Format;
    UINT Width;
    UINT Height;
    UINT Depth;
    UINT Levels;
    UINT Elements;
    UINT PixelSize;
    SIZE_T Size;
} RESOURCE;

typedef struct _VIEW
{
    RESOURCE *Resource;
    UINT Subresource;
} VIEW;

typedef struct _QUERY
{
    D3D10DDI_QUERY Type;
} QUERY;

typedef struct _SURFACE
{
    BYTE *Pixels;
    UINT Width;
    UINT Height;
    UINT Depth;
    UINT Pitch;
    SIZE_T Slice;
} SURFACE;

static UINT_PTR APIENTRY Ignore(void)
{
    return 0;
}

static SIZE_T APIENTRY SmallObject(void)
{
    return 64;
}

static void Fail(DEVICE *Device, HRESULT Result)
{
    Device->SetError(Device->Core, Result);
}

/* 0 for the formats whose pixels this driver neither fills nor copies */
static UINT PixelSize(DXGI_FORMAT Format)
{
    switch (Format)
    {
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8A8_TYPELESS:
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8X8_TYPELESS:
        case DXGI_FORMAT_B8G8R8X8_UNORM:
        case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
        case DXGI_FORMAT_R10G10B10A2_TYPELESS:
        case DXGI_FORMAT_R10G10B10A2_UNORM:
            return 4;
        case DXGI_FORMAT_R16G16B16A16_TYPELESS:
        case DXGI_FORMAT_R16G16B16A16_FLOAT:
            return 8;
        case DXGI_FORMAT_UNKNOWN:
        case DXGI_FORMAT_R8_UNORM:
        case DXGI_FORMAT_A8_UNORM:
            return 1;
        default:
            return 0;
    }
}

static UINT KernelFormat(DXGI_FORMAT Format)
{
    switch (Format)
    {
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
            return D3DDDIFMT_A8B8G8R8;
        case DXGI_FORMAT_R10G10B10A2_TYPELESS:
        case DXGI_FORMAT_R10G10B10A2_UNORM:
            return D3DDDIFMT_A2B10G10R10;
        case DXGI_FORMAT_R16G16B16A16_TYPELESS:
        case DXGI_FORMAT_R16G16B16A16_FLOAT:
            return D3DDDIFMT_A16B16G16R16F;
        default:
            return D3DDDIFMT_A8R8G8B8;
    }
}

static UINT Smaller(UINT Size, UINT Level)
{
    return max(Size >> Level, 1);
}

static UINT RowPitch(const RESOURCE *Resource, UINT Level)
{
    UINT Bytes = Smaller(Resource->Width, Level) * (Resource->PixelSize ? Resource->PixelSize : 16);

    return (Bytes + TESTGPU_PITCH_ALIGNMENT - 1) & ~(TESTGPU_PITCH_ALIGNMENT - 1);
}

static SIZE_T LevelSize(const RESOURCE *Resource, UINT Level)
{
    return (SIZE_T)RowPitch(Resource, Level) * Smaller(Resource->Height, Level) * Smaller(Resource->Depth, Level);
}

static SIZE_T ElementSize(const RESOURCE *Resource, UINT Levels)
{
    SIZE_T Size = 0;
    UINT Level;

    for (Level = 0; Level < Levels; Level++)
        Size += LevelSize(Resource, Level);
    return Size;
}

static SIZE_T Offset(const RESOURCE *Resource, UINT Subresource)
{
    return Subresource / Resource->Levels * ElementSize(Resource, Resource->Levels) + ElementSize(Resource, Subresource % Resource->Levels);
}

/* Has the GPU fill a part of Target, or copy it from Source, which starts at SourceOffset */
static void Draw(DEVICE *Device, const RESOURCE *Target, UINT Subresource, const RECT *Rect, UINT Value, const RESOURCE *Source,
                 SIZE_T SourceOffset, UINT SourcePitch)
{
    TESTGPU_USER_COMMAND *Command = Device->Commands;
    D3DDDICB_RENDER Render = {0};
    HRESULT Result;

    if (Rect->left >= Rect->right || Rect->top >= Rect->bottom)
        return;
    ZeroMemory(Command, sizeof(*Command));
    Command->Command.Operation = Source ? TESTGPU_CMD_COPY : TESTGPU_CMD_FILL;
    Command->Command.Length = (Rect->right - Rect->left) * Target->PixelSize;
    Command->Command.Rows = Rect->bottom - Rect->top;
    Command->Command.Value = Value;
    Command->Command.TargetPitch = RowPitch(Target, Subresource % Target->Levels);
    Command->Command.Target = Offset(Target, Subresource) + (SIZE_T)Rect->top * Command->Command.TargetPitch +
                              (SIZE_T)Rect->left * Target->PixelSize;
    Command->Command.SourcePitch = SourcePitch;
    Command->Command.Source = SourceOffset;
    Command->TargetIndex = 0;
    Command->SourceIndex = Source ? 1 : TESTGPU_NO_ALLOCATION;
    Device->Allocations[0].hAllocation = Target->Storage.Allocation;
    Device->Allocations[0].Value = 0;
    Device->Allocations[0].WriteOperation = 1;
    if (Source)
    {
        Device->Allocations[1].hAllocation = Source->Storage.Allocation;
        Device->Allocations[1].Value = 0;
    }
    Render.CommandLength = sizeof(*Command);
    Render.NumAllocations = Source ? 2 : 1;
    Render.NewCommandBufferSize = Device->CommandSize;
    Render.NewAllocationListSize = Device->AllocationSize;
    Render.NewPatchLocationListSize = Device->PatchSize;
    Render.hContext = Device->Context;
    Result = Device->Kernel->pfnRenderCb(Device->Runtime, &Render);
    if (FAILED(Result))
    {
        Fail(Device, Result);
        return;
    }
    Device->Commands = Render.pNewCommandBuffer;
    Device->CommandSize = Render.NewCommandBufferSize;
    Device->Allocations = Render.pNewAllocationList;
    Device->AllocationSize = Render.NewAllocationListSize;
    Device->Patches = Render.pNewPatchLocationList;
    Device->PatchSize = Render.NewPatchLocationListSize;
}

/* Drivers of WDDM 2.0 keep their allocations in memory themselves */
static HRESULT MakeResident(DEVICE *Device, D3DKMT_HANDLE Allocation)
{
    D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU Wait = {0};
    D3DDDI_MAKERESIDENT Args = {0};
    HRESULT Result;

    if (!Device->PagingQueue)
        return S_OK;
    Args.hPagingQueue = Device->PagingQueue;
    Args.NumAllocations = 1;
    Args.AllocationList = &Allocation;
    Result = Device->Kernel->pfnMakeResidentCb(Device->Runtime, &Args);
    if (Result != E_PENDING)
        return Result;
    Wait.ObjectCount = 1;
    Wait.ObjectHandleArray = &Device->PagingFence;
    Wait.FenceValueArray = &Args.PagingFenceValue;
    return Device->Kernel->pfnWaitForSynchronizationObjectFromCpuCb(Device->Runtime, &Wait);
}

static BOOL Locate(DEVICE *Device, RESOURCE *Resource, UINT Subresource, SURFACE *Surface)
{
    UINT Level = Subresource % Resource->Levels;

    if (!Resource->Storage.Memory && !Resource->Mappable)
        return FALSE;
    if (!Resource->Storage.Memory)
    {
        D3DDDICB_LOCK Lock = {Resource->Storage.Allocation};
        HRESULT Result;

        Lock.Flags.IgnoreSync = 1;
        Lock.Flags.LockEntire = 1;
        Result = Device->Kernel->pfnLockCb(Device->Runtime, &Lock);
        if (FAILED(Result))
        {
            Fail(Device, Result);
            return FALSE;
        }
        Resource->Storage.Allocation = Lock.hAllocation;
        Resource->Storage.Memory = Lock.pData;
    }
    Surface->Pixels = Resource->Storage.Memory + Offset(Resource, Subresource);
    Surface->Width = Smaller(Resource->Width, Level);
    Surface->Height = Smaller(Resource->Height, Level);
    Surface->Depth = Smaller(Resource->Depth, Level);
    Surface->Pitch = RowPitch(Resource, Level);
    Surface->Slice = (SIZE_T)Surface->Pitch * Surface->Height;
    return TRUE;
}

static void Release(DEVICE *Device, RESOURCE *Resource)
{
    if (Resource->Storage.Allocation)
    {
        D3DDDICB_DEALLOCATE Free = {Resource->Runtime};

        if (Resource->Storage.Memory)
        {
            D3DDDICB_UNLOCK Unlock = {1, &Resource->Storage.Allocation};

            Device->Kernel->pfnUnlockCb(Device->Runtime, &Unlock);
        }
        Device->Kernel->pfnDeallocateCb(Device->Runtime, &Free);
    }
    else if (Resource->Storage.Memory)
    {
        HeapFree(GetProcessHeap(), 0, Resource->Storage.Memory);
    }
    ZeroMemory(Resource, sizeof(*Resource));
}

static SIZE_T APIENTRY CalcResource(D3D10DDI_HDEVICE Device, const D3D11DDIARG_CREATERESOURCE *Create)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(Create);
    return sizeof(RESOURCE);
}

static SIZE_T APIENTRY CalcOpenedResource(D3D10DDI_HDEVICE Device, const D3D10DDIARG_OPENRESOURCE *Open)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(Open);
    return sizeof(RESOURCE);
}

/* The processor writes a surface that it cannot map through one that it can */
static void UploadThroughCopy(DEVICE *Device, RESOURCE *Resource, UINT Subresource, const D3D10_DDI_BOX *Box, const BYTE *Pixels, UINT Pitch)
{
    const UINT Level = Subresource % Resource->Levels;
    TESTGPU_ALLOCATION_DATA Data = {TESTGPU_ALLOCATION_MAGIC};
    D3DDDI_ALLOCATIONINFO Info = {0};
    D3DDDICB_ALLOCATE Allocate = {0};
    D3DDDICB_DEALLOCATE Free = {0};
    RESOURCE Copy = {0};
    SURFACE Source;
    HRESULT Result;
    LONG Row;
    RECT Rect;

    SetRect(&Rect, 0, 0, Smaller(Resource->Width, Level), Smaller(Resource->Height, Level));
    if (Box)
        SetRect(&Rect, Box->left, Box->top, Box->right, Box->bottom);
    if (Rect.left >= Rect.right || Rect.top >= Rect.bottom)
        return;
    Copy.Mappable = TRUE;
    Copy.Format = Resource->Format;
    Copy.PixelSize = Resource->PixelSize;
    Copy.Width = Rect.right - Rect.left;
    Copy.Height = Rect.bottom - Rect.top;
    Copy.Depth = Copy.Levels = Copy.Elements = 1;
    Copy.Size = ElementSize(&Copy, 1);
    Data.Width = Copy.Width;
    Data.Height = Copy.Height;
    Data.Pitch = RowPitch(&Copy, 0);
    Data.Format = KernelFormat(Copy.Format);
    Data.Size = (ULONG)Copy.Size;
    Data.Flags = TESTGPU_ALLOCATION_CPU_VISIBLE | TESTGPU_ALLOCATION_UPLOAD;
    Info.pPrivateDriverData = &Data;
    Info.PrivateDriverDataSize = sizeof(Data);
    Info.VidPnSourceId = D3DDDI_ID_UNINITIALIZED;
    Allocate.NumAllocations = 1;
    Allocate.pAllocationInfo = &Info;
    Result = Device->Kernel->pfnAllocateCb(Device->Runtime, &Allocate);
    if (FAILED(Result))
    {
        Fail(Device, Result);
        return;
    }
    Copy.Storage.Allocation = Info.hAllocation;
    Result = MakeResident(Device, Info.hAllocation);
    if (FAILED(Result))
    {
        Fail(Device, Result);
    }
    else if (Locate(Device, &Copy, 0, &Source))
    {
        D3DDDICB_UNLOCK Unlock = {1, &Copy.Storage.Allocation};

        for (Row = 0; Row < (LONG)Copy.Height; Row++)
            CopyMemory(Source.Pixels + (SIZE_T)Row * Source.Pitch, Pixels + (SIZE_T)Row * Pitch, (SIZE_T)Copy.Width * Copy.PixelSize);
        Device->Kernel->pfnUnlockCb(Device->Runtime, &Unlock);
        Draw(Device, Resource, Subresource, &Rect, 0, &Copy, 0, Source.Pitch);
    }
    Free.NumAllocations = 1;
    Free.HandleList = &Copy.Storage.Allocation;
    Device->Kernel->pfnDeallocateCb(Device->Runtime, &Free);
}

static void Upload(DEVICE *Device, RESOURCE *Resource, UINT Subresource, const D3D10_DDI_BOX *Box, const void *Data, UINT Pitch, UINT Slice)
{
    D3D10_DDI_BOX Whole;
    SURFACE Target;
    LONG Row, Layer;

    if (!Resource->PixelSize)
        return;
    if (Resource->Storage.Allocation && !Resource->Mappable)
    {
        UploadThroughCopy(Device, Resource, Subresource, Box, Data, Pitch);
        return;
    }
    if (!Locate(Device, Resource, Subresource, &Target))
        return;
    if (!Box)
    {
        Whole.left = Whole.top = Whole.front = 0;
        Whole.right = Target.Width;
        Whole.bottom = Target.Height;
        Whole.back = Target.Depth;
        Box = &Whole;
    }
    if (Box->left >= Box->right || Box->top >= Box->bottom || Box->front >= Box->back)
        return;
    for (Layer = Box->front; Layer < Box->back; Layer++)
    {
        for (Row = Box->top; Row < Box->bottom; Row++)
        {
            CopyMemory(Target.Pixels + Layer * Target.Slice + (SIZE_T)Row * Target.Pitch + (SIZE_T)Box->left * Resource->PixelSize,
                       (const BYTE *)Data + (SIZE_T)(Layer - Box->front) * Slice + (SIZE_T)(Row - Box->top) * Pitch,
                       (SIZE_T)(Box->right - Box->left) * Resource->PixelSize);
        }
    }
}

static void APIENTRY CreateResource(D3D10DDI_HDEVICE hDevice, const D3D11DDIARG_CREATERESOURCE *Create, D3D10DDI_HRESOURCE hResource,
                                    D3D10DDI_HRTRESOURCE Runtime)
{
    const UINT Shared = D3D10_DDI_RESOURCE_MISC_SHARED | D3D11_1DDI_RESOURCE_MISC_RESTRICTED_CONTENT |
                        D3D11_1DDI_RESOURCE_MISC_RESTRICT_SHARED_RESOURCE_DRIVER | D3DWDDM2_0DDI_RESOURCE_MISC_DISPLAYABLE_SURFACE;
    DEVICE *Device = hDevice.pDrvPrivate;
    RESOURCE *Resource = hResource.pDrvPrivate;
    UINT Subresource;

    ZeroMemory(Resource, sizeof(*Resource));
    Resource->Runtime = Runtime.handle;
    Resource->Format = Create->Format;
    Resource->Width = Create->pMipInfoList[0].TexelWidth;
    Resource->Height = Create->pMipInfoList[0].TexelHeight;
    Resource->Depth = Create->pMipInfoList[0].TexelDepth;
    Resource->Levels = Create->MipLevels;
    Resource->Elements = Create->ArraySize;
    Resource->PixelSize = Create->ResourceDimension == D3D10DDIRESOURCE_BUFFER ? 1 : PixelSize(Create->Format);
    Resource->Size = ElementSize(Resource, Resource->Levels) * Resource->Elements;
    if (Create->pPrimaryDesc || (Create->BindFlags & D3D10_DDI_BIND_PRESENT) || (Create->MiscFlags & Shared))
    {
        /* Windows 11 refuses shared buffers of a swap chain that the processor can map */
        TESTGPU_ALLOCATION_DATA Data = {TESTGPU_ALLOCATION_MAGIC};
        D3DDDI_ALLOCATIONINFO Info = {0};
        D3DDDICB_ALLOCATE Allocate = {0};
        HRESULT Result;

        Data.Width = Resource->Width;
        Data.Height = Resource->Height;
        Data.Pitch = RowPitch(Resource, 0);
        Data.Format = KernelFormat(Resource->Format);
        Data.Size = (ULONG)Resource->Size;
        Info.pPrivateDriverData = &Data;
        Info.PrivateDriverDataSize = sizeof(Data);
        Info.VidPnSourceId = D3DDDI_ID_UNINITIALIZED;
        if (Create->pPrimaryDesc)
        {
            Data.Flags |= TESTGPU_ALLOCATION_PRIMARY;
            Data.Source = Create->pPrimaryDesc->VidPnSourceId;
            Info.VidPnSourceId = Create->pPrimaryDesc->VidPnSourceId;
            Info.Flags.Primary = 1;
            Create->pPrimaryDesc->DriverFlags = 0;
        }
        Allocate.hResource = Runtime.handle;
        Allocate.NumAllocations = 1;
        Allocate.pAllocationInfo = &Info;
        Result = Device->Kernel->pfnAllocateCb(Device->Runtime, &Allocate);
        if (FAILED(Result))
        {
            Fail(Device, Result);
            return;
        }
        Resource->Storage.Allocation = Info.hAllocation;
        Result = MakeResident(Device, Info.hAllocation);
        if (FAILED(Result))
            Fail(Device, Result);
    }
    else
    {
        Resource->Storage.Memory = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, Resource->Size);
        if (!Resource->Storage.Memory)
        {
            Fail(Device, E_OUTOFMEMORY);
            return;
        }
    }
    for (Subresource = 0; Create->pInitialDataUP && Subresource < Resource->Levels * Resource->Elements; Subresource++)
    {
        Upload(Device, Resource, Subresource, NULL, Create->pInitialDataUP[Subresource].pSysMem,
               Create->pInitialDataUP[Subresource].SysMemPitch, Create->pInitialDataUP[Subresource].SysMemSlicePitch);
    }
}

static DXGI_FORMAT RuntimeFormat(UINT Format)
{
    switch (Format)
    {
        case D3DDDIFMT_A8B8G8R8: return DXGI_FORMAT_R8G8B8A8_UNORM;
        case D3DDDIFMT_A2B10G10R10: return DXGI_FORMAT_R10G10B10A2_UNORM;
        case D3DDDIFMT_A16B16G16R16F: return DXGI_FORMAT_R16G16B16A16_FLOAT;
        default: return DXGI_FORMAT_B8G8R8A8_UNORM;
    }
}

static void APIENTRY OpenResource(D3D10DDI_HDEVICE hDevice, const D3D10DDIARG_OPENRESOURCE *Open, D3D10DDI_HRESOURCE hResource,
                                  D3D10DDI_HRTRESOURCE Runtime)
{
    DEVICE *Device = hDevice.pDrvPrivate;
    RESOURCE *Resource = hResource.pDrvPrivate;
    const TESTGPU_ALLOCATION_DATA *Data = Open->pOpenAllocationInfo[0].pPrivateDriverData;
    HRESULT Result;

    ZeroMemory(Resource, sizeof(*Resource));
    if (Open->NumAllocations != 1 || Open->pOpenAllocationInfo[0].PrivateDriverDataSize < sizeof(*Data) ||
        Data->Magic != TESTGPU_ALLOCATION_MAGIC)
    {
        Fail(Device, E_INVALIDARG);
        return;
    }
    Resource->Runtime = Runtime.handle;
    Resource->Mappable = (Data->Flags & TESTGPU_ALLOCATION_CPU_VISIBLE) != 0;
    Resource->Storage.Allocation = Open->pOpenAllocationInfo[0].hAllocation;
    Resource->Format = RuntimeFormat(Data->Format);
    Resource->PixelSize = PixelSize(Resource->Format);
    Resource->Width = Data->Width;
    Resource->Height = Data->Height;
    Resource->Depth = Resource->Levels = Resource->Elements = 1;
    Resource->Size = Data->Size;
    Result = MakeResident(Device, Resource->Storage.Allocation);
    if (FAILED(Result))
        Fail(Device, Result);
}

static void APIENTRY DestroyResource(D3D10DDI_HDEVICE Device, D3D10DDI_HRESOURCE Resource)
{
    Release(Device.pDrvPrivate, Resource.pDrvPrivate);
}

static void APIENTRY Map(D3D10DDI_HDEVICE Device, D3D10DDI_HRESOURCE hResource, UINT Subresource, D3D10_DDI_MAP Type, UINT Flags,
                         D3D10DDI_MAPPED_SUBRESOURCE *Mapped)
{
    SURFACE Surface;

    UNREFERENCED_PARAMETER(Type);
    UNREFERENCED_PARAMETER(Flags);
    if (!Locate(Device.pDrvPrivate, hResource.pDrvPrivate, Subresource, &Surface))
        return;
    Mapped->pData = Surface.Pixels;
    Mapped->RowPitch = Surface.Pitch;
    Mapped->DepthPitch = (UINT)Surface.Slice;
}

static void APIENTRY Update(D3D10DDI_HDEVICE Device, D3D10DDI_HRESOURCE Resource, UINT Subresource, const D3D10_DDI_BOX *Box,
                            const VOID *Data, UINT Pitch, UINT Slice, UINT Flags)
{
    UNREFERENCED_PARAMETER(Flags);
    Upload(Device.pDrvPrivate, Resource.pDrvPrivate, Subresource, Box, Data, Pitch, Slice);
}

static void APIENTRY CopyRegion(D3D10DDI_HDEVICE Device, D3D10DDI_HRESOURCE hTarget, UINT TargetIndex, UINT X, UINT Y, UINT Z,
                                D3D10DDI_HRESOURCE hSource, UINT SourceIndex, const D3D10_DDI_BOX *Box, UINT Flags)
{
    RESOURCE *Target = hTarget.pDrvPrivate, *Source = hSource.pDrvPrivate;
    D3D10_DDI_BOX Part = {0}, Place;
    SURFACE From, To;

    UNREFERENCED_PARAMETER(Flags);
    if (!Source->PixelSize || Source->PixelSize != Target->PixelSize)
        return;
    if (Source->Storage.Allocation && Target->Storage.Allocation)
    {
        UINT FromLevel = SourceIndex % Source->Levels, ToLevel = TargetIndex % Target->Levels, Pitch = RowPitch(Source, FromLevel);
        RECT Rect;

        SetRect(&Rect, 0, 0, Smaller(Source->Width, FromLevel), Smaller(Source->Height, FromLevel));
        if (Box)
            SetRect(&Rect, Box->left, Box->top, Box->right, Box->bottom);
        Part.left = Rect.left;
        Part.top = Rect.top;
        OffsetRect(&Rect, (LONG)X - Rect.left, (LONG)Y - Rect.top);
        Rect.right = min(Rect.right, (LONG)Smaller(Target->Width, ToLevel));
        Rect.bottom = min(Rect.bottom, (LONG)Smaller(Target->Height, ToLevel));
        Draw(Device.pDrvPrivate, Target, TargetIndex, &Rect, 0, Source,
             Offset(Source, SourceIndex) + (SIZE_T)Part.top * Pitch + (SIZE_T)Part.left * Source->PixelSize, Pitch);
        return;
    }
    if (!Locate(Device.pDrvPrivate, Source, SourceIndex, &From) ||
        !Locate(Device.pDrvPrivate, Target, TargetIndex, &To))
        return;
    if (Box)
    {
        Part = *Box;
    }
    else
    {
        Part.right = From.Width;
        Part.bottom = From.Height;
        Part.back = From.Depth;
    }
    Place.left = X;
    Place.top = Y;
    Place.front = Z;
    Place.right = min(X + Part.right - Part.left, To.Width);
    Place.bottom = min(Y + Part.bottom - Part.top, To.Height);
    Place.back = min(Z + Part.back - Part.front, To.Depth);
    Upload(Device.pDrvPrivate, Target, TargetIndex, &Place,
           From.Pixels + Part.front * From.Slice + (SIZE_T)Part.top * From.Pitch + (SIZE_T)Part.left * Source->PixelSize, From.Pitch,
           (UINT)From.Slice);
}

static void APIENTRY Copy(D3D10DDI_HDEVICE Device, D3D10DDI_HRESOURCE hTarget, D3D10DDI_HRESOURCE hSource)
{
    RESOURCE *Target = hTarget.pDrvPrivate;
    UINT Index;

    for (Index = 0; Index < Target->Levels * Target->Elements; Index++)
        CopyRegion(Device, hTarget, Index, 0, 0, 0, hSource, Index, NULL, 0);
}

static void APIENTRY CreateTargetView(D3D10DDI_HDEVICE Device, const D3D10DDIARG_CREATERENDERTARGETVIEW *Create, D3D10DDI_HRENDERTARGETVIEW hView,
                                      D3D10DDI_HRTRENDERTARGETVIEW Runtime)
{
    VIEW *View = hView.pDrvPrivate;

    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(Runtime);
    View->Resource = Create->hDrvResource.pDrvPrivate;
    View->Subresource = 0;
    if (Create->ResourceDimension == D3D10DDIRESOURCE_TEXTURE2D)
        View->Subresource = Create->Tex2D.FirstArraySlice * View->Resource->Levels + Create->Tex2D.MipSlice;
}

static UINT Channel(FLOAT Value)
{
    return Value <= 0.0f ? 0 : Value >= 1.0f ? 255 : (UINT)(Value * 255.0f + 0.5f);
}

static void Fill(DEVICE *Device, const VIEW *View, const FLOAT Color[4], const RECT *Rect)
{
    const RESOURCE *Resource = View->Resource;
    UINT Pixel, Level = View->Subresource % Resource->Levels;
    SURFACE Target;
    RECT Whole;
    LONG X, Y;

    if (Resource->PixelSize != 4 || KernelFormat(Resource->Format) == D3DDDIFMT_A2B10G10R10)
        return;
    SetRect(&Whole, 0, 0, Smaller(Resource->Width, Level), Smaller(Resource->Height, Level));
    if (Rect && !IntersectRect(&Whole, &Whole, Rect))
        return;
    Pixel = Channel(Color[3]) << 24 | Channel(Color[1]) << 8;
    if (KernelFormat(Resource->Format) == D3DDDIFMT_A8B8G8R8)
        Pixel |= Channel(Color[2]) << 16 | Channel(Color[0]);
    else
        Pixel |= Channel(Color[0]) << 16 | Channel(Color[2]);
    if (Resource->Storage.Allocation)
    {
        Draw(Device, Resource, View->Subresource, &Whole, Pixel, NULL, 0, 0);
        return;
    }
    if (!Locate(Device, View->Resource, View->Subresource, &Target))
        return;
    for (Y = Whole.top; Y < Whole.bottom; Y++)
    {
        for (X = Whole.left; X < Whole.right; X++)
            ((UINT *)(Target.Pixels + (SIZE_T)Y * Target.Pitch))[X] = Pixel;
    }
}

static void APIENTRY ClearTarget(D3D10DDI_HDEVICE Device, D3D10DDI_HRENDERTARGETVIEW View, FLOAT Color[4])
{
    Fill(Device.pDrvPrivate, View.pDrvPrivate, Color, NULL);
}

static void APIENTRY ClearView(D3D10DDI_HDEVICE Device, D3D11DDI_HANDLETYPE Type, VOID *View, const FLOAT Color[4], const D3D10_DDI_RECT *Rects,
                               UINT Count)
{
    UINT Index;

    if (Type != D3D10DDI_HT_RENDERTARGETVIEW)
        return;
    for (Index = 0; Index < max(Count, 1); Index++)
        Fill(Device.pDrvPrivate, View, Color, Count ? (const RECT *)&Rects[Index] : NULL);
}

static SIZE_T APIENTRY CalcQuery(D3D10DDI_HDEVICE Device, const D3D10DDIARG_CREATEQUERY *Create)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(Create);
    return sizeof(QUERY);
}

static void APIENTRY CreateQuery(D3D10DDI_HDEVICE Device, const D3D10DDIARG_CREATEQUERY *Create, D3D10DDI_HQUERY Query, D3D10DDI_HRTQUERY Runtime)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(Runtime);
    ((QUERY *)Query.pDrvPrivate)->Type = Create->Query;
}

/* The driver has handed everything to the processor or to the GPU when the call that asks for it returns */
static void APIENTRY QueryData(D3D10DDI_HDEVICE Device, D3D10DDI_HQUERY hQuery, VOID *Data, UINT Size, UINT Flags)
{
    const QUERY *Query = hQuery.pDrvPrivate;
    LARGE_INTEGER Time;

    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(Flags);
    if (!Data)
        return;
    ZeroMemory(Data, Size);
    if (Query->Type == D3D10DDI_QUERY_EVENT && Size >= sizeof(BOOL))
        *(BOOL *)Data = TRUE;
    if (Query->Type == D3D10DDI_QUERY_TIMESTAMP)
        QueryPerformanceCounter(&Time);
    else if (Query->Type == D3D10DDI_QUERY_TIMESTAMPDISJOINT)
        QueryPerformanceFrequency(&Time);
    else
        return;
    if (Size >= sizeof(Time))
        CopyMemory(Data, &Time, sizeof(Time));
}

static BOOL APIENTRY Flush(D3D10DDI_HDEVICE Device, UINT Flags)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(Flags);
    return TRUE;
}

/* What Direct3D 11.0 asks of a format */
static UINT FormatSupport(DXGI_FORMAT Format)
{
    const UINT Sample = D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE | D3D11_1DDI_FORMAT_SUPPORT_SHADER_GATHER;
    const UINT Load = D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_LOAD;
    const UINT Target = D3D10_DDI_FORMAT_SUPPORT_RENDERTARGET | D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET | Load;
    const UINT Blend = D3D10_DDI_FORMAT_SUPPORT_BLENDABLE;
    const UINT Buffer = D3D11_1DDI_FORMAT_SUPPORT_VERTEX_BUFFER | D3D11_1DDI_FORMAT_SUPPORT_BUFFER | D3D11_1DDI_FORMAT_SUPPORT_UAV_WRITES;

    switch (Format)
    {
        case DXGI_FORMAT_R32G32B32_TYPELESS:
        case DXGI_FORMAT_BC1_TYPELESS:
        case DXGI_FORMAT_BC2_TYPELESS:
        case DXGI_FORMAT_BC3_TYPELESS:
        case DXGI_FORMAT_BC4_TYPELESS:
        case DXGI_FORMAT_BC5_TYPELESS:
        case DXGI_FORMAT_BC6H_TYPELESS:
        case DXGI_FORMAT_BC7_TYPELESS:
        case DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM:
            return 0;
        case DXGI_FORMAT_R32G32B32A32_TYPELESS:
        case DXGI_FORMAT_R16G16B16A16_TYPELESS:
        case DXGI_FORMAT_R32G32_TYPELESS:
        case DXGI_FORMAT_R10G10B10A2_TYPELESS:
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        case DXGI_FORMAT_R16G16_TYPELESS:
        case DXGI_FORMAT_R8G8_TYPELESS:
        case DXGI_FORMAT_R8_TYPELESS:
        case DXGI_FORMAT_B8G8R8A8_TYPELESS:
        case DXGI_FORMAT_B8G8R8X8_TYPELESS:
        case DXGI_FORMAT_R32G8X24_TYPELESS:
        case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
        case DXGI_FORMAT_R32_TYPELESS:
        case DXGI_FORMAT_D32_FLOAT:
        case DXGI_FORMAT_R24G8_TYPELESS:
        case DXGI_FORMAT_D24_UNORM_S8_UINT:
        case DXGI_FORMAT_R16_TYPELESS:
        case DXGI_FORMAT_D16_UNORM:
            return D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET;
        case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
        case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
            return Sample | Load;
        case DXGI_FORMAT_X32_TYPELESS_G8X24_UINT:
        case DXGI_FORMAT_X24_TYPELESS_G8_UINT:
            return Load;
        case DXGI_FORMAT_R32G32B32_FLOAT:
        case DXGI_FORMAT_R32G32B32_UINT:
        case DXGI_FORMAT_R32G32B32_SINT:
            return D3D11_1DDI_FORMAT_SUPPORT_VERTEX_BUFFER | D3D11_1DDI_FORMAT_SUPPORT_BUFFER;
        case DXGI_FORMAT_R32G32B32A32_UINT:
        case DXGI_FORMAT_R32G32B32A32_SINT:
        case DXGI_FORMAT_R16G16B16A16_UINT:
        case DXGI_FORMAT_R16G16B16A16_SINT:
        case DXGI_FORMAT_R32G32_UINT:
        case DXGI_FORMAT_R32G32_SINT:
        case DXGI_FORMAT_R10G10B10A2_UINT:
        case DXGI_FORMAT_R8G8B8A8_UINT:
        case DXGI_FORMAT_R8G8B8A8_SINT:
        case DXGI_FORMAT_R16G16_UINT:
        case DXGI_FORMAT_R16G16_SINT:
        case DXGI_FORMAT_R32_UINT:
        case DXGI_FORMAT_R32_SINT:
        case DXGI_FORMAT_R8G8_UINT:
        case DXGI_FORMAT_R8G8_SINT:
        case DXGI_FORMAT_R16_UINT:
        case DXGI_FORMAT_R16_SINT:
        case DXGI_FORMAT_R8_UINT:
        case DXGI_FORMAT_R8_SINT:
            return Target | Buffer;
        case DXGI_FORMAT_R32G32B32A32_FLOAT:
        case DXGI_FORMAT_R16G16B16A16_FLOAT:
        case DXGI_FORMAT_R16G16B16A16_UNORM:
        case DXGI_FORMAT_R16G16B16A16_SNORM:
        case DXGI_FORMAT_R32G32_FLOAT:
        case DXGI_FORMAT_R10G10B10A2_UNORM:
        case DXGI_FORMAT_R11G11B10_FLOAT:
        case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_R8G8B8A8_SNORM:
        case DXGI_FORMAT_R16G16_FLOAT:
        case DXGI_FORMAT_R16G16_UNORM:
        case DXGI_FORMAT_R16G16_SNORM:
        case DXGI_FORMAT_R32_FLOAT:
        case DXGI_FORMAT_R8G8_UNORM:
        case DXGI_FORMAT_R8G8_SNORM:
        case DXGI_FORMAT_R16_FLOAT:
        case DXGI_FORMAT_R16_UNORM:
        case DXGI_FORMAT_R16_SNORM:
        case DXGI_FORMAT_R8_UNORM:
        case DXGI_FORMAT_R8_SNORM:
        case DXGI_FORMAT_A8_UNORM:
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_B8G8R8X8_UNORM:
            return Sample | Target | Blend | Buffer;
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
            return Sample | Target | Blend;
        case DXGI_FORMAT_R9G9B9E5_SHAREDEXP:
        case DXGI_FORMAT_R8G8_B8G8_UNORM:
        case DXGI_FORMAT_G8R8_G8B8_UNORM:
        case DXGI_FORMAT_BC1_UNORM:
        case DXGI_FORMAT_BC1_UNORM_SRGB:
        case DXGI_FORMAT_BC2_UNORM:
        case DXGI_FORMAT_BC2_UNORM_SRGB:
        case DXGI_FORMAT_BC3_UNORM:
        case DXGI_FORMAT_BC3_UNORM_SRGB:
        case DXGI_FORMAT_BC4_UNORM:
        case DXGI_FORMAT_BC4_SNORM:
        case DXGI_FORMAT_BC5_UNORM:
        case DXGI_FORMAT_BC5_SNORM:
        case DXGI_FORMAT_BC6H_UF16:
        case DXGI_FORMAT_BC6H_SF16:
        case DXGI_FORMAT_BC7_UNORM:
        case DXGI_FORMAT_BC7_UNORM_SRGB:
            return Sample;
        default:
            return D3D10_DDI_FORMAT_SUPPORT_NOT_SUPPORTED;
    }
}

static void APIENTRY CheckFormat(D3D10DDI_HDEVICE Device, DXGI_FORMAT Format, UINT *Support)
{
    UNREFERENCED_PARAMETER(Device);
    *Support = FormatSupport(Format);
}

static void APIENTRY CheckMultisample(D3D10DDI_HDEVICE Device, DXGI_FORMAT Format, UINT Samples, UINT *Levels)
{
    UNREFERENCED_PARAMETER(Device);
    *Levels = (FormatSupport(Format) & D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET) && (Samples == 1 || Samples == 4 || Samples == 8);
}

static void APIENTRY CheckCounterInfo(D3D10DDI_HDEVICE Device, D3D10DDI_COUNTER_INFO *Info)
{
    UNREFERENCED_PARAMETER(Device);
    ZeroMemory(Info, sizeof(*Info));
}

static void APIENTRY CheckDeferredHandles(D3D10DDI_HDEVICE Device, UINT *Count, D3D11DDI_HANDLESIZE *Sizes)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(Sizes);
    *Count = 0;
}

static void APIENTRY CheckDirectFlip(D3D10DDI_HDEVICE Device, D3D10DDI_HRESOURCE First, D3D10DDI_HRESOURCE Second, UINT Flags, BOOL *Supported)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(First);
    UNREFERENCED_PARAMETER(Second);
    UNREFERENCED_PARAMETER(Flags);
    *Supported = TRUE;
}

static void APIENTRY DestroyDevice(D3D10DDI_HDEVICE hDevice)
{
    DEVICE *Device = hDevice.pDrvPrivate;
    D3DDDICB_DESTROYCONTEXT Destroy = {Device->Context};
    D3DDDI_DESTROYPAGINGQUEUE Queue = {Device->PagingQueue};

    if (Device->PagingQueue)
        Device->Kernel->pfnDestroyPagingQueueCb(Device->Runtime, &Queue);
    Device->Kernel->pfnDestroyContextCb(Device->Runtime, &Destroy);
}

static HRESULT APIENTRY DxgiPresent(DXGI_DDI_ARG_PRESENT *Args)
{
    DEVICE *Device = (DEVICE *)Args->hDevice;
    const RESOURCE *Source = (const RESOURCE *)Args->hSurfaceToPresent, *Target = (const RESOURCE *)Args->hDstResource;
    DXGIDDICB_PRESENT Present = {0};

    Present.hSrcAllocation = Source->Storage.Allocation;
    if (Target)
        Present.hDstAllocation = Target->Storage.Allocation;
    Present.pDXGIContext = Args->pDXGIContext;
    Present.hContext = Device->Context;
    return Device->Dxgi->pfnPresentCb(Device->Runtime, &Present);
}

static HRESULT APIENTRY DxgiGammaCaps(DXGI_DDI_ARG_GET_GAMMA_CONTROL_CAPS *Args)
{
    ZeroMemory(Args->pGammaCapabilities, sizeof(*Args->pGammaCapabilities));
    return S_OK;
}

static HRESULT APIENTRY DxgiSetDisplayMode(DXGI_DDI_ARG_SETDISPLAYMODE *Args)
{
    DEVICE *Device = (DEVICE *)Args->hDevice;
    D3DDDICB_SETDISPLAYMODE Mode = {((const RESOURCE *)Args->hResource)->Storage.Allocation};

    return Device->Kernel->pfnSetDisplayModeCb(Device->Runtime, &Mode);
}

static HRESULT APIENTRY DxgiResidency(DXGI_DDI_ARG_QUERYRESOURCERESIDENCY *Args)
{
    SIZE_T Index;

    for (Index = 0; Index < Args->Resources; Index++)
        Args->pStatus[Index] = DXGI_DDI_RESIDENCY_FULLY_RESIDENT;
    return S_OK;
}

static HRESULT APIENTRY DxgiRotate(DXGI_DDI_ARG_ROTATE_RESOURCE_IDENTITIES *Args)
{
    STORAGE First;
    UINT Index;

    if (!Args->Resources)
        return S_OK;
    First = ((RESOURCE *)Args->pResources[0])->Storage;
    for (Index = 0; Index + 1 < Args->Resources; Index++)
        ((RESOURCE *)Args->pResources[Index])->Storage = ((const RESOURCE *)Args->pResources[Index + 1])->Storage;
    ((RESOURCE *)Args->pResources[Index])->Storage = First;
    return S_OK;
}

static HRESULT APIENTRY DxgiBlt(DXGI_DDI_ARG_BLT *Args)
{
    D3D10DDI_HDEVICE Device = {(void *)Args->hDevice};
    D3D10DDI_HRESOURCE Target = {(void *)Args->hDstResource}, Source = {(void *)Args->hSrcResource};

    CopyRegion(Device, Target, Args->DstSubresource, Args->DstLeft, Args->DstTop, 0, Source, Args->SrcSubresource, NULL, 0);
    return S_OK;
}

/* The overlay structures of dxgiddi.h as Microsoft documents them */
typedef struct _OVERLAY_ATTRIBUTES
{
    UINT Flags;
    RECT SrcRect, DstRect, ClipRect;
    DXGI_DDI_MODE_ROTATION Rotation;
    UINT Blend;
    UINT DirtyRectCount;
    RECT *pDirtyRects;
    UINT NumFilters;
    void *pFilters;
    UINT VideoFrameFormat;
    UINT YCbCrFlags;
    UINT StereoFormat;
    BOOL StereoLeftViewFrame0;
    BOOL StereoBaseViewFrame0;
    UINT StereoFlipMode;
    UINT StretchQuality;
} OVERLAY_ATTRIBUTES;

typedef struct _OVERLAY_PLANE
{
    UINT LayerIndex;
    BOOL Enabled;
    DXGI_DDI_HRESOURCE hResource;
    UINT SubResourceIndex;
    OVERLAY_ATTRIBUTES PlaneAttributes;
} OVERLAY_PLANE;

typedef struct _PRESENT_OVERLAY
{
    DXGI_DDI_HDEVICE hDevice;
    void *pDXGIContext;
    D3DDDI_VIDEO_PRESENT_SOURCE_ID VidPnSourceId;
    DXGI_DDI_PRESENT_FLAGS Flags;
    DXGI_DDI_FLIP_INTERVAL_TYPE FlipInterval;
    UINT PresentPlaneCount;
    OVERLAY_PLANE *pPresentPlanes;
    UINT Reserved;
} PRESENT_OVERLAY;

#define MAX_OVERLAY_ALLOCATIONS 16

typedef struct _PRESENT_OVERLAY_CALLBACK
{
    void *pDXGIContext;
    HANDLE hContext;
    UINT BroadcastContextCount;
    HANDLE BroadcastContext[D3DDDI_MAX_BROADCAST_CONTEXT];
    DWORD AllocationInfoCount;
    struct
    {
        D3DKMT_HANDLE PresentAllocation;
        UINT SubResourceIndex;
    } AllocationInfo[MAX_OVERLAY_ALLOCATIONS];
} PRESENT_OVERLAY_CALLBACK;

static HRESULT APIENTRY DxgiPresentOverlay(PRESENT_OVERLAY *Args)
{
    DEVICE *Device = (DEVICE *)Args->hDevice;
    PRESENT_OVERLAY_CALLBACK Present = {0};
    UINT Index;

    if (Args->PresentPlaneCount > MAX_OVERLAY_ALLOCATIONS)
        return E_INVALIDARG;
    Present.pDXGIContext = Args->pDXGIContext;
    Present.hContext = Device->Context;
    for (Index = 0; Index < Args->PresentPlaneCount; Index++)
    {
        const OVERLAY_PLANE *Plane = &Args->pPresentPlanes[Index];

        if (!Plane->Enabled)
            continue;
        Present.AllocationInfo[Present.AllocationInfoCount].PresentAllocation = ((const RESOURCE *)Plane->hResource)->Storage.Allocation;
        Present.AllocationInfo[Present.AllocationInfoCount++].SubResourceIndex = Plane->SubResourceIndex;
    }
    return Device->Dxgi->pfnPresentMultiplaneOverlayCb(Device->Runtime, &Present);
}

typedef struct _BLT1
{
    DXGI_DDI_HDEVICE hDevice;
    DXGI_DDI_HRESOURCE hDstResource;
    UINT DstSubresource, DstLeft, DstTop, DstRight, DstBottom;
    DXGI_DDI_HRESOURCE hSrcResource;
    UINT SrcSubresource, SrcLeft, SrcTop, SrcRight, SrcBottom;
    DXGI_DDI_ARG_BLT_FLAGS Flags;
    DXGI_DDI_MODE_ROTATION Rotate;
} BLT1;

static HRESULT APIENTRY DxgiBlt1(BLT1 *Args)
{
    D3D10DDI_HDEVICE Device = {(void *)Args->hDevice};
    D3D10DDI_HRESOURCE Target = {(void *)Args->hDstResource}, Source = {(void *)Args->hSrcResource};
    D3D10_DDI_BOX Box = {Args->SrcLeft, Args->SrcTop, 0, Args->SrcRight, Args->SrcBottom, 1};

    CopyRegion(Device, Target, Args->DstSubresource, Args->DstLeft, Args->DstTop, 0, Source, Args->SrcSubresource, &Box, 0);
    return S_OK;
}

typedef struct _RECLAIM_RESOURCES
{
    DXGI_DDI_HDEVICE hDevice;
    const DXGI_DDI_HRESOURCE *pResources;
    BOOL *pDiscarded;
    UINT Resources;
} RECLAIM_RESOURCES;

/* Offered memory is never taken away here */
static HRESULT APIENTRY DxgiReclaim(RECLAIM_RESOURCES *Args)
{
    if (Args->pDiscarded)
        ZeroMemory(Args->pDiscarded, Args->Resources * sizeof(*Args->pDiscarded));
    return S_OK;
}

static HRESULT APIENTRY DxgiSucceed(void *Args)
{
    UNREFERENCED_PARAMETER(Args);
    return S_OK;
}

static HRESULT APIENTRY DxgiUnsupported(void *Args)
{
    UNREFERENCED_PARAMETER(Args);
    return E_NOTIMPL;
}

/* DXGI1_2_DDI_BASE_FUNCTIONS as Microsoft documents it */
typedef struct _DXGI_FUNCTIONS
{
    DXGI1_1_DDI_BASE_FUNCTIONS Base;
    HRESULT (APIENTRY *Blt1)(void *);
    HRESULT (APIENTRY *OfferResources)(void *);
    HRESULT (APIENTRY *ReclaimResources)(void *);
    HRESULT (APIENTRY *GetMultiplaneOverlayCaps)(void *);
    HRESULT (APIENTRY *GetMultiplaneOverlayFilterRange)(void *);
    HRESULT (APIENTRY *CheckMultiplaneOverlaySupport)(void *);
    HRESULT (APIENTRY *PresentMultiplaneOverlay)(void *);
} DXGI_FUNCTIONS;

static void FillDxgi(DXGI_FUNCTIONS *Functions)
{
    Functions->Base.pfnPresent = DxgiPresent;
    Functions->Base.pfnGetGammaCaps = DxgiGammaCaps;
    Functions->Base.pfnSetDisplayMode = DxgiSetDisplayMode;
    Functions->Base.pfnSetResourcePriority = (void *)DxgiSucceed;
    Functions->Base.pfnQueryResourceResidency = DxgiResidency;
    Functions->Base.pfnRotateResourceIdentities = DxgiRotate;
    Functions->Base.pfnBlt = DxgiBlt;
    Functions->Base.pfnResolveSharedResource = (void *)DxgiSucceed;
    Functions->Blt1 = (void *)DxgiBlt1;
    Functions->OfferResources = DxgiSucceed;
    Functions->ReclaimResources = (void *)DxgiReclaim;
    Functions->GetMultiplaneOverlayCaps = DxgiUnsupported;
    Functions->GetMultiplaneOverlayFilterRange = DxgiUnsupported;
    Functions->CheckMultiplaneOverlaySupport = DxgiUnsupported;
    Functions->PresentMultiplaneOverlay = (void *)DxgiPresentOverlay;
}

static void APIENTRY FillDevice(D3D10DDI_HDEVICE Device, D3D11_1DDI_DEVICEFUNCS *Functions)
{
    UINT Index;

    UNREFERENCED_PARAMETER(Device);
    for (Index = 0; Index < sizeof(*Functions) / sizeof(void *); Index++)
        ((void **)Functions)[Index] = (void *)Ignore;

    Functions->pfnDefaultConstantBufferUpdateSubresourceUP = Update;
    Functions->pfnResourceUpdateSubresourceUP = Update;
    Functions->pfnDynamicIABufferMapNoOverwrite = Map;
    Functions->pfnDynamicConstantBufferMapDiscard = Map;
    Functions->pfnDynamicIABufferMapDiscard = Map;
    Functions->pfnDynamicResourceMapDiscard = Map;
    Functions->pfnDynamicConstantBufferMapNoOverwrite = Map;
    Functions->pfnStagingResourceMap = Map;
    Functions->pfnResourceMap = Map;
    Functions->pfnResourceCopyRegion = CopyRegion;
    Functions->pfnResourceConvertRegion = CopyRegion;
    Functions->pfnResourceCopy = Copy;
    Functions->pfnResourceConvert = Copy;
    Functions->pfnClearRenderTargetView = ClearTarget;
    Functions->pfnClearView = ClearView;
    Functions->pfnCalcPrivateQuerySize = CalcQuery;
    Functions->pfnCreateQuery = CreateQuery;
    Functions->pfnQueryGetData = QueryData;
    Functions->pfnFlush = Flush;
    Functions->pfnRelocateDeviceFuncs = FillDevice;
    Functions->pfnCalcPrivateResourceSize = CalcResource;
    Functions->pfnCalcPrivateOpenedResourceSize = CalcOpenedResource;
    Functions->pfnCreateResource = CreateResource;
    Functions->pfnOpenResource = OpenResource;
    Functions->pfnDestroyResource = DestroyResource;
    Functions->pfnCreateRenderTargetView = CreateTargetView;
    Functions->pfnCheckFormatSupport = CheckFormat;
    Functions->pfnCheckMultisampleQualityLevels = CheckMultisample;
    Functions->pfnCheckCounterInfo = CheckCounterInfo;
    Functions->pfnCheckDeferredContextHandleSizes = CheckDeferredHandles;
    Functions->pfnCheckDirectFlipSupport = CheckDirectFlip;
    Functions->pfnDestroyDevice = DestroyDevice;

    Functions->pfnCalcPrivateShaderResourceViewSize = (void *)SmallObject;
    Functions->pfnCalcPrivateRenderTargetViewSize = (void *)SmallObject;
    Functions->pfnCalcPrivateDepthStencilViewSize = (void *)SmallObject;
    Functions->pfnCalcPrivateElementLayoutSize = (void *)SmallObject;
    Functions->pfnCalcPrivateBlendStateSize = (void *)SmallObject;
    Functions->pfnCalcPrivateDepthStencilStateSize = (void *)SmallObject;
    Functions->pfnCalcPrivateRasterizerStateSize = (void *)SmallObject;
    Functions->pfnCalcPrivateShaderSize = (void *)SmallObject;
    Functions->pfnCalcPrivateGeometryShaderWithStreamOutput = (void *)SmallObject;
    Functions->pfnCalcPrivateSamplerSize = (void *)SmallObject;
    Functions->pfnCalcPrivateTessellationShaderSize = (void *)SmallObject;
    Functions->pfnCalcPrivateUnorderedAccessViewSize = (void *)SmallObject;
    Functions->pfnCalcDeferredContextHandleSize = (void *)SmallObject;
    Functions->pfnCalcPrivateDeferredContextSize = (void *)SmallObject;
    Functions->pfnCalcPrivateCommandListSize = (void *)SmallObject;
}

static SIZE_T APIENTRY CalcDevice(D3D10DDI_HADAPTER Adapter, const D3D10DDIARG_CALCPRIVATEDEVICESIZE *Args)
{
    UNREFERENCED_PARAMETER(Adapter);
    UNREFERENCED_PARAMETER(Args);
    return sizeof(DEVICE);
}

static HRESULT APIENTRY CreateDevice(D3D10DDI_HADAPTER Adapter, D3D10DDIARG_CREATEDEVICE *Create)
{
    DEVICE *Device = Create->hDrvDevice.pDrvPrivate;
    D3DDDICB_CREATEPAGINGQUEUE Queue = {0};
    D3DDDICB_CREATECONTEXT Context = {0};
    HRESULT Result;

    UNREFERENCED_PARAMETER(Adapter);
    if (Create->Interface != D3D11_1_DDI_INTERFACE_VERSION)
        return E_NOINTERFACE;
    ZeroMemory(Device, sizeof(*Device));
    Device->Runtime = Create->hRTDevice.handle;
    Device->Core = Create->hRTCoreLayer;
    Device->SetError = Create->p11UMCallbacks->pfnSetErrorCb;
    Device->Kernel = Create->pKTCallbacks;
    Device->Dxgi = Create->DXGIBaseDDI.pDXGIBaseCallbacks;
    Context.EngineAffinity = 1;
    Result = Device->Kernel->pfnCreateContextCb(Device->Runtime, &Context);
    if (FAILED(Result))
        return Result;
    Device->Context = Context.hContext;
    Device->Commands = Context.pCommandBuffer;
    Device->CommandSize = Context.CommandBufferSize;
    Device->Allocations = Context.pAllocationList;
    Device->AllocationSize = Context.AllocationListSize;
    Device->Patches = Context.pPatchLocationList;
    Device->PatchSize = Context.PatchLocationListSize;
    Queue.Priority = D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL;
    if (Device->Kernel->pfnCreatePagingQueueCb && SUCCEEDED(Device->Kernel->pfnCreatePagingQueueCb(Device->Runtime, &Queue)))
    {
        Device->PagingQueue = Queue.hPagingQueue;
        Device->PagingFence = Queue.hSyncObject;
    }
    FillDevice(Create->hDrvDevice, Create->p11_1DeviceFuncs);
    FillDxgi((DXGI_FUNCTIONS *)Create->DXGIBaseDDI.pDXGIDDIBaseFunctions2);
    return S_OK;
}

static HRESULT APIENTRY GetSupportedVersions(D3D10DDI_HADAPTER Adapter, UINT32 *Count, UINT64 *Versions)
{
    UNREFERENCED_PARAMETER(Adapter);
    if (Versions)
    {
        if (*Count < 1)
            return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
        Versions[0] = D3D11_1_DDI_SUPPORTED;
    }
    *Count = 1;
    return S_OK;
}

static HRESULT APIENTRY GetCaps(D3D10DDI_HADAPTER Adapter, const D3D10_2DDIARG_GETCAPS *Args)
{
    UNREFERENCED_PARAMETER(Adapter);
    ZeroMemory(Args->pData, Args->DataSize);
    if (Args->Type == D3D11DDICAPS_3DPIPELINESUPPORT)
        ((D3D11DDI_3DPIPELINESUPPORT_CAPS *)Args->pData)->Caps = FEATURE_LEVELS;
    if (Args->Type == D3D11DDICAPS_SHADER)
        ((D3D11DDI_SHADER_CAPS *)Args->pData)->Caps = D3D11DDICAPS_SHADER_COMPUTE_PLUS_RAW_AND_STRUCTURED_BUFFERS_IN_SHADER_4_X;
    return S_OK;
}

static HRESULT APIENTRY CloseAdapter(D3D10DDI_HADAPTER Adapter)
{
    HeapFree(GetProcessHeap(), 0, Adapter.pDrvPrivate);
    return S_OK;
}

HRESULT APIENTRY OpenAdapter10(D3D10DDIARG_OPENADAPTER *Args)
{
    UNREFERENCED_PARAMETER(Args);
    return E_NOTIMPL;
}

HRESULT APIENTRY OpenAdapter10_2(D3D10DDIARG_OPENADAPTER *Args)
{
    ADAPTER *Adapter;
    ULONG Options = 0;
    D3DDDICB_QUERYADAPTERINFO Query = {&Options, sizeof(Options)};
    HRESULT Result = Args->pAdapterCallbacks->pfnQueryAdapterInfoCb(Args->hRTAdapter.handle, &Query);

    if (FAILED(Result))
        return Result;
    /* The driver has Direct3D only while its options ask for it */
    if (!(Options & TESTGPU_OPTION_D3D))
        return E_FAIL;
    Adapter = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*Adapter));
    if (!Adapter)
        return E_OUTOFMEMORY;
    Adapter->Runtime = Args->hRTAdapter.handle;
    Adapter->Options = Options;
    Args->hAdapter.pDrvPrivate = Adapter;
    Args->pAdapterFuncs_2->pfnCalcPrivateDeviceSize = CalcDevice;
    Args->pAdapterFuncs_2->pfnCreateDevice = CreateDevice;
    Args->pAdapterFuncs_2->pfnCloseAdapter = CloseAdapter;
    Args->pAdapterFuncs_2->pfnGetSupportedVersions = GetSupportedVersions;
    Args->pAdapterFuncs_2->pfnGetCaps = GetCaps;
    return S_OK;
}

BOOL WINAPI DllMain(HINSTANCE Instance, DWORD Reason, LPVOID Reserved)
{
    UNREFERENCED_PARAMETER(Reserved);
    if (Reason == DLL_PROCESS_ATTACH)
        DisableThreadLibraryCalls(Instance);
    return TRUE;
}
