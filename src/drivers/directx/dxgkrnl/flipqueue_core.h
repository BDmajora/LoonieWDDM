/*
 * PROJECT:     LiberNT WDDM graphics kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Rules of the hardware flip queue that need no adapter
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#pragma once

#include <ntddk.h>
#include <dispmprt.h>

#define DXGK_FLIP_LOG_ENTRIES 0x40

typedef struct _DXGK_FLIP_LOG
{
    DXGK_FLIPQUEUE_LOG_ENTRY Entries[DXGK_FLIP_LOG_ENTRIES];
    ULONG Next;
} DXGK_FLIP_LOG, *PDXGK_FLIP_LOG;

ULONGLONG DxgkFlipQueueCoreTarget(_In_ ULONGLONG LastShown, _In_ ULONG LastInterval, _In_ ULONGLONG Period);
BOOLEAN DxgkFlipQueueCoreRead(_Inout_ PDXGK_FLIP_LOG Log, _In_ ULONG FirstFree, _Inout_ PULONGLONG PresentId, _Inout_ PULONGLONG ShownAt);
