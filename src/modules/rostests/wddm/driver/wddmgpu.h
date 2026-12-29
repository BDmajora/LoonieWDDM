/*
 * PROJECT:     LiberNT WDDM tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Private header of the test GPU's miniport
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#ifndef _WDDMGPU_H_
#define _WDDMGPU_H_

#include <ntifs.h>
#include <windef.h>
#include <initguid.h>
#include <dispmprt.h>
#include <d3dkmthk.h>
#include "../testgpu_driver.h"

#define WDDMGPU_TAG         'GtdW'
#define WDDMGPU_TRACE_SIZE  TESTGPU_TRACE_SIZE
#define WDDMGPU_DMA_SIZE    0x10000

C_ASSERT((WDDMGPU_TRACE_SIZE & (WDDMGPU_TRACE_SIZE - 1)) == 0);

#define WDDMGPU_HW_PACKETS  64

typedef struct _WDDMGPU_HW_PACKET
{
    PVOID Queue;
    ULONG64 Value;
    ULONG Flags;
    ULONG Length;
    ULONG64 Address;
    ULONG64 Root;
} WDDMGPU_HW_PACKET;

typedef struct _WDDMGPU_ENGINE
{
    ULONG Completed;
    ULONG Preempted;
    ULONG Submitted;
    ULONG HwSubmitted;
    ULONG HwCompleted;
    WDDMGPU_HW_PACKET HwPackets[WDDMGPU_HW_PACKETS];
} WDDMGPU_ENGINE, *PWDDMGPU_ENGINE;

typedef struct _WDDMGPU_HEAD
{
    ULONG Width;
    ULONG Height;
    ULONG Pitch;
    ULONG Source;
    D3DKMDT_VIDPN_PRESENT_PATH_ROTATION Rotation;
    BOOLEAN Lit;
} WDDMGPU_HEAD, *PWDDMGPU_HEAD;

typedef struct _WDDMGPU_FLIP
{
    ULONG64 Target;
    BOOLEAN Immediate;
    ULONG PlaneCount;
    struct
    {
        ULONG Layer;
        ULONG64 PresentId;
        BOOLEAN Enabled;
        ULONG64 Address;
        ULONG Pitch;
        ULONG Pixel;
        POINT Source;
        RECT Shown;
    } Planes[TESTGPU_PLANES];
} WDDMGPU_FLIP, *PWDDMGPU_FLIP;

typedef struct _WDDMGPU_FLIP_LOG
{
    DXGK_FLIPQUEUE_LOG_ENTRY *Entries;
    ULONG Size;
    ULONG Next;
    ULONG64 Shown;
    ULONG64 InterruptTarget;
} WDDMGPU_FLIP_LOG;

/* The head has room for one flip, Armed, which its next vertical blank shows */
typedef struct _WDDMGPU_FLIP_QUEUE
{
    WDDMGPU_FLIP Waiting[TESTGPU_FLIPS];
    WDDMGPU_FLIP Armed;
    ULONG Count;
    BOOLEAN IsArmed;
    BOOLEAN Reported;
    LONG64 LastBlank;
    WDDMGPU_FLIP_LOG Logs[TESTGPU_PLANES];
} WDDMGPU_FLIP_QUEUE, *PWDDMGPU_FLIP_QUEUE;

typedef struct _WDDMGPU_DEVICE
{
    PDEVICE_OBJECT PhysicalDevice;
    DXGKRNL_INTERFACE Dxgk;
    PUCHAR Registers;
    PHYSICAL_ADDRESS RegisterAddress;
    PHYSICAL_ADDRESS VramAddress;
    PVOID UserRegisters;
    PVOID UserTrace;
    PMDL TraceMdl;
    volatile LONG InterruptEnable;
    volatile LONG HotplugPending;
    volatile LONG Allocations;
    PIO_WORKITEM HotplugWork;
    KEVENT HotplugIdle;
    WDDMGPU_ENGINE Engines[TESTGPU_ENGINES];
    WDDMGPU_HEAD Heads[TESTGPU_HEADS];
    ULONG DescriptorLength[TESTGPU_HEADS];
    ULONG RecommendedRate[TESTGPU_HEADS];
    UCHAR Descriptor[TESTGPU_HEADS][TESTGPU_DESCRIPTOR_SIZE];
    BOOLEAN HwScheduling;
    BOOLEAN HwFlips;
    BOOLEAN NativeFences;
    KSPIN_LOCK FlipLock;
    WDDMGPU_FLIP_QUEUE FlipQueues[TESTGPU_HEADS];
    KSPIN_LOCK HwLock;
    KSPIN_LOCK ChangeLock;
    ULONGLONG LastChange;
    struct
    {
        ULONGLONG Id;
        BOOLEAN Pending;
        DXGK_CONNECTION_STATUS Status;
    } Changes[TESTGPU_HEADS * 2];
} WDDMGPU_DEVICE, *PWDDMGPU_DEVICE;

