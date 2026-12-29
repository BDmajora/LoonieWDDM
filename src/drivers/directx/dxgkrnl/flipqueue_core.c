/*
 * PROJECT:     LiberNT WDDM graphics kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Rules of the hardware flip queue that need no adapter
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "flipqueue_core.h"

/* A flip is due half a period before the blank it is meant for, which its predecessor's interval names */
ULONGLONG
DxgkFlipQueueCoreTarget(
    _In_ ULONGLONG LastShown,
    _In_ ULONG LastInterval,
    _In_ ULONGLONG Period)
{
    ULONGLONG Held = LastInterval * Period;

    ASSERT(LastInterval <= D3DDDI_FLIPINTERVAL_FOUR);
    if (LastShown == 0)
        return 0;
    if (Held < Period / 2 && LastShown < Period / 2 - Held)
        return 0;
    return LastShown + Held - Period / 2;
}

/* Reads what the driver logged since the last time. Returns FALSE for an index outside the log. */
BOOLEAN
DxgkFlipQueueCoreRead(
    _Inout_ PDXGK_FLIP_LOG Log,
    _In_ ULONG FirstFree,
    _Inout_ PULONGLONG PresentId,
    _Inout_ PULONGLONG ShownAt)
{
    ASSERT(Log->Next < DXGK_FLIP_LOG_ENTRIES);
    if (FirstFree >= DXGK_FLIP_LOG_ENTRIES)
        return FALSE;
    KeMemoryBarrier();
    while (Log->Next != FirstFree)
    {
        const DXGK_FLIPQUEUE_LOG_ENTRY *Entry = &Log->Entries[Log->Next];

        if (Entry->PresentTimestamp != DXGK_HWFLIPQUEUE_TIMESTAMP_CANCELLED && Entry->PresentId > *PresentId)
        {
            *PresentId = Entry->PresentId;
            *ShownAt = Entry->PresentTimestamp;
        }
        Log->Next = (Log->Next + 1) % DXGK_FLIP_LOG_ENTRIES;
    }
    return TRUE;
}
