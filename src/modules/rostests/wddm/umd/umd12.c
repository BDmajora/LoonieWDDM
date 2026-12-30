/*
 * PROJECT:     LiberNT WDDM tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Direct3D 12 user-mode driver of the test GPU: queues, resources and presents, without any drawing
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <windef.h>
#include <winbase.h>
#include <winerror.h>
#include <winuser.h>
#include <string.h>
#include <d3dumddi.h>
#include <d3d10umddi.h>
#include <d3d12umddi.h>
#include "../testgpu_driver.h"

#define HEAP_ALIGNMENT 65536

C_ASSERT(sizeof(void *) == 8);

typedef struct _DEVICE12
{
    D3D12DDI_HRTDEVICE Runtime;
    D3DDDI_DEVICECALLBACKS Kernel;
    D3D12DDI_CORELAYER_DEVICECALLBACKS_0062 Core;
} DEVICE12;

static D3D12DDI_HRTTABLE ListTable;

typedef struct _QUEUE12
{
    D3D12DDI_HRTCOMMANDQUEUE Runtime;
    HANDLE Context;
} QUEUE12;

typedef struct _HEAP12
{
    D3DKMT_HANDLE Allocation;
    HANDLE Runtime;
    BYTE *Memory;
    UINT64 Size;
} HEAP12;

typedef struct _RESOURCE12
{
    HEAP12 *Heap;
    UINT64 Offset;
    UINT64 Address;
    UINT Pitch;
    UINT Height;
} RESOURCE12;

typedef struct _DESCRIPTORS12
{
    BYTE *Memory;
} DESCRIPTORS12;

static UINT_PTR APIENTRY Ignore(void)
{
    return 0;
}

static SIZE_T APIENTRY SmallObject(void)
{
    return 64;
}

static UINT PixelSize(DXGI_FORMAT Format)
{
    switch (Format)
    {
        case DXGI_FORMAT_R16G16B16A16_TYPELESS:
        case DXGI_FORMAT_R16G16B16A16_FLOAT:
            return 8;
        case DXGI_FORMAT_R32G32B32A32_TYPELESS:
        case DXGI_FORMAT_R32G32B32A32_FLOAT:
            return 16;
        default:
            return 4;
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

static UINT RowPitch(const D3D12DDIARG_CREATERESOURCE_0109 *Create)
{
    return ((UINT)Create->Width * PixelSize(Create->Format) + 255) & ~255u;
}

static UINT64 ResourceSize(const D3D12DDIARG_CREATERESOURCE_0109 *Create)
{
    if (Create->ResourceType == D3D12DDI_RT_BUFFER)
        return Create->Width;
    return (UINT64)RowPitch(Create) * max(Create->Height, 1) * max(Create->DepthOrArraySize, 1) * 2;
}

static UINT64 AlignedSize(const D3D12DDIARG_CREATERESOURCE_0109 *Create)
{
    return (ResourceSize(Create) + HEAP_ALIGNMENT - 1) & ~(UINT64)(HEAP_ALIGNMENT - 1);
}

static HRESULT APIENTRY GetSupportedVersions(D3D12DDI_HADAPTER Adapter, UINT32 *Count, UINT64 *Versions)
{
    UNREFERENCED_PARAMETER(Adapter);
    if (Versions)
    {
        if (*Count < 1)
            return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
        Versions[0] = D3D12DDI_SUPPORTED_0082;
    }
    *Count = 1;
    return S_OK;
}

static HRESULT APIENTRY GetCaps(D3D12DDI_HADAPTER Adapter, const D3D12DDIARG_GETCAPS *Args)
{
    static const D3D12DDI_SHADER_MODEL Models[] = {D3D12DDI_SHADER_MODEL_5_1_RELEASE_0011, D3D12DDI_SHADER_MODEL_6_0_RELEASE_0011};

    UNREFERENCED_PARAMETER(Adapter);
    if (Args->Type == D3D12DDICAPS_TYPE_0011_SHADER_MODELS)
    {
        D3D12DDI_D3D12_SHADER_MODELS_DATA_0011 *Data = Args->pData;

        if (Data->pShaderModelsSupported)
            CopyMemory(Data->pShaderModelsSupported, Models, min(*Data->pNumShaderModelsSupported, ARRAYSIZE(Models)) * sizeof(Models[0]));
        *Data->pNumShaderModelsSupported = ARRAYSIZE(Models);
        return S_OK;
    }
    if (Args->Type == D3D12DDICAPS_TYPE_0081_3DPIPELINESUPPORT1)
    {
        ((D3D12DDI_3DPIPELINESUPPORT1_DATA_0081 *)Args->pData)->MaximumDriverSupportedFeatureLevel = D3D12DDI_3DPIPELINELEVEL_11_1;
        return S_OK;
    }
    ZeroMemory(Args->pData, Args->DataSize);
    switch (Args->Type)
    {
        case D3D12DDICAPS_TYPE_3DPIPELINESUPPORT:
            *(D3D12DDI_3DPIPELINELEVEL *)Args->pData = D3D12DDI_3DPIPELINELEVEL_11_1;
            break;
        case D3D12DDICAPS_TYPE_D3D12_OPTIONS:
        {
            D3D12DDI_D3D12_OPTIONS_DATA_0089 Options = {D3D12DDI_RESOURCE_BINDING_TIER_1};

            Options.ResourceHeapTier = D3D12DDI_RESOURCE_HEAP_TIER_2;
            Options.OutputMergerLogicOp = TRUE;
            Options.CopyQueueTimestampQueriesSupported = TRUE;
            Options.WriteBufferImmediateQueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D | D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE |
                                                     D3D12DDI_COMMAND_QUEUE_FLAG_COPY;
            CopyMemory(Args->pData, &Options, min(Args->DataSize, sizeof(Options)));
            break;
        }
        case D3D12DDICAPS_TYPE_SHADER:
        {
            D3D12DDI_SHADER_CAPS_0084 Shader = {D3D12DDI_SHADER_MIN_PRECISION_NONE};

            Shader.DoubleOps = Shader.TypedUAVLoadAdditionalFormats = TRUE;
            Shader.WaveLaneCountMin = Shader.WaveLaneCountMax = Shader.TotalLaneCount = 4;
            CopyMemory(Args->pData, &Shader, min(Args->DataSize, sizeof(Shader)));
            break;
        }
        case D3D12DDICAPS_TYPE_0050_HARDWARE_SCHEDULING_CAPS:
            *(UINT *)Args->pData = 1;
            break;
        case D3D12DDICAPS_TYPE_MEMORY_ARCHITECTURE:
        {
            D3D12DDI_MEMORY_ARCHITECTURE_CAPS_0041 Memory = {TRUE, TRUE, TRUE};

            CopyMemory(Args->pData, &Memory, min(Args->DataSize, sizeof(Memory)));
            break;
        }
        case D3D12DDICAPS_TYPE_0022_TEXTURE_LAYOUT:
            break;
        case D3D12DDICAPS_TYPE_TEXTURE_LAYOUT_SETS:
        {
            D3D12DDI_ROW_MAJOR_LAYOUT_CAPS *Layout = Args->pData;

            Layout->SubCaps[0].MaxElementSize = Layout->SubCaps[1].MaxElementSize = 16;
            Layout->SubCaps[0].BaseOffsetAlignment = Layout->SubCaps[1].BaseOffsetAlignment = 512;
            Layout->SubCaps[0].PitchAlignment = Layout->SubCaps[1].PitchAlignment = 256;
            Layout->SubCaps[0].DepthPitchAlignment = Layout->SubCaps[1].DepthPitchAlignment = 256;
            break;
        }
        case D3D12DDICAPS_TYPE_GPUVA_CAPS:
            ((D3D12DDI_GPUVA_CAPS_0004 *)Args->pData)->MaxGPUVirtualAddressBitsPerResource = 40;
            break;
        case D3D12DDICAPS_TYPE_ARCHITECTURE_INFO:
        case D3D12DDICAPS_TYPE_0023_UMD_BASED_COMMAND_QUEUE_PRIORITY:
        case D3D12DDICAPS_TYPE_0022_CPU_PAGE_TABLE_FALSE_POSITIVES:
            break;
        default:
            return E_INVALIDARG;
    }
    return S_OK;
}

static SIZE_T APIENTRY CalcDevice(D3D12DDI_HADAPTER Adapter, const D3D12DDIARG_CALCPRIVATEDEVICESIZE *Args)
{
    UNREFERENCED_PARAMETER(Adapter);
    return sizeof(DEVICE12);
}

static HRESULT APIENTRY CreateDevice(D3D12DDI_HADAPTER Adapter, const D3D12DDIARG_CREATEDEVICE_0109 *Create)
{
    DEVICE12 *Device = Create->hDrvDevice.pDrvPrivate;

    UNREFERENCED_PARAMETER(Adapter);
    ZeroMemory(Device, sizeof(*Device));
    Device->Runtime = Create->hRTDevice;
    Device->Kernel = *Create->pKTCallbacks;
    Device->Core = *Create->p12UMCallbacks_0062;
    return S_OK;
}

static UINT FormatSupport(DXGI_FORMAT Format)
{
    switch (Format)
    {
        case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
        case DXGI_FORMAT_X32_TYPELESS_G8X24_UINT:
        case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
        case DXGI_FORMAT_X24_TYPELESS_G8_UINT:
        case DXGI_FORMAT_R9G9B9E5_SHAREDEXP:
        case DXGI_FORMAT_R8G8_B8G8_UNORM:
        case DXGI_FORMAT_G8R8_G8B8_UNORM:
        case DXGI_FORMAT_BC1_TYPELESS:
        case DXGI_FORMAT_BC1_UNORM:
        case DXGI_FORMAT_BC1_UNORM_SRGB:
        case DXGI_FORMAT_BC2_TYPELESS:
        case DXGI_FORMAT_BC2_UNORM:
        case DXGI_FORMAT_BC2_UNORM_SRGB:
        case DXGI_FORMAT_BC3_TYPELESS:
        case DXGI_FORMAT_BC3_UNORM:
        case DXGI_FORMAT_BC3_UNORM_SRGB:
        case DXGI_FORMAT_BC4_TYPELESS:
        case DXGI_FORMAT_BC4_UNORM:
        case DXGI_FORMAT_BC4_SNORM:
        case DXGI_FORMAT_BC5_TYPELESS:
        case DXGI_FORMAT_BC5_UNORM:
        case DXGI_FORMAT_BC5_SNORM:
        case DXGI_FORMAT_BC6H_TYPELESS:
        case DXGI_FORMAT_BC6H_UF16:
        case DXGI_FORMAT_BC6H_SF16:
        case DXGI_FORMAT_BC7_TYPELESS:
        case DXGI_FORMAT_BC7_UNORM:
        case DXGI_FORMAT_BC7_UNORM_SRGB:
            return D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE | D3D11_1DDI_FORMAT_SUPPORT_SHADER_GATHER;
        case DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM:
            return 0;
        case DXGI_FORMAT_NV12:
            return D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE | D3D10_DDI_FORMAT_SUPPORT_RENDERTARGET | D3D10_DDI_FORMAT_SUPPORT_BLENDABLE |
                   D3D11_1DDI_FORMAT_SUPPORT_UAV_WRITES | D3D11_1DDI_FORMAT_SUPPORT_SHADER_GATHER;
        default:
            if (Format == DXGI_FORMAT_R1_UNORM || Format > DXGI_FORMAT_BC7_UNORM_SRGB)
                return D3D10_DDI_FORMAT_SUPPORT_NOT_SUPPORTED;
            return D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE | D3D10_DDI_FORMAT_SUPPORT_RENDERTARGET | D3D10_DDI_FORMAT_SUPPORT_BLENDABLE |
                       D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET | D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_LOAD |
                       D3D11_1DDI_FORMAT_SUPPORT_VERTEX_BUFFER | D3D11_1DDI_FORMAT_SUPPORT_UAV_WRITES | D3D11_1DDI_FORMAT_SUPPORT_BUFFER |
                       D3D11_1DDI_FORMAT_SUPPORT_SHADER_GATHER;
    }
}

static void APIENTRY CheckFormat(D3D12DDI_HDEVICE Device, DXGI_FORMAT Format, UINT *Support)
{
    UNREFERENCED_PARAMETER(Device);
    *Support = FormatSupport(Format);
}

static void APIENTRY CheckMultisample(D3D12DDI_HDEVICE Device, DXGI_FORMAT Format, UINT Samples,
                                      D3D12DDI_MULTISAMPLE_QUALITY_LEVEL_FLAGS Flags, UINT *Levels)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(Format);
    UNREFERENCED_PARAMETER(Flags);
    *Levels = Samples == 1 || ((FormatSupport(Format) & D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET) && (Samples == 4 || Samples == 8));
}

static void APIENTRY GetMipPacking(D3D12DDI_HDEVICE Device, D3D12DDI_HRESOURCE Resource, UINT *Mips, UINT *Tiles)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(Resource);
    *Mips = *Tiles = 0;
}

static HRESULT APIENTRY CreateQueue(D3D12DDI_HDEVICE hDevice, const D3D12DDIARG_CREATECOMMANDQUEUE_0050 *Create,
                                    D3D12DDI_HCOMMANDQUEUE hQueue, D3D12DDI_HRTCOMMANDQUEUE Runtime)
{
    D3DDDICB_CREATECONTEXTVIRTUAL Context = {0};
    DEVICE12 *Device = hDevice.pDrvPrivate;
    QUEUE12 *Queue = hQueue.pDrvPrivate;
    HRESULT Result;

    Queue->Runtime = Runtime;
    Context.EngineAffinity = 1;
    Result = Device->Core.pfnCreateContextVirtualCb(Runtime, &Context);
    Queue->Context = Context.hContext;
    return Result;
}

static HRESULT APIENTRY CreateList(D3D12DDI_HDEVICE hDevice, const D3D12DDIARG_CREATE_COMMAND_LIST_0040 *Create, D3D12DDI_HCOMMANDLIST List,
                                   D3D12DDI_HRTCOMMANDLIST Runtime)
{
    DEVICE12 *Device = hDevice.pDrvPrivate;

    UNREFERENCED_PARAMETER(List);
    Device->Core.pfnSetCommandListDDITableCb(Runtime, ListTable);
    return S_OK;
}

static void APIENTRY DestroyQueue(D3D12DDI_HDEVICE hDevice, D3D12DDI_HCOMMANDQUEUE hQueue)
{
    DEVICE12 *Device = hDevice.pDrvPrivate;
    QUEUE12 *Queue = hQueue.pDrvPrivate;
    D3DDDICB_DESTROYCONTEXT Destroy = {Queue->Context};

    Device->Core.pfnDestroyContextCb(Queue->Runtime, &Destroy);
}

static HRESULT APIENTRY CreateDescriptors(D3D12DDI_HDEVICE Device, const D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 *Create,
                                          D3D12DDI_HDESCRIPTORHEAP Heap)
{
    DESCRIPTORS12 *Descriptors = Heap.pDrvPrivate;

    UNREFERENCED_PARAMETER(Device);
    Descriptors->Memory = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, max(Create->NumDescriptors, 1) * 32);
    return Descriptors->Memory ? S_OK : E_OUTOFMEMORY;
}

static void APIENTRY DestroyDescriptors(D3D12DDI_HDEVICE Device, D3D12DDI_HDESCRIPTORHEAP Heap)
{
    UNREFERENCED_PARAMETER(Device);
    HeapFree(GetProcessHeap(), 0, ((DESCRIPTORS12 *)Heap.pDrvPrivate)->Memory);
}

static UINT APIENTRY DescriptorSize(D3D12DDI_HDEVICE Device, D3D12DDI_DESCRIPTOR_HEAP_TYPE Type)
{
    UNREFERENCED_PARAMETER(Device);
    return 32;
}

static D3D12DDI_CPU_DESCRIPTOR_HANDLE APIENTRY CpuDescriptors(D3D12DDI_HDEVICE Device, D3D12DDI_HDESCRIPTORHEAP Heap)
{
    D3D12DDI_CPU_DESCRIPTOR_HANDLE Handle = {(SIZE_T)((DESCRIPTORS12 *)Heap.pDrvPrivate)->Memory};

    UNREFERENCED_PARAMETER(Device);
    return Handle;
}

static D3D12DDI_GPU_DESCRIPTOR_HANDLE APIENTRY GpuDescriptors(D3D12DDI_HDEVICE Device, D3D12DDI_HDESCRIPTORHEAP Heap)
{
    D3D12DDI_GPU_DESCRIPTOR_HANDLE Handle = {(UINT64)(ULONG_PTR)((DESCRIPTORS12 *)Heap.pDrvPrivate)->Memory};

    UNREFERENCED_PARAMETER(Device);
    return Handle;
}

static D3D12DDI_HEAP_AND_RESOURCE_SIZES APIENTRY CalcHeap(D3D12DDI_HDEVICE Device, const D3D12DDIARG_CREATEHEAP_0001 *Heap,
                                                          const D3D12DDIARG_CREATERESOURCE_0109 *Resource,
                                                          D3D12DDI_HPROTECTEDRESOURCESESSION_0030 Session)
{
    D3D12DDI_HEAP_AND_RESOURCE_SIZES Sizes = {Heap ? sizeof(HEAP12) : 0, Resource ? sizeof(RESOURCE12) : 0};

    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(Session);
    return Sizes;
}

static HRESULT AllocateHeap(DEVICE12 *Device, const D3D12DDIARG_CREATEHEAP_0001 *Create, HEAP12 *Heap, D3D12DDI_HRTRESOURCE Runtime,
                            const D3D12DDIARG_CREATERESOURCE_0109 *Resource)
{
    TESTGPU_ALLOCATION_DATA Data = {TESTGPU_ALLOCATION_MAGIC};
    D3D12DDI_ALLOCATION_INFO_0022 Info = {0};
    D3D12DDICB_ALLOCATE_0022 Allocate = {0};
    HRESULT Result;

    ZeroMemory(Heap, sizeof(*Heap));
    /* A committed resource leaves its size to the driver */
    Heap->Size = Create->ByteSize == ~(UINT64)0 && Resource ? AlignedSize(Resource) : Create->ByteSize;
    if (Create->CPUPageProperty != D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE || !Resource || Resource->ResourceType != D3D12DDI_RT_TEXTURE2D)
    {
        Heap->Memory = VirtualAlloc(NULL, (SIZE_T)Heap->Size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        return Heap->Memory ? S_OK : E_OUTOFMEMORY;
    }
    Data.Width = (ULONG)Resource->Width;
    Data.Height = Resource->Height;
    Data.Pitch = RowPitch(Resource);
    Data.Format = KernelFormat(Resource->Format);
    Data.Size = (ULONG)Heap->Size;
    Info.pPrivateDriverData = &Data;
    Info.PrivateDriverDataSize = sizeof(Data);
    Info.VidPnSourceId = D3DDDI_ID_UNINITIALIZED;
    if (Create->Flags & D3D12DDI_HEAP_FLAG_PRIMARY)
    {
        Data.Flags |= TESTGPU_ALLOCATION_PRIMARY;
        Info.VidPnSourceId = 0;
        Info.Flags = D3D12DDI_ALLOCATION_INFO_FLAGS_0022_PRIMARY;
    }
    Allocate.hResource = Runtime.handle;
    Allocate.NumAllocations = 1;
    Allocate.pAllocationInfo = &Info;
    Result = Device->Core.pfnAllocateCb(Device->Runtime, &Allocate);
    Heap->Allocation = Info.hAllocation;
    Heap->Runtime = Runtime.handle;
    return Result;
}

