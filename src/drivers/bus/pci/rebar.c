/*
 * PROJECT:     LiberNT PCI bus driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Sets base address registers to the size their device was assigned
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "pci.h"

#define NDEBUG
#include <debug.h>

static
ULONG
PciRebarReadDevice(
    _In_ PVOID Context,
    _Out_writes_bytes_(Length) PVOID Buffer,
    _In_ ULONG Offset,
    _In_ ULONG Length)
{
    return PciReadDeviceConfig(Context, Buffer, Offset, Length);
}

VOID
PciRebarInitialize(
    _Inout_ PPCI_DEVICE Device)
{
    PciRebarReadList(PciRebarReadDevice, Device, &Device->Rebar);
}

PPCI_REBAR_ENTRY
PciRebarFindBar(
    _In_ PPCI_DEVICE Device,
    _In_ UCHAR Bar)
{
    ULONG Index;

    ASSERT(Device->Rebar.Count <= PCI_REBAR_MAXIMUM);
    for (Index = 0; Index < Device->Rebar.Count; Index++)
    {
        if (Device->Rebar.Entries[Index].Bar == Bar)
            return &Device->Rebar.Entries[Index];
    }
    return NULL;
}

/* The length of the memory a start assigned to a register: the descriptor before the register's own private one */
ULONGLONG
PciRebarAssignedLength(
    _In_ PCM_PARTIAL_RESOURCE_LIST List,
    _In_ UCHAR Bar)
{
    ULONG Index;

    for (Index = 1; Index < List->Count; Index++)
    {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR Memory = &List->PartialDescriptors[Index - 1];
        PCM_PARTIAL_RESOURCE_DESCRIPTOR Private = &List->PartialDescriptors[Index];

        if (Private->Type == CmResourceTypeDevicePrivate && Private->u.DevicePrivate.Data[0] == 1 &&
            Private->u.DevicePrivate.Data[1] == Bar &&
            (Memory->Type == CmResourceTypeMemory || Memory->Type == CmResourceTypeMemoryLarge))
        {
            return PciMemoryDescriptorLength(Memory);
        }
    }
    return 0;
}

/* The device must not decode memory: its register loses its address */
NTSTATUS
PciRebarSetSize(
    _Inout_ PPCI_DEVICE Device,
    _Inout_ PPCI_REBAR_ENTRY Entry,
    _In_ ULONG SizeIndex)
{
    ULONG Control, Check;
    ULONGLONG Mask = ~(PciRebarLength(SizeIndex) - 1);

    ASSERT(Entry->Bar < PCI_TYPE0_ADDRESSES);
    if (!(Entry->Sizes & (1ULL << SizeIndex)) && SizeIndex != Entry->SizeIndex)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    if (PciReadDeviceConfig(Device, &Control, Entry->ControlOffset, sizeof(Control)) != sizeof(Control) || Control == MAXULONG)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    if (PCI_REBAR_CONTROL_SIZE(Control) != SizeIndex)
    {
        Control = (Control & ~PCI_REBAR_CONTROL_SIZE_MASK) | (SizeIndex << 8);
        PciWriteDeviceConfig(Device, &Control, Entry->ControlOffset, sizeof(Control));
        if (PciReadDeviceConfig(Device, &Check, Entry->ControlOffset, sizeof(Check)) != sizeof(Check) ||
            PCI_REBAR_CONTROL_SIZE(Check) != SizeIndex)
        {
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        }
    }
    Entry->SizeIndex = (UCHAR)SizeIndex;

    if (Device->BarSizeValid & (1 << Entry->Bar))
    {
        ULONG Type = Device->BarSize[Entry->Bar] & ~PCI_ADDRESS_MEMORY_ADDRESS_MASK;

        Device->BarSize[Entry->Bar] = (ULONG)Mask | Type;
        if ((Type & PCI_ADDRESS_MEMORY_TYPE_MASK) == PCI_TYPE_64BIT && Entry->Bar + 1 < PCI_TYPE0_ADDRESSES)
            Device->BarSize[Entry->Bar + 1] = (ULONG)(Mask >> 32);
    }
    return STATUS_SUCCESS;
}

/* A device that lost power is back at the size it starts with */
VOID
PciRebarRestore(
    _Inout_ PPCI_DEVICE Device)
{
    ULONG Index;

    for (Index = 0; Index < Device->Rebar.Count; Index++)
    {
        PPCI_REBAR_ENTRY Entry = &Device->Rebar.Entries[Index];

        if (!NT_SUCCESS(PciRebarSetSize(Device, Entry, Entry->SizeIndex)))
            DPRINT1("PCI: BAR%u did not get its size of 2^%u MB back\n", Entry->Bar, Entry->SizeIndex);
    }
}