typedef struct _WDDMGPU_ALLOCATION
{
    TESTGPU_ALLOCATION_DATA Data;
    D3DKMT_HANDLE Handle;
} WDDMGPU_ALLOCATION, *PWDDMGPU_ALLOCATION;

typedef struct _WDDMGPU_CONTEXT
{
    PWDDMGPU_DEVICE Device;
    ULONG Node;
    BOOLEAN Virtual;
    HANDLE System;
    ULONG64 Root;
} WDDMGPU_CONTEXT, *PWDDMGPU_CONTEXT;

typedef struct _WDDMGPU_HW_QUEUE
{
    PWDDMGPU_CONTEXT Context;
    HANDLE System;
} WDDMGPU_HW_QUEUE, *PWDDMGPU_HW_QUEUE;

typedef struct _WDDMGPU_FENCE
{
    HANDLE System;
} WDDMGPU_FENCE, *PWDDMGPU_FENCE;

extern ULONG InterfaceVersion;
extern ULONG DriverVersion;
extern ULONG DriverOptions;
extern ULONG LinkCapabilities;
extern ULONG FeatureState;

/* trace.c */
PTESTGPU_TRACE_RECORD TraceCall(TESTGPU_DDI Ddi, ULONG64 A0, ULONG64 A1, ULONG64 A2, ULONG64 A3, ULONG64 A4, ULONG64 A5,
                                ULONG64 A6);
NTSTATUS TraceDone(PTESTGPU_TRACE_RECORD Record, NTSTATUS Status);
VOID TraceAttach(PUCHAR Registers);
NTSTATUS TraceCreate(VOID);
VOID TraceDelete(VOID);
PMDL TraceDescribe(VOID);
VOID TraceRead(PTESTGPU_ESCAPE Escape, ULONG Capacity);

#define A(Value) ((ULONG64)(ULONG_PTR)(Value))
#define TRACE0(Ddi) TraceCall(TestGpu##Ddi, 0, 0, 0, 0, 0, 0, 0)
#define TRACE1(Ddi, A0) TraceCall(TestGpu##Ddi, A(A0), 0, 0, 0, 0, 0, 0)
#define TRACE2(Ddi, A0, A1) TraceCall(TestGpu##Ddi, A(A0), A(A1), 0, 0, 0, 0, 0)
#define TRACE3(Ddi, A0, A1, A2) TraceCall(TestGpu##Ddi, A(A0), A(A1), A(A2), 0, 0, 0, 0)
#define TRACE4(Ddi, A0, A1, A2, A3) TraceCall(TestGpu##Ddi, A(A0), A(A1), A(A2), A(A3), 0, 0, 0)
#define TRACE5(Ddi, A0, A1, A2, A3, A4) TraceCall(TestGpu##Ddi, A(A0), A(A1), A(A2), A(A3), A(A4), 0, 0)
#define TRACE6(Ddi, A0, A1, A2, A3, A4, A5) TraceCall(TestGpu##Ddi, A(A0), A(A1), A(A2), A(A3), A(A4), A(A5), 0)
#define TRACE7(Ddi, A0, A1, A2, A3, A4, A5, A6) TraceCall(TestGpu##Ddi, A(A0), A(A1), A(A2), A(A3), A(A4), A(A5), A(A6))

/* device.c */
FORCEINLINE ULONG GpuRead(PWDDMGPU_DEVICE Device, ULONG Register)
{
    return READ_REGISTER_ULONG((PULONG)(Device->Registers + Register));
}

FORCEINLINE VOID GpuWrite(PWDDMGPU_DEVICE Device, ULONG Register, ULONG Value)
{
    WRITE_REGISTER_ULONG((PULONG)(Device->Registers + Register), Value);
}

