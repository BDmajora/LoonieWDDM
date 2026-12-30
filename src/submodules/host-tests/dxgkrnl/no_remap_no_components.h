/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     A graphics card without DMA remapping and without power components
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#pragma once

#define HOST_WEAK __attribute__((weak))

HOST_WEAK VOID DxgkRemapInitialize(VOID) { }
HOST_WEAK NTSTATUS DxgkRemapStart(PDXGKRNL_ADAPTER Adapter) { return STATUS_SUCCESS; }
HOST_WEAK VOID DxgkRemapStop(PDXGKRNL_ADAPTER Adapter) { }
HOST_WEAK VOID DxgkRemapRelease(PVOID VirtualAddress) { }

HOST_WEAK NTSTATUS DxgkRemapMemory(PDXGKRNL_ADAPTER Adapter, PVOID VirtualAddress, SIZE_T Bytes)
{
    HOST_CHECK(Adapter == NULL || Adapter->Remap == NULL);
    return STATUS_SUCCESS;
}

HOST_WEAK PHYSICAL_ADDRESS DxgkGetDeviceAddress(PDXGKRNL_ADAPTER Adapter, PVOID VirtualAddress)
{
    HOST_CHECK(Adapter == NULL || Adapter->Remap == NULL);
    return MmGetPhysicalAddress(VirtualAddress);
}

HOST_WEAK VOID DxgkInitializeSegmentPower(PDXGKRNL_NODE_POWER Power)
{
    RtlZeroMemory(Power, sizeof(*Power));
}

HOST_WEAK VOID DxgkUseSegmentPower(PDXGKRNL_ADAPTER Adapter, PDXGKRNL_NODE_POWER Power) { Power->Placed++; }
HOST_WEAK VOID DxgkReleaseSegmentPower(PDXGKRNL_ADAPTER Adapter, PDXGKRNL_NODE_POWER Power) { Power->Placed--; }
HOST_WEAK VOID DxgkInitializeNodePower(PDXGKRNL_ADAPTER Adapter) { }
HOST_WEAK VOID DxgkStartNodePower(PDXGKRNL_ADAPTER Adapter) { }
HOST_WEAK VOID DxgkStopNodePower(PDXGKRNL_ADAPTER Adapter) { }
HOST_WEAK ULONG DxgkHoldAllNodePower(PDXGKRNL_ADAPTER Adapter) { return 0; }
HOST_WEAK VOID DxgkReleaseHeldNodePower(PDXGKRNL_ADAPTER Adapter, ULONG Held) { HOST_CHECK(Held == 0); }
HOST_WEAK VOID DxgkReleaseNodePower(PDXGKRNL_ADAPTER Adapter, ULONG Node) { }

HOST_WEAK BOOLEAN DxgkUseNodePower(PDXGKRNL_ADAPTER Adapter, ULONG Node, PBOOLEAN Counted)
{
    *Counted = FALSE;
    return TRUE;
}
