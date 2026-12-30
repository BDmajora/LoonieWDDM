/*
 * PROJECT:     LiberNT WDDM tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Registers and commands of the emulated GPU, shared by the device, its driver and the tests
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#ifndef _TESTGPU_H_
#define _TESTGPU_H_

#define TESTGPU_VENDOR_ID           0x1234
#define TESTGPU_DEVICE_ID           0x4C57
#define TESTGPU_ID                  0x5047544C
#define TESTGPU_VERSION             1

#define TESTGPU_REGISTER_BAR        0
#define TESTGPU_REGISTER_SIZE       0x10000
#define TESTGPU_VRAM_BAR            2
#define TESTGPU_VRAM_SIZE           0x08000000

#define TESTGPU_HEADS               2
#define TESTGPU_PLANES              4
#define TESTGPU_ENGINES             3
#define TESTGPU_ENGINE_QUEUE        16
#define TESTGPU_ALWAYS              0xFFFFFFFF

#define TESTGPU_REG_ID              0x0000
#define TESTGPU_REG_VERSION         0x0004
#define TESTGPU_REG_SCRATCH         0x0008
#define TESTGPU_REG_RESET           0x000C
#define TESTGPU_REG_VRAM_SIZE       0x0010
#define TESTGPU_REG_HEADS           0x0014
#define TESTGPU_REG_ENGINES         0x0018
#define TESTGPU_REG_PLANES          0x001C
#define TESTGPU_REG_IRQ_STATUS      0x0020
#define TESTGPU_REG_IRQ_ENABLE      0x0024
#define TESTGPU_REG_IRQ_RAISE       0x0028
#define TESTGPU_REG_SEQUENCE        0x0030
#define TESTGPU_REG_MARK            0x0034
#define TESTGPU_REG_LOG             0x0038
#define TESTGPU_REG_LOG_ARGUMENT    0x003C
#define TESTGPU_REG_LOG_STATUS      0x0040
/* What the driver still held and which heads were still lit when it was stopped last; a reset keeps both */
#define TESTGPU_REG_STOP_LEFT       0x0044
#define TESTGPU_REG_STOP_HEADS      0x0048
/* Megabytes of memory on the card, and of the window to them that the driver was given at its last start */
#define TESTGPU_REG_BOARD_MEMORY    0x004C
#define TESTGPU_REG_WINDOW          0x0050

/* MSI-X messages the card has or 0, those that the system connected (one bit each), and those that the driver could
   synchronize with. With them, engine n reports with message 1 + n, and everything else comes with message 0 */
#define TESTGPU_REG_MESSAGES        0x0054
#define TESTGPU_REG_CONNECTED       0x0058
#define TESTGPU_REG_SYNCHRONIZED    0x005C
/* The aperture maps page numbers of system memory, 0 for none; writing a page goes on to the next index */
#define TESTGPU_REG_APERTURE_INDEX  0x0060
#define TESTGPU_REG_APERTURE_PAGE   0x0064
#define TESTGPU_APERTURE_SIZE       0x10000000ull
#define TESTGPU_MESSAGES            (1 + TESTGPU_ENGINES)
#define TESTGPU_MESSAGE_ENGINE(Engine) (TESTGPU_IRQ_ENGINE(Engine) | TESTGPU_IRQ_FAULT(Engine))
#define TESTGPU_MESSAGE_BITS(Message) \
    ((Message) == 0 ? 0x0000FFFFu : TESTGPU_MESSAGE_ENGINE((Message) - 1))
#define TESTGPU_MESSAGE_TABLE       0x8000
#define TESTGPU_MESSAGE_PENDING     0x9000

#define TESTGPU_LOG(Call, Irql)     (((Irql) << 16) | (Call))

#define TESTGPU_IRQ_VBLANK(Head)    (1u << (Head))
#define TESTGPU_IRQ_HOTPLUG(Head)   (1u << (8 + (Head)))
#define TESTGPU_IRQ_ENGINE(Engine)  (1u << (16 + (Engine)))
#define TESTGPU_IRQ_FAULT(Engine)   (1u << (24 + (Engine)))

#define TESTGPU_HEAD_BASE           0x1000
#define TESTGPU_HEAD_STRIDE         0x0400
#define TESTGPU_HEAD(Head, Reg)     (TESTGPU_HEAD_BASE + (Head) * TESTGPU_HEAD_STRIDE + (Reg))