VOID GpuEnableInterrupts(PWDDMGPU_DEVICE Device, ULONG Set, ULONG Clear);

DXGKDDI_ADD_DEVICE GpuAddDevice;
DXGKDDI_START_DEVICE GpuStartDevice;
DXGKDDI_STOP_DEVICE GpuStopDevice;
DXGKDDI_REMOVE_DEVICE GpuRemoveDevice;
DXGKDDI_DISPATCH_IO_REQUEST GpuDispatchIoRequest;
DXGKDDI_INTERRUPT_ROUTINE GpuInterrupt;
DXGKDDI_DPC_ROUTINE GpuDpc;
DXGKDDI_QUERY_CHILD_RELATIONS GpuQueryChildRelations;
DXGKDDI_QUERY_CHILD_STATUS GpuQueryChildStatus;
DXGKDDI_QUERY_DEVICE_DESCRIPTOR GpuQueryDeviceDescriptor;
DXGKDDI_SET_POWER_STATE GpuSetPowerState;
DXGKDDI_RESET_DEVICE GpuResetDevice;
DXGKDDI_NOTIFY_ACPI_EVENT GpuNotifyAcpiEvent;
DXGKDDI_UNLOAD GpuUnload;
DXGKDDI_QUERYADAPTERINFO GpuQueryAdapterInfo;
DXGKDDI_GETNODEMETADATA GpuGetNodeMetadata;
DXGKDDI_ESCAPE GpuEscape;
DXGKDDI_CONTROLINTERRUPT GpuControlInterrupt;
DXGKDDI_CONTROLINTERRUPT2 GpuControlInterrupt2;
DXGKDDI_CONTROLINTERRUPT3 GpuControlInterrupt3;
DXGKDDI_UPDATEMONITORLINKINFO GpuUpdateMonitorLinkInfo;
DXGKDDI_DISPLAYDETECTCONTROL GpuDisplayDetectControl;
DXGKDDI_QUERYCONNECTIONCHANGE GpuQueryConnectionChange;
/* Each head has a change of its monitor, and one of its link behind those of all monitors */
VOID GpuQueueChange(PWDDMGPU_DEVICE Device, ULONG Entry, DXGK_CONNECTION_STATUS Status);
VOID GpuDescribeChange(PWDDMGPU_DEVICE Device, ULONG Entry, DXGK_CONNECTION_CHANGE *Change);

/* render.c */
DXGKDDI_CREATEDEVICE GpuCreateDevice;
DXGKDDI_DESTROYDEVICE GpuDestroyDevice;
DXGKDDI_CREATECONTEXT GpuCreateContext;
DXGKDDI_DESTROYCONTEXT GpuDestroyContext;
ULONG BytesPerPixel(D3DDDIFORMAT Format);
DXGKDDI_CREATEALLOCATION GpuCreateAllocation;
DXGKDDI_DESTROYALLOCATION GpuDestroyAllocation;
DXGKDDI_DESCRIBEALLOCATION GpuDescribeAllocation;
DXGKDDI_GETSTANDARDALLOCATIONDRIVERDATA GpuGetStandardAllocation;
DXGKDDI_OPENALLOCATIONINFO GpuOpenAllocation;
DXGKDDI_CLOSEALLOCATION GpuCloseAllocation;
DXGKDDI_RENDER GpuRender;
DXGKDDI_PRESENT GpuPresent;
DXGKDDI_PATCH GpuPatch;
DXGKDDI_SUBMITCOMMAND GpuSubmitCommand;
DXGKDDI_PREEMPTCOMMAND GpuPreemptCommand;
DXGKDDI_CANCELCOMMAND GpuCancelCommand;
DXGKDDI_BUILDPAGINGBUFFER GpuBuildPagingBuffer;
DXGKDDI_QUERYCURRENTFENCE GpuQueryCurrentFence;
DXGKDDI_RESETFROMTIMEOUT GpuResetFromTimeout;
DXGKDDI_RESTARTFROMTIMEOUT GpuRestartFromTimeout;
DXGKDDI_QUERYENGINESTATUS GpuQueryEngineStatus;
DXGKDDI_RESETENGINE GpuResetEngine;
DXGKDDI_QUERYDEPENDENTENGINEGROUP GpuQueryDependentEngineGroup;
DXGKDDI_COLLECTDBGINFO GpuCollectDbgInfo;