static HRESULT APIENTRY CreateHeap(D3D12DDI_HDEVICE hDevice, const D3D12DDIARG_CREATEHEAP_0001 *Create, D3D12DDI_HHEAP hHeap,
                                   D3D12DDI_HRTRESOURCE Runtime, const D3D12DDIARG_CREATERESOURCE_0109 *CreateResource,
                                   const D3D12DDI_CLEAR_VALUES *Clear, D3D12DDI_HPROTECTEDRESOURCESESSION_0030 Session,
                                   D3D12DDI_HRESOURCE hResource)
{
    RESOURCE12 *Resource = hResource.pDrvPrivate;
    HEAP12 *Heap = hHeap.pDrvPrivate;
    HRESULT Result = S_OK;

    UNREFERENCED_PARAMETER(Clear);
    UNREFERENCED_PARAMETER(Session);
    if (Create)
        Result = AllocateHeap(hDevice.pDrvPrivate, Create, Heap, Runtime, CreateResource);
    if (FAILED(Result) || !CreateResource)
        return Result;
    ZeroMemory(Resource, sizeof(*Resource));
    Resource->Heap = Create ? Heap : CreateResource->ReuseBufferGPUVA.BaseAddress.UMD.hResource.pDrvPrivate ?
                     ((RESOURCE12 *)CreateResource->ReuseBufferGPUVA.BaseAddress.UMD.hResource.pDrvPrivate)->Heap : NULL;
    Resource->Offset = CreateResource->ReuseBufferGPUVA.BaseAddress.UMD.Offset;
    Resource->Pitch = RowPitch(CreateResource);
    Resource->Height = CreateResource->Height;
    if (Resource->Heap)
        Resource->Address = (UINT64)(ULONG_PTR)Resource->Heap->Memory + Resource->Offset;
    return S_OK;
}

