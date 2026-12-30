/*
 * PROJECT:     LiberNT PCI bus driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Keeps the PCI Express settings of a device that loses them with its power or in a reset
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "pci.h"

#define NDEBUG
#include <debug.h>

#define EXPRESS_CAPABILITIES_LIMIT  48
#define EXPRESS_EXTENDED_SPACE      0x100
#define EXPRESS_LTR_CAPABILITY      0x0018
#define EXPRESS_LTR_LATENCIES       4

/* The registers of the capability, and the first version of it that has them */
static const struct
{
    UCHAR Offset;
    UCHAR Version;
} PciExpressControls[PCI_EXPRESS_SAVED_CONTROLS] =
{
    { FIELD_OFFSET(PCI_EXPRESS_CAPABILITY, DeviceControl), 1 },
    { FIELD_OFFSET(PCI_EXPRESS_CAPABILITY, LinkControl), 1 },
    { FIELD_OFFSET(PCI_EXPRESS_CAPABILITY, DeviceControl2), 2 },
    { FIELD_OFFSET(PCI_EXPRESS_CAPABILITY, LinkControl2), 2 },
};

C_ASSERT(FIELD_OFFSET(PCI_EXPRESS_CAPABILITY, DeviceControl) == 0x08);
C_ASSERT(FIELD_OFFSET(PCI_EXPRESS_CAPABILITY, LinkControl) == 0x10);
C_ASSERT(FIELD_OFFSET(PCI_EXPRESS_CAPABILITY, DeviceControl2) == 0x28);
C_ASSERT(FIELD_OFFSET(PCI_EXPRESS_CAPABILITY, LinkControl2) == 0x30);

static
UCHAR
PciExpressFindCapability(
    _In_ PPCI_DEVICE Device)
{
    PCI_CAPABILITIES_HEADER Header;
    USHORT Status;
    ULONG Count;
    UCHAR Offset;

    if (PciReadDeviceConfig(Device, &Status, FIELD_OFFSET(PCI_COMMON_CONFIG, Status), sizeof(Status)) != sizeof(Status) ||
        Status == MAXUSHORT || !(Status & PCI_STATUS_CAPABILITIES_LIST) ||
        PciReadDeviceConfig(Device, &Offset, FIELD_OFFSET(PCI_COMMON_CONFIG, u.type0.CapabilitiesPtr), sizeof(Offset)) != sizeof(Offset))
    {
        return 0;
    }
    for (Count = 0; Count < EXPRESS_CAPABILITIES_LIMIT; Count++)
    {
        Offset &= ~3;
        if (Offset < PCI_COMMON_HDR_LENGTH ||
            PciReadDeviceConfig(Device, &Header, Offset, sizeof(Header)) != sizeof(Header))
        {
            return 0;
        }
        if (Header.CapabilityID == PCI_CAPABILITY_ID_PCI_EXPRESS)
            return Offset;
        Offset = Header.Next;
    }
    return 0;
}

static
USHORT
PciExpressFindLatencies(
    _In_ PPCI_DEVICE Device)
{
    ULONG Offset = EXPRESS_EXTENDED_SPACE, Count, Header;

    for (Count = 0; Count < EXPRESS_CAPABILITIES_LIMIT; Count++)
    {
        if (Offset < EXPRESS_EXTENDED_SPACE ||
            PciReadDeviceConfig(Device, &Header, Offset, sizeof(Header)) != sizeof(Header) || Header == 0 || Header == MAXULONG)
        {
            return 0;
        }
        if ((USHORT)Header == EXPRESS_LTR_CAPABILITY)
            return (USHORT)Offset;
        Offset = (Header >> 20) & ~3;
    }
    return 0;
}

VOID
PciExpressSave(
    _Inout_ PPCI_DEVICE Device)
{
    PPCI_EXPRESS_SAVED Saved = &Device->Express;
    PCI_EXPRESS_CAPABILITIES_REGISTER Capabilities;
    PCI_EXPRESS_DEVICE_CONTROL_REGISTER DeviceControl;
    PCI_EXPRESS_LINK_CONTROL_REGISTER LinkControl;
    ULONG Index;

    RtlZeroMemory(Saved, sizeof(*Saved));
    Saved->Offset = PciExpressFindCapability(Device);
    if (Saved->Offset == 0)
        return;
    if (PciReadDeviceConfig(Device, &Capabilities.AsUSHORT, Saved->Offset + FIELD_OFFSET(PCI_EXPRESS_CAPABILITY, ExpressCapabilities),
                            sizeof(USHORT)) != sizeof(USHORT) || Capabilities.AsUSHORT == MAXUSHORT)
    {
        Saved->Offset = 0;
        return;
    }
    for (Index = 0; Index < PCI_EXPRESS_SAVED_CONTROLS; Index++)
    {
        if (Capabilities.CapabilityVersion >= PciExpressControls[Index].Version &&
            PciReadDeviceConfig(Device, &Saved->Controls[Index], Saved->Offset + PciExpressControls[Index].Offset, sizeof(USHORT)) == sizeof(USHORT))
        {
            Saved->Valid |= 1 << Index;
        }
    }

    /* These two bits start something instead of keeping a setting */
    DeviceControl.AsUSHORT = Saved->Controls[0];
    DeviceControl.InitiateFunctionLevelReset = 0;
    Saved->Controls[0] = DeviceControl.AsUSHORT;
    LinkControl.AsUSHORT = Saved->Controls[1];
    LinkControl.RetrainLink = 0;
    Saved->Controls[1] = LinkControl.AsUSHORT;

    /* TODO: keep the L1 PM substates, which both ends of the link set in turn */
    Saved->LatenciesOffset = PciExpressFindLatencies(Device);
    if (Saved->LatenciesOffset != 0 &&
        PciReadDeviceConfig(Device, &Saved->Latencies, Saved->LatenciesOffset + EXPRESS_LTR_LATENCIES, sizeof(ULONG)) != sizeof(ULONG))
    {
        Saved->LatenciesOffset = 0;
    }
}

/* Before the device may master the bus: its packets must not be larger than its parents take */
VOID
PciExpressRestore(
    _In_ PPCI_DEVICE Device)
{
    PPCI_EXPRESS_SAVED Saved = &Device->Express;
    ULONG Index;

    if (Saved->Offset == 0)
    {
        ASSERT(Saved->Valid == 0);
        return;
    }
    ASSERT(Saved->Offset >= PCI_COMMON_HDR_LENGTH);
    /* DeviceControl2 enables the latency messages */
    if (Saved->LatenciesOffset != 0)
        PciWriteDeviceConfig(Device, &Saved->Latencies, Saved->LatenciesOffset + EXPRESS_LTR_LATENCIES, sizeof(ULONG));
    for (Index = 0; Index < PCI_EXPRESS_SAVED_CONTROLS; Index++)
    {
        if (Saved->Valid & (1 << Index))
            PciWriteDeviceConfig(Device, &Saved->Controls[Index], Saved->Offset + PciExpressControls[Index].Offset, sizeof(USHORT));
    }
}
