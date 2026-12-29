/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     A submission without commands succeeds and never reaches the scheduler
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#define __MINGW_ATTRIB_UNUSED __attribute__((unused))
#include "drivers/directx/dxgkrnl/d3dkmt.c"
#include <hostrt.h>

#define CONTEXT_HANDLE 0x40000003
#define QUEUE_HANDLE 0x90000007
#define COMMANDS 0x10000

static DXGKRNL_ADAPTER Adapter;
static DXGKRNL_MINIPORT_CONTEXT Miniport;
static DXGKRNL_DEVICE Device;
static DXGKRNL_PROCESS Process;
static DXGKRNL_CONTEXT Context;
static DXGKRNL_CONTEXT Queue;
static PDXGKRNL_CONTEXT ExpectedContext = &Context;
static D3DGPU_VIRTUAL_ADDRESS ExpectedCommands = COMMANDS;
static UINT64 SubmittedFence;
static ULONG References, Transactions, Submissions, SubmittedLength;

NTSTATUS
DxgkReferenceHwQueueByHandle(
    _In_ D3DKMT_HANDLE Handle,
    _Out_ PDXGKRNL_CONTEXT *OutQueue)
{
    HOST_CHECK(Handle == QUEUE_HANDLE);
    References++;
    *OutQueue = &Queue;
    return STATUS_SUCCESS;
}

NTSTATUS
DxgkReferenceVirtualContextByHandle(
    _In_ D3DKMT_HANDLE Handle,
    _In_ PEPROCESS OwnerProcess,
    _Out_ PDXGKRNL_ADAPTER *OutAdapter,
    _Out_ PDXGKRNL_DEVICE *OutDevice,
    _Out_ PDXGKRNL_CONTEXT *OutContext)
{
    (void)OwnerProcess;
    HOST_CHECK(Handle == CONTEXT_HANDLE);
    References++;
    *OutAdapter = &Adapter;
    *OutDevice = &Device;
    *OutContext = &Context;
    return STATUS_SUCCESS;
}

VOID
DxgkDereferenceContext(
    _In_ PDXGKRNL_CONTEXT Dereferenced)
{
    HOST_CHECK(Dereferenced == ExpectedContext && References != 0);
    References--;
}

BOOLEAN DxgkDeviceMemoryAvailable(_In_ PDXGKRNL_DEVICE Checked) { HOST_CHECK(Checked == &Device); return TRUE; }
BOOLEAN DxgkCapsCoreInterfaceVersionAtLeast(_In_ ULONG InterfaceVersion, _In_ ULONG MinimumLevel) { (void)InterfaceVersion; (void)MinimumLevel; return TRUE; }
BOOLEAN DxgkGpuVaPageTableReady(_In_ PDXGKRNL_ADAPTER CallAdapter, _In_ PDXGKRNL_PROCESS CallProcess) { HOST_CHECK(CallAdapter == &Adapter && CallProcess == &Process); return TRUE; }
BOOLEAN DxgkBeginKmdTransactionAcrossReset(_In_ PDXGKRNL_ADAPTER CallAdapter, _In_opt_ PDXGKRNL_DEVICE CallDevice) { HOST_CHECK(CallAdapter == &Adapter && CallDevice == &Device); Transactions++; return TRUE; }
VOID DxgkEndKmdTransaction(_In_ PDXGKRNL_ADAPTER CallAdapter) { HOST_CHECK(CallAdapter == &Adapter && Transactions != 0); Transactions--; }

