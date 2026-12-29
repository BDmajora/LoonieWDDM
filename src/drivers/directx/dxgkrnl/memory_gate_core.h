/*
 * PROJECT:     LiberNT DirectX Graphics Kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Keeps the work of a device off the GPU while memory it asked to keep resident is swapped out
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#ifndef _DXGK_MEMORY_GATE_CORE_H_
#define _DXGK_MEMORY_GATE_CORE_H_

#include <ntddk.h>

/* Lock protects every field and every waiter; it is a leaf. */
typedef struct _DXGK_MEMORY_GATE
{
    KSPIN_LOCK Lock;
    LIST_ENTRY Waiters;
    KEVENT     Idle;        /* set while Running is zero */
    LONG       Running;     /* packets past the gate, and passes given to waiters */
    LONG       Holds;       /* evictions in progress */
    LONG       Missing;     /* allocations the device references that are swapped out */
} DXGK_MEMORY_GATE, *PDXGK_MEMORY_GATE;

typedef struct _DXGK_MEMORY_GATE_WAITER
{
    LIST_ENTRY Entry;
    BOOLEAN    Waiting;
    BOOLEAN    Granted;
} DXGK_MEMORY_GATE_WAITER, *PDXGK_MEMORY_GATE_WAITER;

VOID DxgkMemoryGateInitialize(_Out_ PDXGK_MEMORY_GATE Gate);

/* FALSE leaves the waiter on the gate; Queued tells whether this call put it there. */
BOOLEAN DxgkMemoryGateEnter(_Inout_ PDXGK_MEMORY_GATE Gate, _Inout_ PDXGK_MEMORY_GATE_WAITER Waiter, _Out_ PBOOLEAN Queued);
VOID DxgkMemoryGateLeave(_Inout_ PDXGK_MEMORY_GATE Gate);
VOID DxgkMemoryGateReturnGrant(_Inout_ PDXGK_MEMORY_GATE Gate, _Inout_ PDXGK_MEMORY_GATE_WAITER Waiter);
BOOLEAN DxgkMemoryGateCancel(_Inout_ PDXGK_MEMORY_GATE Gate, _Inout_ PDXGK_MEMORY_GATE_WAITER Waiter);

VOID DxgkMemoryGateHold(_Inout_ PDXGK_MEMORY_GATE Gate);
NTSTATUS DxgkMemoryGateWaitIdle(_Inout_ PDXGK_MEMORY_GATE Gate, _In_ ULONG TimeoutMs);

/* These return TRUE when the gate opened and somebody waits for a grant. */
BOOLEAN DxgkMemoryGateRelease(_Inout_ PDXGK_MEMORY_GATE Gate);
BOOLEAN DxgkMemoryGateRemoveMissing(_Inout_ PDXGK_MEMORY_GATE Gate);

VOID DxgkMemoryGateAddMissing(_Inout_ PDXGK_MEMORY_GATE Gate);
BOOLEAN DxgkMemoryGateIsMissing(_Inout_ PDXGK_MEMORY_GATE Gate);

/* Takes one waiter off an open gate and gives it a pass; Force opens the gate for a device that has failed. */
PDXGK_MEMORY_GATE_WAITER DxgkMemoryGateGrantNext(_Inout_ PDXGK_MEMORY_GATE Gate, _In_ BOOLEAN Force);

#endif /* _DXGK_MEMORY_GATE_CORE_H_ */