/* mmu.c */
VOID GpuQueryMmuCaps(DXGK_GPUMMUCAPS *Caps);
NTSTATUS GpuQueryPageTableLevel(ULONG Level, DXGK_PAGE_TABLE_LEVEL_DESC *Description);
ULONG64 GpuPhysicalAddress(ULONG SegmentId, ULONG64 Address);
BOOLEAN GpuUpdatePageTable(PDXGKARG_BUILDPAGINGBUFFER Paging, PTESTGPU_COMMAND *Command, ULONG Room);
VOID GpuSubmit(PWDDMGPU_DEVICE Device, ULONG Node, ULONG64 Address, ULONG64 Root, ULONG Length, ULONG Fence);
DXGKDDI_CREATEPROCESS GpuCreateProcess;
DXGKDDI_DESTROYPROCESS GpuDestroyProcess;
DXGKDDI_GETROOTPAGETABLESIZE GpuGetRootPageTableSize;
DXGKDDI_SETROOTPAGETABLE GpuSetRootPageTable;
DXGKDDI_SUBMITCOMMANDVIRTUAL GpuSubmitCommandVirtual;

/* hwqueue.c */
VOID GpuOfferFeature(PWDDMGPU_DEVICE Device, DXGK_FEATURE_ID Feature);
VOID GpuAskForFeatures(PWDDMGPU_DEVICE Device);
DXGKDDI_QUERY_INTERFACE GpuQueryInterface;
VOID GpuResetHwQueues(PWDDMGPU_DEVICE Device);
BOOLEAN GpuNotifyHwPageFault(PWDDMGPU_DEVICE Device, ULONG Node, ULONG Fence);
NTSTATUS GpuBuildPresent(PWDDMGPU_CONTEXT Context, DXGKARG_PRESENT *pPresent, PTESTGPU_TRACE_RECORD Record);
VOID GpuCompleteHwPackets(PWDDMGPU_DEVICE Device, ULONG Node, ULONG Fence);
DXGKDDI_CREATEHWCONTEXT GpuCreateHwContext;
DXGKDDI_DESTROYHWCONTEXT GpuDestroyHwContext;
DXGKDDI_CREATEHWQUEUE GpuCreateHwQueue;
DXGKDDI_DESTROYHWQUEUE GpuDestroyHwQueue;
DXGKDDI_SUBMITCOMMANDTOHWQUEUE GpuSubmitCommandToHwQueue;
DXGKDDI_SWITCHTOHWCONTEXTLIST GpuSwitchToHwContextList;
DXGKDDI_UPDATEHWCONTEXTSTATE GpuUpdateHwContextState;
DXGKDDI_RESETHWENGINE GpuResetHwEngine;
DXGKDDI_RESUMEHWENGINE GpuResumeHwEngine;
DXGKDDI_SETSCHEDULINGLOGBUFFER GpuSetSchedulingLogBuffer;
DXGKDDI_SETUPPRIORITYBANDS GpuSetupPriorityBands;
DXGKDDI_NOTIFYFOCUSPRESENT GpuNotifyFocusPresent;
DXGKDDI_SETCONTEXTSCHEDULINGPROPERTIES GpuSetContextSchedulingProperties;
DXGKDDI_SUSPENDCONTEXT GpuSuspendContext;
DXGKDDI_RESUMECONTEXT GpuResumeContext;
DXGKDDI_PRESENTTOHWQUEUE GpuPresentToHwQueue;
DXGKDDI_SIGNALMONITOREDFENCE GpuSignalMonitoredFence;

/* fence.c */
VOID GpuQueryFenceInterface(PWDDMGPU_DEVICE Device, DXGK_FEATURE_INTERFACE *Interface);
NTSTATUS GpuQueryFenceCaps(PVOID Output, ULONG Size);
DXGKDDI_CREATENATIVEFENCE GpuCreateNativeFence;
DXGKDDI_DESTROYNATIVEFENCE GpuDestroyNativeFence;
DXGKDDI_OPENNATIVEFENCE GpuOpenNativeFence;
DXGKDDI_CLOSENATIVEFENCE GpuCloseNativeFence;
DXGKDDI_UPDATEMONITOREDVALUES GpuUpdateMonitoredValues;
DXGKDDI_UPDATECURRENTVALUESFROMCPU GpuUpdateCurrentValues;
DXGKDDI_SETNATIVEFENCELOGBUFFER GpuSetNativeFenceLogBuffer;
DXGKDDI_UPDATENATIVEFENCELOGS GpuUpdateNativeFenceLogs;

