/*
 * PROJECT:     LiberNT DirectX Graphics Kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     When an engine of the GPU may save power
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#pragma once

#include <ntddk.h>

/* Windows 11 lets an engine idle about 200 ms after its last work */
#define DXGK_NODE_POWER_DELAY   (200 * 10000ULL)

/* The caller serializes all calls for a node */
typedef struct _DXGK_NODE_POWER
{
    /* Submissions between their check of the power and the moment the node counts them as work */
    ULONG Uses;
    BOOLEAN Held;
    /* The power framework reported the component of a held node as active */
    BOOLEAN Ready;
    ULONGLONG LastUse;
} DXGK_NODE_POWER, *PDXGK_NODE_POWER;

typedef enum _DXGK_NODE_POWER_ACTION
{
    DxgkNodePowerUse,
    DxgkNodePowerWait,
    DxgkNodePowerActivate
} DXGK_NODE_POWER_ACTION;

/* Counts a use, whatever it returns: go on, wait until another caller has activated the node, or activate it */
DXGK_NODE_POWER_ACTION
DxgkNodePowerCoreAcquire(
    _Inout_ PDXGK_NODE_POWER Node);

VOID
DxgkNodePowerCoreReady(
    _Inout_ PDXGK_NODE_POWER Node);

VOID
DxgkNodePowerCoreRelease(
    _Inout_ PDXGK_NODE_POWER Node,
    _In_ ULONGLONG Now);

/* For what needs power only while it is used: TRUE when this was the last use, and it was let go */
BOOLEAN
DxgkNodePowerCoreReleaseNow(
    _Inout_ PDXGK_NODE_POWER Node);

/* TRUE when the node was let go. Otherwise Wait is the time until it is worth asking again, 0 for a node that is not held. */
BOOLEAN
DxgkNodePowerCoreExpire(
    _Inout_ PDXGK_NODE_POWER Node,
    _In_ BOOLEAN Working,
    _In_ ULONGLONG Now,
    _Out_ PULONGLONG Wait);