#define TESTGPU_HEAD_CONTROL        0x0000
#define TESTGPU_HEAD_WIDTH          0x0004
#define TESTGPU_HEAD_HEIGHT         0x0008
#define TESTGPU_HEAD_REFRESH        0x000C
#define TESTGPU_HEAD_MODE_COMMIT    0x0010
#define TESTGPU_HEAD_VBLANKS        0x0014
#define TESTGPU_HEAD_SCANLINE       0x0018
#define TESTGPU_HEAD_STATUS         0x001C
#define TESTGPU_HEAD_STEP           0x0020
#define TESTGPU_HEAD_CRC            0x0024
#define TESTGPU_HEAD_CONNECTED      0x0028
#define TESTGPU_HEAD_FLIP           0x0030
#define TESTGPU_HEAD_ARMED          0x0034
#define TESTGPU_HEAD_LATCHED        0x0038
#define TESTGPU_HEAD_OVERTAKEN      0x003C
#define TESTGPU_HEAD_DISCARDED      0x0040
#define TESTGPU_HEAD_DROP_VSYNC     0x0050
#define TESTGPU_HEAD_DROP_IMMEDIATE 0x0054
#define TESTGPU_HEAD_DELAY          0x0058
#define TESTGPU_HEAD_LOSE_VBLANKS   0x005C
/* So many flips on a stepped head bring the vertical blank that shows them along, one refresh later */
#define TESTGPU_HEAD_AUTO_STEP      0x0060
/* Write a value of LATCHED, one of the last TESTGPU_LATCH_HISTORY, then read the VBLANKS at which that flip was shown */
#define TESTGPU_HEAD_LATCH_BLANK    0x0064

/* The pixel in the middle of the scanned base plane; HIGH is 0 with 4 bytes per pixel */
#define TESTGPU_HEAD_PIXEL_LOW      0x0068
#define TESTGPU_HEAD_PIXEL_HIGH     0x006C

#define TESTGPU_LATCH_HISTORY       64

#define TESTGPU_CONTROL_ENABLE      0x00000001
#define TESTGPU_CONTROL_VISIBLE     0x00000002
#define TESTGPU_CONTROL_MANUAL      0x00000004

#define TESTGPU_STATUS_IN_VBLANK    0x00000001
#define TESTGPU_STATUS_FLIP_ARMED   0x00000002

#define TESTGPU_FLIP_IMMEDIATE      0x00000001

#define TESTGPU_PLANE_BASE          0x0100
#define TESTGPU_PLANE_STRIDE        0x0040
#define TESTGPU_PLANE(Head, Plane, Reg) \
    TESTGPU_HEAD(Head, TESTGPU_PLANE_BASE + (Plane) * TESTGPU_PLANE_STRIDE + (Reg))

#define TESTGPU_PLANE_ENABLE        0x0000
#define TESTGPU_PLANE_ADDRESS       0x0004
#define TESTGPU_PLANE_PITCH         0x0008
#define TESTGPU_PLANE_SOURCE        0x000C
#define TESTGPU_PLANE_POSITION      0x0010
#define TESTGPU_PLANE_SIZE          0x0014
#define TESTGPU_PLANE_PRESENT_LOW   0x0018
#define TESTGPU_PLANE_PRESENT_HIGH  0x001C
#define TESTGPU_PLANE_SCANNED       0x0020
#define TESTGPU_PLANE_SCANNED_LOW   0x0024
#define TESTGPU_PLANE_SCANNED_HIGH  0x0028
#define TESTGPU_PLANE_SHOWN         0x002C
/* Bytes per pixel: 8, or 4 for any other value */
#define TESTGPU_PLANE_PIXEL         0x0030

#define TESTGPU_POINT(X, Y)         (((Y) << 16) | (X))

#define TESTGPU_ENGINE_BASE         0x3000
#define TESTGPU_ENGINE_STRIDE       0x0100
#define TESTGPU_ENGINE(Engine, Reg) (TESTGPU_ENGINE_BASE + (Engine) * TESTGPU_ENGINE_STRIDE + (Reg))