/* flipqueue.c */
VOID GpuResetFlipQueues(PWDDMGPU_DEVICE Device);
VOID GpuReportFlips(PWDDMGPU_DEVICE Device, ULONG Heads, BOOLEAN Enable);
NTSTATUS GpuQueueFlip(PWDDMGPU_DEVICE Device, DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 *Flip);
VOID GpuAdvanceFlips(PWDDMGPU_DEVICE Device, ULONG Head);
DXGKDDI_SETFLIPQUEUELOGBUFFER GpuSetFlipQueueLogBuffer;
DXGKDDI_UPDATEFLIPQUEUELOG GpuUpdateFlipQueueLog;
DXGKDDI_CANCELFLIPS GpuCancelFlips;
DXGKDDI_SETINTERRUPTTARGETPRESENTID GpuSetInterruptTargetPresentId;

/* display.c */
VOID GpuStagePlane(PWDDMGPU_DEVICE Device, ULONG Head, ULONG Plane, ULONG64 Address, ULONG64 PresentId, ULONG Pitch, ULONG Pixel,
                   POINT Source, const RECT *Target);
VOID GpuNotifyVSync(PWDDMGPU_DEVICE Device, ULONG Head);
DXGKDDI_ISSUPPORTEDVIDPN GpuIsSupportedVidPn;
DXGKDDI_RECOMMENDFUNCTIONALVIDPN GpuRecommendFunctionalVidPn;
DXGKDDI_ENUMVIDPNCOFUNCMODALITY GpuEnumVidPnCofuncModality;
DXGKDDI_COMMITVIDPN GpuCommitVidPn;
DXGKDDI_UPDATEACTIVEVIDPNPRESENTPATH GpuUpdateActiveVidPnPresentPath;
DXGKDDI_RECOMMENDMONITORMODES GpuRecommendMonitorModes;
DXGKDDI_RECOMMENDVIDPNTOPOLOGY GpuRecommendVidPnTopology;
DXGKDDI_QUERYVIDPNHWCAPABILITY GpuQueryVidPnHWCapability;
DXGKDDI_SETVIDPNSOURCEVISIBILITY GpuSetVidPnSourceVisibility;
DXGKDDI_SETVIDPNSOURCEADDRESS GpuSetVidPnSourceAddress;
DXGKDDI_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY GpuSetVidPnSourceAddressMpo;
DXGKDDI_CHECKMULTIPLANEOVERLAYSUPPORT GpuCheckMpoSupport;
DXGKDDI_SETTIMINGSFROMVIDPN GpuSetTimings;
DXGKDDI_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 GpuSetVidPnSourceAddressMpo3;
DXGKDDI_CHECKMULTIPLANEOVERLAYSUPPORT3 GpuCheckMpoSupport3;
DXGKDDI_POSTMULTIPLANEOVERLAYPRESENT GpuPostMpoPresent;
DXGKDDI_VALIDATEUPDATEALLOCATIONPROPERTY GpuValidateAllocationProperty;
DXGKDDI_GETMULTIPLANEOVERLAYCAPS GpuGetMpoCaps;
DXGKDDI_GETPOSTCOMPOSITIONCAPS GpuGetPostCompositionCaps;
DXGKDDI_SETTARGETGAMMA GpuSetTargetGamma;
DXGKDDI_SETTARGETCONTENTTYPE GpuSetTargetContentType;
DXGKDDI_SETTARGETANALOGCOPYPROTECTION GpuSetTargetCopyProtection;
DXGKDDI_SETTARGETADJUSTEDCOLORIMETRY GpuSetTargetColorimetry;
DXGKDDI_CONTROLMODEBEHAVIOR GpuControlModeBehavior;
DXGKDDI_GETSCANLINE GpuGetScanLine;
DXGKDDI_SETPOINTERPOSITION GpuSetPointerPosition;
DXGKDDI_SETPOINTERSHAPE GpuSetPointerShape;
DXGKDDI_SETPALETTE GpuSetPalette;

#endif /* _WDDMGPU_H_ */
