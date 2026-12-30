/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     An engine of the GPU has power while it works and for a while after
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "drivers/directx/dxgkrnl/nodepower_core.c"
#include <hostrt.h>

#define DELAY DXGK_NODE_POWER_DELAY

int main(void)
{
    DXGK_NODE_POWER Node = {0};
    ULONGLONG Wait = 1;

    HOST_CHECK(!DxgkNodePowerCoreExpire(&Node, FALSE, 5 * DELAY, &Wait) && Wait == 0);

    HOST_CHECK(DxgkNodePowerCoreAcquire(&Node) == DxgkNodePowerActivate);
    HOST_CHECK_MSG(DxgkNodePowerCoreAcquire(&Node) == DxgkNodePowerWait, "a second submission does not run before the engine has power");
    HOST_CHECK(!DxgkNodePowerCoreExpire(&Node, FALSE, 100 * DELAY, &Wait) && Wait == DELAY && Node.Held);
    DxgkNodePowerCoreReady(&Node);
    HOST_CHECK(DxgkNodePowerCoreAcquire(&Node) == DxgkNodePowerUse);
    DxgkNodePowerCoreRelease(&Node, 100 * DELAY);
    DxgkNodePowerCoreRelease(&Node, 100 * DELAY);
    HOST_CHECK_MSG(!DxgkNodePowerCoreExpire(&Node, FALSE, 200 * DELAY, &Wait) && Node.Held, "a submission that is not counted as work yet keeps the power");
    DxgkNodePowerCoreRelease(&Node, 200 * DELAY);

    HOST_CHECK_MSG(!DxgkNodePowerCoreExpire(&Node, TRUE, 300 * DELAY, &Wait) && Node.Ready && Wait == DELAY, "work keeps the power");
    HOST_CHECK(!DxgkNodePowerCoreExpire(&Node, FALSE, 300 * DELAY + 1, &Wait) && Wait == DELAY - 1);
    HOST_CHECK(!DxgkNodePowerCoreExpire(&Node, FALSE, 299 * DELAY, &Wait) && Wait == DELAY);
    HOST_CHECK(DxgkNodePowerCoreExpire(&Node, FALSE, 301 * DELAY, &Wait) && !Node.Held && !Node.Ready);
    HOST_CHECK(!DxgkNodePowerCoreExpire(&Node, FALSE, 302 * DELAY, &Wait) && Wait == 0);
    HOST_CHECK(DxgkNodePowerCoreAcquire(&Node) == DxgkNodePowerActivate);
    DxgkNodePowerCoreReady(&Node);
    HOST_CHECK(DxgkNodePowerCoreAcquire(&Node) == DxgkNodePowerUse);
    HOST_CHECK_MSG(!DxgkNodePowerCoreReleaseNow(&Node) && Node.Ready, "memory that still contains something keeps its power");
    HOST_CHECK(DxgkNodePowerCoreReleaseNow(&Node) && !Node.Held && !Node.Ready);
    HOST_CHECK(DxgkNodePowerCoreAcquire(&Node) == DxgkNodePowerActivate);
    return HOST_CHECK_DONE();
}