static void APIENTRY DestroyHeap(D3D12DDI_HDEVICE hDevice, D3D12DDI_HHEAP hHeap, D3D12DDI_HRESOURCE hResource)
{
    D3D12DDICB_DEALLOCATE_0022 Deallocate = {0};
    DEVICE12 *Device = hDevice.pDrvPrivate;
    HEAP12 *Heap = hHeap.pDrvPrivate;

    UNREFERENCED_PARAMETER(hResource);
    if (!Heap)
        return;
    if (Heap->Memory)
        VirtualFree(Heap->Memory, 0, MEM_RELEASE);
    if (!Heap->Allocation)
        return;
    Deallocate.hResource = Heap->Runtime;
    if (!Heap->Runtime)
    {
        Deallocate.NumAllocations = 1;
        Deallocate.HandleList = &Heap->Allocation;
    }
    Device->Core.pfnDeallocateCb(Device->Runtime, &Deallocate);
}

static HRESULT APIENTRY MapHeap(D3D12DDI_HDEVICE Device, D3D12DDI_HHEAP Heap, void **Memory)
{
    UNREFERENCED_PARAMETER(Device);
    *Memory = ((HEAP12 *)Heap.pDrvPrivate)->Memory;
    return *Memory ? S_OK : E_INVALIDARG;
}