NTSTATUS
VidSchSubmitCommandVirtual(
    _In_ PDXGKRNL_ADAPTER CallAdapter,
    _In_ PDXGKRNL_CONTEXT CallContext,
    _In_ D3DGPU_VIRTUAL_ADDRESS DmaBufferGpuVa,
    _In_ ULONG DmaBufferSize,
    _In_reads_bytes_opt_(DriverPrivateDataSize) PVOID DriverPrivateData,
    _In_ ULONG DriverPrivateDataSize,
    _In_ BOOLEAN NullRendering,
    _In_ BOOLEAN RedirectedPresent,
    _In_ ULONG NumPrimaries,
    _In_reads_(NumPrimaries) CONST D3DKMT_HANDLE *WrittenPrimaries,
    _In_ UINT64 HwQueueFenceId)
{
    (void)DriverPrivateData; (void)DriverPrivateDataSize; (void)NullRendering; (void)RedirectedPresent; (void)NumPrimaries; (void)WrittenPrimaries;
    HOST_CHECK(CallAdapter == &Adapter && CallContext == ExpectedContext && DmaBufferGpuVa == ExpectedCommands);
    SubmittedFence = HwQueueFenceId;
    HOST_CHECK(References == 1);
    References--;
    Submissions++;
    SubmittedLength = DmaBufferSize;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY SubmitCommandVirtual(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_SUBMITCOMMANDVIRTUAL Args) { (void)hAdapter; (void)Args; return STATUS_SUCCESS; }

static VOID
Submit(PCSTR Case, D3DGPU_VIRTUAL_ADDRESS Commands, UINT Length, NTSTATUS Expected, ULONG Reaching)
{
    D3DKMT_SUBMITCOMMAND Args;
    NTSTATUS Status;

    RtlZeroMemory(&Args, sizeof(Args));
    Args.BroadcastContextCount = 1;
    Args.BroadcastContext[0] = CONTEXT_HANDLE;
    Args.Commands = Commands;
    Args.CommandLength = Length;
    Submissions = SubmittedLength = 0;
    Status = DxgkSubmitCommand(&Args);
    HOST_CHECK_MSG(Status == Expected, "%s returned 0x%08X, expected 0x%08X", Case, Status, Expected);
    HOST_CHECK_MSG(Submissions == Reaching, "%s reaches the scheduler %u times", Case, Submissions);
    HOST_CHECK_MSG(Reaching == 0 || SubmittedLength == Length, "%s: length %u", Case, SubmittedLength);
    HOST_CHECK_MSG(References == 0, "%s keeps the context referenced", Case);
    HOST_CHECK_MSG(Transactions == 0, "%s leaves the driver transaction open", Case);
}

/* Windows 11 sends an empty submission of a hardware queue to the driver, and refuses the queue's context */
static VOID
SubmitToQueue(PCSTR Case, D3DGPU_VIRTUAL_ADDRESS Commands, UINT Length, UINT64 Fence)
{
    D3DKMT_SUBMITCOMMANDTOHWQUEUE Args;
    NTSTATUS Status;

    RtlZeroMemory(&Args, sizeof(Args));
    Args.hHwQueue = QUEUE_HANDLE;
    Args.HwQueueProgressFenceId = Fence;
    Args.CommandBuffer = Commands;
    Args.CommandLength = Length;
    ExpectedContext = &Queue;
    ExpectedCommands = Commands;
    Submissions = SubmittedLength = 0;
    SubmittedFence = 0;
    Status = DxgkSubmitCommandToHwQueue(&Args);
    HOST_CHECK_MSG(Status == STATUS_SUCCESS, "%s returned 0x%08X", Case, Status);
    HOST_CHECK_MSG(Submissions == 1, "%s reaches the scheduler %u times", Case, Submissions);
    HOST_CHECK_MSG(SubmittedLength == Length && SubmittedFence == Fence, "%s: length %u, fence %llu", Case, SubmittedLength, SubmittedFence);
    HOST_CHECK_MSG(References == 0 && Transactions == 0, "%s keeps a reference or a transaction", Case);
}

int main(void)
{
    Adapter.MiniportContext = &Miniport;
    Miniport.InitData.s.Version = DXGKDDI_INTERFACE_VERSION_WDDM2_0;
    Miniport.InitData.s.DxgkDdiSubmitCommandVirtual = SubmitCommandVirtual;
    Process.Adapter = &Adapter;
    Device.Adapter = &Adapter;
    Device.ProcessRecord = &Process;
    Device.ExecutionState = D3DKMT_DEVICEEXECUTION_ACTIVE;
    Context.Device = &Device;

    Submit("a submission", COMMANDS, 64, STATUS_SUCCESS, 1);
    Submit("an empty submission", COMMANDS, 0, STATUS_SUCCESS, 0);
    Submit("an empty submission without an address", 0, 0, STATUS_SUCCESS, 0);
    Submit("a submission without an address", 0, 64, STATUS_INVALID_USER_BUFFER, 0);
    Device.ExecutionState = D3DKMT_DEVICEEXECUTION_ERROR_DMAPAGEFAULT;
    Submit("an empty submission of a device in error", COMMANDS, 0, STATUS_SUCCESS, 0);
    Submit("a submission of a device in error", COMMANDS, 64, STATUS_GRAPHICS_GPU_EXCEPTION_ON_DEVICE, 0);

    Device.ExecutionState = D3DKMT_DEVICEEXECUTION_ACTIVE;
    Adapter.HwSchEnabled = TRUE;
    Context.UserModeCreateFlags.HwQueueSupported = 1;
    Submit("a submission to a context of hardware queues", COMMANDS, 64, STATUS_INVALID_PARAMETER, 0);
    Queue.Device = &Device;
    Queue.HwQueueParent = &Context;
    Queue.UserModeCreateFlags = Context.UserModeCreateFlags;
    SubmitToQueue("a submission to a queue", COMMANDS, 64, 5);
    SubmitToQueue("an empty submission to a queue", 0, 0, 6);
    return HOST_CHECK_DONE();
}