#define TESTGPU_ENGINE_ADDRESS_LOW  0x0000
#define TESTGPU_ENGINE_ADDRESS_HIGH 0x0004
#define TESTGPU_ENGINE_LENGTH       0x0008
#define TESTGPU_ENGINE_FENCE        0x000C
#define TESTGPU_ENGINE_SUBMIT       0x0010
#define TESTGPU_ENGINE_QUEUED       0x0014
#define TESTGPU_ENGINE_COMPLETED    0x0018
#define TESTGPU_ENGINE_PREEMPT      0x001C
#define TESTGPU_ENGINE_PREEMPTED    0x0020
#define TESTGPU_ENGINE_STATE        0x0024
#define TESTGPU_ENGINE_FAULT_LOW    0x0028
#define TESTGPU_ENGINE_FAULT_HIGH   0x002C
#define TESTGPU_ENGINE_OPEN_GATE    0x0030
#define TESTGPU_ENGINE_RESET        0x0034
#define TESTGPU_ENGINE_REFUSED      0x0038
#define TESTGPU_ENGINE_LOSE_PREEMPT 0x0040
#define TESTGPU_ENGINE_HANG         0x0044
#define TESTGPU_ENGINE_CURRENT      0x0048
#define TESTGPU_ENGINE_SKIP         0x004C
#define TESTGPU_ENGINE_ROOT_LOW     0x0050
#define TESTGPU_ENGINE_ROOT_HIGH    0x0054
#define TESTGPU_ENGINE_FAULT_CAUSE  0x0058

#define TESTGPU_STATE_IDLE          0
#define TESTGPU_STATE_GATED         1
#define TESTGPU_STATE_HUNG          2
#define TESTGPU_STATE_FAULTED       3

#define TESTGPU_ADDRESS_VRAM        0x8000000000000000ull
#define TESTGPU_ADDRESS_APERTURE    0x4000000000000000ull

#define TESTGPU_CMD_NOP             0
#define TESTGPU_CMD_FILL            1
#define TESTGPU_CMD_COPY            2
#define TESTGPU_CMD_GATE            3
#define TESTGPU_CMD_WRITE           4
#define TESTGPU_CMD_ENTRIES         5
#define TESTGPU_CMD_FLUSH           6
/* Copies pixels of 32 bits; the target moves by the signed TargetStep per pixel and TargetPitch per row */
#define TESTGPU_CMD_TURN            7

/* Addresses of a submission with a root page table are virtual, except in commands with this flag */
#define TESTGPU_CMD_PHYSICAL        0x80000000

/* The root page table 0 leaves addresses physical, bit 0 marks a table at physical address 0 */
#define TESTGPU_ROOT_ENABLE         0x0000000000000001ull
/* Every address faults with this one, which lies behind the video memory */
#define TESTGPU_ROOT_NONE           (TESTGPU_ADDRESS_VRAM | TESTGPU_VRAM_SIZE | TESTGPU_ROOT_ENABLE)

#define TESTGPU_PAGE_SHIFT          12
#define TESTGPU_PAGE_SIZE           (1u << TESTGPU_PAGE_SHIFT)
#define TESTGPU_TABLE_LEVELS        3
#define TESTGPU_TABLE_BITS          9
#define TESTGPU_TABLE_ENTRIES       (1u << TESTGPU_TABLE_BITS)
#define TESTGPU_VIRTUAL_BITS        (TESTGPU_PAGE_SHIFT + TESTGPU_TABLE_LEVELS * TESTGPU_TABLE_BITS)

#define TESTGPU_ENTRY_VALID         0x0000000000000001ull
#define TESTGPU_ENTRY_ZERO          0x0000000000000002ull
#define TESTGPU_ENTRY_READ_ONLY     0x0000000000000004ull
#define TESTGPU_ENTRY_ADDRESS       0x800FFFFFFFFFF000ull

#define TESTGPU_FAULT_ADDRESS       0
#define TESTGPU_FAULT_NOT_MAPPED    1
#define TESTGPU_FAULT_READ_ONLY     2
#define TESTGPU_FAULT_COMMAND       3

typedef struct _TESTGPU_COMMAND
{
    unsigned int Operation;
    unsigned int Length;
    unsigned int Value;
    unsigned int Rows;
    unsigned long long Target;
    unsigned long long Source;
    unsigned int TargetPitch;
    unsigned int SourcePitch;
    unsigned int TargetStep;
    unsigned int Reserved;
} TESTGPU_COMMAND, *PTESTGPU_COMMAND;