static HRESULT APIENTRY MakeResident(D3D12DDI_HDEVICE Device, D3D12DDIARG_MAKERESIDENT_0001 *Args)
{
    UNREFERENCED_PARAMETER(Device);
    if (Args->pPagingFenceValue)
        *Args->pPagingFenceValue = 0;
    return S_OK;
}

static D3D12DDI_GPU_VIRTUAL_ADDRESS APIENTRY CheckAddress(D3D12DDI_HDEVICE Device, D3D12DDI_HRESOURCE Resource)
{
    UNREFERENCED_PARAMETER(Device);
    return ((RESOURCE12 *)Resource.pDrvPrivate)->Address;
}

static void APIENTRY CheckAllocation(D3D12DDI_HDEVICE Device, const D3D12DDIARG_CREATERESOURCE_0109 *Create,
                                     D3D12DDI_RESOURCE_OPTIMIZATION_FLAGS Flags, UINT32 Alignment, UINT Nodes,
                                     D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 *Info)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(Flags);
    UNREFERENCED_PARAMETER(Alignment);
    UNREFERENCED_PARAMETER(Nodes);
    ZeroMemory(Info, sizeof(*Info));
    Info->ResourceDataSize = AlignedSize(Create);
    Info->ResourceDataAlignment = HEAP_ALIGNMENT;
    Info->Layout = Create->Layout;
}

