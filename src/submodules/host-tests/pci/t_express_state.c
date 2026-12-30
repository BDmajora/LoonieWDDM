/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     A device that lost its power gets its PCI Express settings back
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "drivers/bus/pci/express.c"
#include <hostrt.h>

static UCHAR Config[0x1000];
static ULONG Writes;

ULONG PciReadDeviceConfig(PPCI_DEVICE Device, PVOID Buffer, ULONG Offset, ULONG Length)
{
    (void)Device;
    HOST_CHECK(Offset + Length <= sizeof(Config));
    RtlCopyMemory(Buffer, Config + Offset, Length);
    return Length;
}

ULONG PciWriteDeviceConfig(PPCI_DEVICE Device, PVOID Buffer, ULONG Offset, ULONG Length)
{
    (void)Device;
    HOST_CHECK(Offset + Length <= sizeof(Config));
    Writes++;
    RtlCopyMemory(Config + Offset, Buffer, Length);
    return Length;
}

static VOID Set(ULONG Offset, ULONG Value, ULONG Length)
{
    RtlCopyMemory(Config + Offset, &Value, Length);
}

static ULONG Get(ULONG Offset, ULONG Length)
{
    ULONG Value = 0;

    RtlCopyMemory(&Value, Config + Offset, Length);
    return Value;
}

/* Power management at 40h, PCI Express at 70h, the latency capability at 200h behind another one */
static VOID Card(ULONG Version)
{
    RtlZeroMemory(Config, sizeof(Config));
    Writes = 0;
    Set(0x06, 0x0010, 2);
    Set(0x34, 0x40, 1);
    Set(0x40, 0x7001, 2);
    Set(0x70, 0x0010, 2);
    Set(0x72, Version, 2);
    Set(0x100, 0x20010001, 4);
    Set(0x200, 0x00010018, 4);
}

static VOID test_power_loss(VOID)
{
    PCI_DEVICE Device = {0};

    Card(2);
    Set(0x78, 0xA95F, 2);
    Set(0x80, 0x0162, 2);
    Set(0x98, 0x0400, 2);
    Set(0xA0, 0x0004, 2);
    Set(0x204, 0x10031003, 4);
    PciExpressSave(&Device);
    HOST_CHECK_MSG(Writes == 0, "saving changes nothing");

    Card(2);
    PciExpressRestore(&Device);
    HOST_CHECK_MSG(Get(0x78, 2) == 0x295F, "payload and request sizes are back, and no reset is started: %04lx", (unsigned long)Get(0x78, 2));
    HOST_CHECK_MSG(Get(0x80, 2) == 0x0142, "the link keeps its settings and is not trained again: %04lx", (unsigned long)Get(0x80, 2));
    HOST_CHECK(Get(0x98, 2) == 0x0400 && Get(0xA0, 2) == 0x0004);
    HOST_CHECK(Get(0x204, 4) == 0x10031003);
}

static VOID test_first_version(VOID)
{
    PCI_DEVICE Device = {0};

    Card(1);
    Set(0x78, 0x2810, 2);
    Set(0x98, 0x1234, 2);
    PciExpressSave(&Device);
    Set(0x98, 0x5678, 2);
    PciExpressRestore(&Device);
    HOST_CHECK_MSG(Get(0x98, 2) == 0x5678, "the first version of the capability ends before the second control registers");
    HOST_CHECK(Get(0x78, 2) == 0x2810);
}

static VOID test_others(VOID)
{
    PCI_DEVICE Device = {0};

    PciExpressRestore(&Device);
    HOST_CHECK_MSG(Writes == 0 || Device.Express.Offset == 0, "nothing was saved");

    Card(2);
    Set(0x70, 0x0005, 2);
    PciExpressSave(&Device);
    PciExpressRestore(&Device);
    HOST_CHECK_MSG(Writes == 0, "a conventional device has no such settings");

    Set(0x70, 0x4005, 2);
    PciExpressSave(&Device);
    HOST_CHECK_MSG(Device.Express.Offset == 0, "a capability list that is a circle has an end");

    memset(Config, 0xFF, sizeof(Config));
    PciExpressSave(&Device);
    PciExpressRestore(&Device);
    HOST_CHECK_MSG(Writes == 0, "a device that is gone has no settings");
}

int main(void)
{
    test_power_loss();
    test_first_version();
    test_others();
    return HOST_CHECK_DONE();
}
