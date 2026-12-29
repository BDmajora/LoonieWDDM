/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     An adapter without a hardware flip queue
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#pragma once

NTSTATUS DxgkFlipQueuePrepare(PDXGKRNL_ADAPTER Adapter, D3DDDI_VIDEO_PRESENT_SOURCE_ID SourceId) { return STATUS_SUCCESS; }
VOID DxgkFlipQueueStop(PDXGKRNL_ADAPTER Adapter) { }
VOID DxgkFlipQueueFree(PDXGKRNL_ADAPTER Adapter) { }
ULONGLONG DxgkFlipQueueTarget(PDXGKRNL_ADAPTER Adapter, D3DDDI_VIDEO_PRESENT_SOURCE_ID SourceId, ULONG LastInterval) { return 0; }
BOOLEAN DxgkFlipQueueShown(PDXGKRNL_ADAPTER Adapter, D3DDDI_VIDEO_PRESENT_SOURCE_ID SourceId, ULONG64 PresentId) { return FALSE; }