static void APIENTRY CheckSubresource(D3D12DDI_HDEVICE Device, D3D12DDI_HRESOURCE hResource, UINT Index, D3D12DDI_SUBRESOURCE_INFO *Info)
{
    const RESOURCE12 *Resource = hResource.pDrvPrivate;

    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(Index);
    ZeroMemory(Info, sizeof(*Info));
    Info->RowStride = Resource->Pitch;
    Info->DepthStride = (UINT64)Resource->Pitch * Resource->Height;
}

static UINT APIENTRY AdapterMask(D3D12DDI_HDEVICE Device)
{
    UNREFERENCED_PARAMETER(Device);
    return 1;
}

static void APIENTRY QueryNodes(D3D12DDI_HDEVICE Device, UINT Count, UINT *Map)
{
    UNREFERENCED_PARAMETER(Device);
    ZeroMemory(Map, Count * sizeof(*Map));
}

static D3DKMT_HANDLE APIENTRY AllocationHandle(D3D12DDI_HDEVICE Device, D3D10DDI_HRESOURCE Resource)
{
    const RESOURCE12 *Object = Resource.pDrvPrivate;

    UNREFERENCED_PARAMETER(Device);
    return Object->Heap ? Object->Heap->Allocation : 0;
}

static void APIENTRY Present(D3D12DDI_HCOMMANDLIST List, D3D12DDI_HCOMMANDQUEUE hQueue, const D3D12DDIARG_PRESENT_0001 *Args,
                             D3D12DDI_PRESENT_0051 *Output, D3D12DDI_PRESENT_CONTEXTS_0051 *Contexts, D3D12DDI_PRESENT_HWQUEUES_0051 *Queues)
{
    const RESOURCE12 *Source = Args->phSurfacesToPresent[0].hSurface.pDrvPrivate;
    const RESOURCE12 *Target = Args->hDstResource.pDrvPrivate;
    const QUEUE12 *Queue = hQueue.pDrvPrivate;

    UNREFERENCED_PARAMETER(List);
    UNREFERENCED_PARAMETER(Queues);
    Output->BroadcastSrcAllocation[0] = Source->Heap ? Source->Heap->Allocation : 0;
    Output->BroadcastDstAllocation[0] = Target && Target->Heap ? Target->Heap->Allocation : 0;
    Output->AddedGpuWork = FALSE;
    Output->BackBufferMultiplicity = 1;
    Output->SyncIntervalOverrideValid = FALSE;
    Contexts->hContext = Queue->Context;
    Contexts->BroadcastContextCount = 0;
}

