/*
 * PROJECT:     LiberNT WDDM graphics kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Rules of hardware-accelerated GPU scheduling that need no adapter
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#pragma once

#include <ntddk.h>
#include <dispmprt.h>

/* HwSchMode in the GraphicsDrivers key */
#define DXGK_HWSCH_MODE_ON              2

/* First progress value of the paging queue, just below the 32-bit wrap */
#define DXGK_HWQUEUE_PAGING_FIRST_FENCE 0xFFFFFF9CULL

#define DXGK_HWQUEUE_LOG_ENTRIES        0x800
#define DXGK_HWQUEUE_LOG_INTERRUPT      0x600
/* Bytes of one scheduling log: its header and entries, in whole pages */
#define DXGK_HWQUEUE_LOG_BYTES ((ULONG)ROUND_TO_PAGES(FIELD_OFFSET(DXGK_SCHEDULING_LOG_BUFFER, Entries) + DXGK_HWQUEUE_LOG_ENTRIES * sizeof(DXGK_SCHEDULING_LOG_ENTRY)))
/* FIXME: INFO_NEEDED: the room Windows 11 keeps in a paging buffer for the driver's fence command */
#define DXGK_HWQUEUE_SIGNAL_RESERVE 512

BOOLEAN DxgkHwQueueCoreEnabled(_In_ ULONG Mode, _In_ ULONG DriverSupportState, _In_ BOOLEAN DdisPresent);
VOID DxgkHwQueueCorePriorityBands(_Out_ DXGKARG_SETUPPRIORITYBANDS *Bands);
NTSTATUS DxgkHwQueueCoreContextProperties(_In_ LONG Priority, _Out_ DXGKARG_SETCONTEXTSCHEDULINGPROPERTIES *Properties);
VOID DxgkHwQueueCorePagingProperties(_Out_ DXGKARG_SETCONTEXTSCHEDULINGPROPERTIES *Properties);
ULONG DxgkHwQueueCoreCompletedFence(_In_ ULONG LastSubmittedFence, _In_ ULONG OldestActiveFence);

/* EOF */
