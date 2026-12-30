/*
 * PROJECT:     LiberNT DirectX Graphics Kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     When an engine of the GPU may save power
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "nodepower_core.h"

DXGK_NODE_POWER_ACTION
DxgkNodePowerCoreAcquire(
    _Inout_ PDXGK_NODE_POWER Node)
{
    ASSERT(Node->Held || !Node->Ready);
    ASSERT(Node->Uses != MAXULONG);
    Node->Uses++;
    if (Node->Ready)
        return DxgkNodePowerUse;
    if (Node->Held)
        return DxgkNodePowerWait;
    Node->Held = TRUE;
    return DxgkNodePowerActivate;
}

VOID
DxgkNodePowerCoreReady(
    _Inout_ PDXGK_NODE_POWER Node)
{
    ASSERT(Node->Held);
    ASSERT(!Node->Ready);
    ASSERT(Node->Uses != 0);
    Node->Ready = TRUE;
}

VOID
DxgkNodePowerCoreRelease(
    _Inout_ PDXGK_NODE_POWER Node,
    _In_ ULONGLONG Now)
{
    ASSERT(Node->Held);
    ASSERT(Node->Uses != 0);
    Node->Uses--;
    Node->LastUse = Now;
}

BOOLEAN
DxgkNodePowerCoreReleaseNow(
    _Inout_ PDXGK_NODE_POWER Node)
{
    ASSERT(Node->Held);
    ASSERT(Node->Uses != 0);
    Node->Uses--;
    if (Node->Uses != 0)
        return FALSE;
    ASSERT(Node->Ready);
    Node->Held = FALSE;
    Node->Ready = FALSE;
    return TRUE;
}

BOOLEAN
DxgkNodePowerCoreExpire(
    _Inout_ PDXGK_NODE_POWER Node,
    _In_ BOOLEAN Working,
    _In_ ULONGLONG Now,
    _Out_ PULONGLONG Wait)
{
    ASSERT(Node->Held || !Node->Ready);
    *Wait = 0;
    if (!Node->Held)
        return FALSE;
    if (Working || Node->Uses != 0)
    {
        Node->LastUse = Now;
        *Wait = DXGK_NODE_POWER_DELAY;
        return FALSE;
    }
    ASSERT(Node->Ready);
    if (Now < Node->LastUse || Now - Node->LastUse < DXGK_NODE_POWER_DELAY)
    {
        *Wait = Now < Node->LastUse ? DXGK_NODE_POWER_DELAY : DXGK_NODE_POWER_DELAY - (Now - Node->LastUse);
        return FALSE;
    }
    Node->Held = FALSE;
    Node->Ready = FALSE;
    return TRUE;
}