static void FillWithIgnore(void *Table, SIZE_T Size)
{
    SIZE_T Index;

    for (Index = 0; Index < Size / sizeof(void *); Index++)
        ((void **)Table)[Index] = (void *)Ignore;
}

static void FillDevice(D3D12DDI_DEVICE_FUNCS_CORE_0109 *Functions)
{
    void **Sizes[] =
    {
        (void **)&Functions->pfnCalcPrivateElementLayoutSize, (void **)&Functions->pfnCalcPrivateBlendStateSize,
        (void **)&Functions->pfnCalcPrivateDepthStencilStateSize, (void **)&Functions->pfnCalcPrivateRasterizerStateSize,
        (void **)&Functions->pfnCalcPrivateShaderSize, (void **)&Functions->pfnCalcPrivateGeometryShaderWithStreamOutput,
        (void **)&Functions->pfnCalcPrivateTessellationShaderSize, (void **)&Functions->pfnCalcPrivateCommandQueueSize,
        (void **)&Functions->pfnCalcPrivateCommandPoolSize, (void **)&Functions->pfnCalcPrivatePipelineStateSize,
        (void **)&Functions->pfnCalcPrivateCommandListSize, (void **)&Functions->pfnCalcPrivateFenceSize,
        (void **)&Functions->pfnCalcPrivateDescriptorHeapSize, (void **)&Functions->pfnCalcPrivateRootSignatureSize,
        (void **)&Functions->pfnCalcPrivateQueryHeapSize, (void **)&Functions->pfnCalcPrivateCommandSignatureSize,
        (void **)&Functions->pfnCalcPrivatePipelineLibrarySize, (void **)&Functions->pfnCalcPrivateCommandRecorderSize,
        (void **)&Functions->pfnCalcPrivateSchedulingGroupSize, (void **)&Functions->pfnCalcPrivateMetaCommandSize,
        (void **)&Functions->pfnCalcPrivateStateObjectSize, (void **)&Functions->pfnCalcPrivateAddToStateObjectSize,
        (void **)&Functions->pfnCalcPrivateMeshShaderSize,
    };
    UINT Index;

    C_ASSERT(sizeof(QUEUE12) <= 64);
    C_ASSERT(sizeof(DESCRIPTORS12) <= 64);
    for (Index = 0; Index < ARRAYSIZE(Sizes); Index++)
        *Sizes[Index] = (void *)SmallObject;
    Functions->pfnCheckFormatSupport = CheckFormat;
    Functions->pfnCheckMultisampleQualityLevels = CheckMultisample;
    Functions->pfnGetMipPacking = GetMipPacking;
    Functions->pfnCreateCommandQueue = CreateQueue;
    Functions->pfnDestroyCommandQueue = DestroyQueue;
    Functions->pfnCreateCommandList = CreateList;
    Functions->pfnCreateDescriptorHeap = CreateDescriptors;
    Functions->pfnDestroyDescriptorHeap = DestroyDescriptors;
    Functions->pfnGetDescriptorSizeInBytes = DescriptorSize;
    Functions->pfnGetCPUDescriptorHandleForHeapStart = CpuDescriptors;
    Functions->pfnGetGPUDescriptorHandleForHeapStart = GpuDescriptors;
    Functions->pfnMapHeap = MapHeap;
    Functions->pfnCalcPrivateHeapAndResourceSizes = CalcHeap;
    Functions->pfnCreateHeapAndResource = CreateHeap;
    Functions->pfnDestroyHeapAndResource = DestroyHeap;
    Functions->pfnMakeResident = MakeResident;
    Functions->pfnCheckResourceVirtualAddress = CheckAddress;
    Functions->pfnCheckResourceAllocationInfo = CheckAllocation;
    Functions->pfnCheckSubresourceInfo = CheckSubresource;
    Functions->pfnGetImplicitPhysicalAdapterMask = AdapterMask;
    Functions->pfnQueryNodeMap = QueryNodes;
    Functions->pfnCheckResourceAllocationHandle = AllocationHandle;
}

