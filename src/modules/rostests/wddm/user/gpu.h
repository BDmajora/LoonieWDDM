/*
 * PROJECT:     LiberNT WDDM tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Access to the test GPU, its miniport and the miniport's call trace from the tests
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#ifndef _GPU_H_
#define _GPU_H_

#include <ntstatus.h>
#define WIN32_NO_STATUS
#include <windows.h>
#include <d3dkmthk.h>
#include <wine/test.h>
#include "../testgpu_driver.h"

#ifndef NT_SUCCESS
#define NT_SUCCESS(Status) ((NTSTATUS)(Status) >= 0)
#endif

typedef struct _GPU
{
    D3DKMT_HANDLE Adapter;
    LUID Luid;
    ULONG Sources;
    D3DKMT_DRIVERVERSION DriverVersion;
    volatile UCHAR *Registers;
    const TESTGPU_TRACE *Trace;
} GPU;

/* The calls recorded after First, oldest first */
typedef struct _CALLS
{
    ULONG Count;
    TESTGPU_TRACE_RECORD *Records;
} CALLS;

typedef struct _CLIENT
{
    const GPU *Gpu;
    D3DKMT_HANDLE Device;
    D3DKMT_HANDLE Context;
    D3DKMT_HANDLE PagingQueue;
    D3DKMT_HANDLE PagingFence;
    /* Only where the engines are scheduled in hardware: the commands then name GPU virtual addresses */
    struct _HW_CLIENT *Hardware;
    D3DKMT_HANDLE HwQueue;
    TESTGPU_USER_COMMAND *Commands;
    UINT CommandSize;
    D3DDDI_ALLOCATIONLIST *Allocations;
    UINT AllocationSize;
    D3DDDI_PATCHLOCATIONLIST *Patches;
    UINT PatchSize;
    UINT CommandCount;
    UINT AllocationCount;
} CLIENT;

BOOL SchedulesInHardware(const GPU *Gpu);
BOOL GpuInstall(void);
BOOL GpuOpen(GPU *Gpu);
void GpuClose(GPU *Gpu);

NTSTATUS GpuEscape(D3DKMT_HANDLE Adapter, TESTGPU_ESCAPE *Escape, ULONG Size);
ULONG GpuRead(const GPU *Gpu, ULONG Register);
void GpuWrite(const GPU *Gpu, ULONG Register, ULONG Value);

BOOL FindDevice(ULONG *Device);
void SwitchDevice(ULONG Device, BOOL Enable);

/* display.c */
void Connect(const GPU *Gpu, ULONG Head);
BOOL OpenHead(GPU *Gpu);
void WaitForPicture(const GPU *Gpu, ULONG Head);
HWND CoverMonitor(const GPU *Gpu, ULONG Head, const COLORREF *Color, DEVMODEW *Mode);
HWND FindTaskbar(POINTL Position);
BOOL FindOutput(const GPU *Gpu, ULONG Source, WCHAR *Name);
ULONG HdrState(const GPU *Gpu, ULONG Head);
LONG SetHdr(const GPU *Gpu, ULONG Head, BOOL On);
void ShowColorMonitor(const GPU *Gpu, BOOL WideColors, BOOL Pq, ULONG Bits, UCHAR HdmiDepths);

/* The registers and the trace are then read and written without the display driver interface */
BOOL GpuMap(GPU *Gpu);
LONG64 GpuMark(const GPU *Gpu);
CALLS GpuCalls(const GPU *Gpu, LONG64 First);
void FreeCalls(CALLS *Calls);
ULONG CountCalls(const CALLS *Calls, TESTGPU_DDI Ddi);
const TESTGPU_TRACE_RECORD *FindCall(const CALLS *Calls, TESTGPU_DDI Ddi, ULONG Nth);
const TESTGPU_TRACE_RECORD *WaitForCall(const GPU *Gpu, CALLS *Calls, LONG64 First, TESTGPU_DDI Ddi, ULONG Nth);
void CheckCalls(const CALLS *Calls);
void PrintCalls(const CALLS *Calls);
const char *DdiName(ULONG Ddi);

BOOL CreateClient(CLIENT *Client, const GPU *Gpu, ULONG Node);
void DestroyClient(CLIENT *Client);
D3DKMT_HANDLE CreateMemory(CLIENT *Client, ULONG Size);
D3DKMT_HANDLE CreatePrimary(CLIENT *Client, ULONG Source, ULONG Width, ULONG Height);
D3DKMT_HANDLE CreatePrimaryAt(CLIENT *Client, ULONG Source, ULONG Width, ULONG Height, ULONG Refresh);
NTSTATUS MakeResident(CLIENT *Client, D3DKMT_HANDLE Allocation);
NTSTATUS Evict(CLIENT *Client, D3DKMT_HANDLE Allocation);
NTSTATUS DestroyMemory(CLIENT *Client, D3DKMT_HANDLE Allocation);
void *LockMemory(CLIENT *Client, D3DKMT_HANDLE Allocation);
void UnlockMemory(CLIENT *Client, D3DKMT_HANDLE Allocation);
void QueueFill(CLIENT *Client, D3DKMT_HANDLE Target, ULONG Offset, ULONG Length, ULONG Value);
void QueueCopy(CLIENT *Client, D3DKMT_HANDLE Target, ULONG TargetOffset, D3DKMT_HANDLE Source, ULONG SourceOffset, ULONG Length);
void QueueGate(CLIENT *Client);
void QueueRaw(CLIENT *Client, ULONG Operation, ULONG64 Target, ULONG Length, ULONG Value);
NTSTATUS Submit(CLIENT *Client);
NTSTATUS WaitForIdle(CLIENT *Client);
D3DKMT_DEVICEEXECUTION_STATE DeviceState(CLIENT *Client);

#endif /* _GPU_H_ */