#define TESTGPU_DDI_LIST(X) \
    X(AddDevice) X(StartDevice) X(StopDevice) X(RemoveDevice) X(Unload) X(Interrupt) X(Dpc) \
    X(QueryChildRelations) X(QueryChildStatus) X(QueryDeviceDescriptor) X(SetPowerState) X(ResetDevice) \
    X(QueryAdapterInfo) X(GetNodeMetadata) X(Escape) \
    X(CreateDevice) X(DestroyDevice) X(CreateContext) X(DestroyContext) \
    X(CreateAllocation) X(DestroyAllocation) X(DescribeAllocation) X(GetStandardAllocation) \
    X(OpenAllocation) X(CloseAllocation) \
    X(Render) X(Present) X(Patch) X(SubmitCommand) X(PreemptCommand) X(CancelCommand) X(BuildPagingBuffer) \
    X(QueryCurrentFence) X(ResetFromTimeout) X(RestartFromTimeout) X(QueryEngineStatus) X(ResetEngine) \
    X(QueryDependentEngineGroup) X(CollectDbgInfo) \
    X(IsSupportedVidPn) X(RecommendFunctionalVidPn) X(EnumVidPnCofuncModality) X(CommitVidPn) \
    X(UpdateActiveVidPnPresentPath) X(RecommendMonitorModes) X(RecommendVidPnTopology) X(QueryVidPnHWCapability) \
    X(SetVidPnSourceVisibility) X(SetVidPnSourceAddress) X(SetVidPnSourceAddressMpo) X(CheckMpoSupport) \
    X(GetScanLine) X(ControlInterrupt) X(ControlInterrupt2) X(ControlInterrupt3) \
    X(SetPointerPosition) X(SetPointerShape) X(SetPalette) \
    X(NotifyVSync) X(NotifyCompleted) X(NotifyPreempted) X(NotifyFaulted) X(NotifyHotplug) \
    X(CreateProcess) X(DestroyProcess) X(GetRootPageTableSize) X(SetRootPageTable) X(SubmitCommandVirtual) \
    X(NotifyPageFaulted) X(CalibrateGpuClock) X(SetStablePowerState) X(PresentRotated) \
    X(UpdateMonitorLinkInfo) X(SetTimings) X(TimingPath) X(SetVidPnSourceAddressMpo3) X(FlipDetails) X(CheckMpoSupport3) \
    X(PostMpoPresent) X(ValidateAllocationProperty) X(GetMpoCaps) X(GetPostCompositionCaps) X(SetTargetGamma) \
    X(SetTargetContentType) X(SetTargetCopyProtection) X(SetTargetColorimetry) X(DisplayDetectControl) X(QueryConnectionChange) \
    X(ControlModeBehavior) X(OfferFeature) X(CreateHwContext) X(DestroyHwContext) X(CreateHwQueue) X(DestroyHwQueue) \
    X(SubmitCommandToHwQueue) X(NotifyFenceSignaled) X(SwitchToHwContextList) X(UpdateHwContextState) X(ResetHwEngine) X(ResumeHwEngine) \
    X(SetSchedulingLogBuffer) X(SetupPriorityBands) X(NotifyFocusPresent) X(SetContextSchedulingProperties) X(SuspendContext) \
    X(ResumeContext) X(PresentToHwQueue) X(SignalMonitoredFence) \
    X(SetFlipQueueLogBuffer) X(UpdateFlipQueueLog) X(CancelFlips) X(SetInterruptTargetPresentId) X(FlipTarget) X(NotifyFlipLogged) \
    X(QueryInterface) X(QueryFeatureSupport) X(FeatureEnabled) \
    X(FenceInterface) X(InvalidateHwContext) X(CreateNativeFence) X(DestroyNativeFence) X(OpenNativeFence) X(CloseNativeFence) X(UpdateMonitoredValues) \
    X(UpdateCurrentValues) X(SetNativeFenceLogBuffer) X(UpdateNativeFenceLogs) X(NotifyAcpiEvent) \
    X(SetPowerComponentFState) X(PowerRuntimeControlRequest) X(PowerRuntimeSetDeviceHandle) X(SetPowerPState) \
    X(BeginExclusiveAccess) X(EndExclusiveAccess)

#endif