static HRESULT APIENTRY GetExtendedFeatures(D3D12DDI_HDEVICE Device, UINT32 *Count, D3D12DDI_FEATURE_0020 *Features)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(Features);
    *Count = 0;
    return S_OK;
}

static HRESULT APIENTRY GetExtendedVersions(D3D12DDI_HDEVICE Device, D3D12DDI_FEATURE_0020 Feature, UINT32 *Count, UINT32 *Versions)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(Versions);
    *Count = 0;
    return S_OK;
}

static HRESULT APIENTRY FillTable(D3D12DDI_HADAPTER Adapter, D3D12DDI_TABLE_TYPE Type, void *Table, SIZE_T Size, UINT Index,
                                  D3D12DDI_HRTTABLE Runtime)
{
    D3D12DDI_DEVICE_FUNCS_CORE_0109 Device;
    D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 List;

    UNREFERENCED_PARAMETER(Adapter);
    if (Type == D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D && Index == 0)
        ListTable = Runtime;
    FillWithIgnore(Table, Size);
    if (Type == D3D12DDI_TABLE_TYPE_DEVICE_CORE)
    {
        FillWithIgnore(&Device, sizeof(Device));
        FillDevice(&Device);
        CopyMemory(Table, &Device, min(Size, sizeof(Device)));
    }
    if (Type == D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D)
    {
        FillWithIgnore(&List, sizeof(List));
        List.pfnPresent = Present;
        CopyMemory(Table, &List, min(Size, sizeof(List)));
    }
    if (Type == D3D12DDI_TABLE_TYPE_0020_EXTENDED_FEATURES)
    {
        D3D12DDI_EXTENDED_FEATURES_FUNCS_0096 *Features = Table;

        /* The list of features takes no highest number before the table of build 0096 */
        *(void **)&Features->pfnGetSupportedExtendedFeatures = (void *)GetExtendedFeatures;
        Features->pfnGetSupportedExtendedFeatureVersions = GetExtendedVersions;
    }
    return S_OK;
}

static HRESULT APIENTRY CloseAdapter(D3D12DDI_HADAPTER Adapter)
{
    HeapFree(GetProcessHeap(), 0, Adapter.pDrvPrivate);
    return S_OK;
}

static HRESULT APIENTRY GetOptionalTables(D3D12DDI_HADAPTER Adapter, UINT32 *Count, D3D12DDI_TABLE_REQUEST *Requests)
{
    UNREFERENCED_PARAMETER(Adapter);
    UNREFERENCED_PARAMETER(Requests);
    *Count = 0;
    return S_OK;
}

HRESULT APIENTRY OpenAdapter12(D3D12DDIARG_OPENADAPTER *Args)
{
    D3D12DDI_ADAPTERFUNCS_0109 *Functions = (D3D12DDI_ADAPTERFUNCS_0109 *)Args->pAdapterFuncs;
    ULONG Options = 0;
    D3DDDICB_QUERYADAPTERINFO Query = {&Options, sizeof(Options)};
    HRESULT Result = Args->pAdapterCallbacks->pfnQueryAdapterInfoCb(Args->hRTAdapter.handle, &Query);

    if (FAILED(Result))
        return Result;
    if (!(Options & TESTGPU_OPTION_D3D12))
        return E_FAIL;
    Args->hAdapter.pDrvPrivate = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(ULONG));
    if (!Args->hAdapter.pDrvPrivate)
        return E_OUTOFMEMORY;
    Functions->pfnCalcPrivateDeviceSize = CalcDevice;
    Functions->pfnCreateDevice = CreateDevice;
    Functions->pfnCloseAdapter = CloseAdapter;
    Functions->pfnGetSupportedVersions = GetSupportedVersions;
    Functions->pfnGetCaps = GetCaps;
    Functions->pfnGetOptionalDDITables = GetOptionalTables;
    Functions->pfnFillDDITable = FillTable;
    Functions->pfnDestroyDevice = (PFND3D12DDI_DESTROYDEVICE)Ignore;
    return S_OK;
}
