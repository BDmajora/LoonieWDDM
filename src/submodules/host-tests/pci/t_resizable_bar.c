/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Resizable BAR: what the graphics kernel asks for and what the PCI driver programs
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "drivers/bus/pci/rebar.c"
#include "drivers/directx/dxgkrnl/rebar_core.c"
#include <hostrt.h>

static ULONG Config[0x1000 / 4];
static ULONG Writes, Frozen;

ULONG PciReadDeviceConfig(PPCI_DEVICE Device, PVOID Buffer, ULONG Offset, ULONG Length)
{
    (void)Device;
    HOST_CHECK(Offset + Length <= sizeof(Config));
    RtlCopyMemory(Buffer, (PUCHAR)Config + Offset, Length);
    return Length;
}

ULONG PciWriteDeviceConfig(PPCI_DEVICE Device, PVOID Buffer, ULONG Offset, ULONG Length)
{
    (void)Device;
    HOST_CHECK(Offset + Length <= sizeof(Config));
    Writes++;
    if (!Frozen)
        RtlCopyMemory((PUCHAR)Config + Offset, Buffer, Length);
    return Length;
}

/* A capability at 200h behind another one, for BAR 2: 128 MB to 1 GB, now 128 MB */
static VOID Card(PPCI_DEVICE Device)
{
    RtlZeroMemory(Config, sizeof(Config));
    RtlZeroMemory(Device, sizeof(*Device));
    Config[0x100 / 4] = 0x20010001;
    Config[0x200 / 4] = 0x00010015;
    Config[0x204 / 4] = 0xF << 11;
    Config[0x208 / 4] = 7 << 8 | 1 << 5 | 2;
    Device->BarSizeValid = 0x0C;
    Device->BarSize[2] = 0xF800000C;
    Device->BarSize[3] = 0xFFFFFFFF;
    Writes = Frozen = 0;
    PciRebarInitialize(Device);
}

static VOID test_capability(VOID)
{
    PCI_DEVICE Device;

    Card(&Device);
    HOST_CHECK(Device.Rebar.Count == 1 && Device.Rebar.Entries[0].Bar == 2 && Device.Rebar.Entries[0].SizeIndex == 7);
    HOST_CHECK(Device.Rebar.Entries[0].ControlOffset == 0x208 && Device.Rebar.Entries[0].Sizes == 0x780);
    HOST_CHECK(PciRebarLargest(&Device.Rebar.Entries[0]) == 10 && PciRebarLength(10) == 0x40000000);
    HOST_CHECK(PciRebarFindBar(&Device, 2) == &Device.Rebar.Entries[0] && PciRebarFindBar(&Device, 0) == NULL);

    Config[0x208 / 4] |= 0x00030000;
    PciRebarInitialize(&Device);
    HOST_CHECK(Device.Rebar.Entries[0].Sizes == (0x780 | 3ULL << 28));

    Config[0x208 / 4] = 7 << 8 | 7 << 5 | 6;
    PciRebarInitialize(&Device);
    HOST_CHECK(Device.Rebar.Count <= PCI_REBAR_MAXIMUM && PciRebarFindBar(&Device, 6) == NULL);

    Config[0x100 / 4] = 0x10010001;
    PciRebarInitialize(&Device);
    HOST_CHECK_MSG(Device.Rebar.Count == 0, "a capability list that points at itself has an end");
    Config[0x100 / 4] = 0xFFFFFFFF;
    PciRebarInitialize(&Device);
    HOST_CHECK(Device.Rebar.Count == 0);
}

static VOID test_program(VOID)
{
    PCI_DEVICE Device;
    PPCI_REBAR_ENTRY Entry;

    Card(&Device);
    Entry = &Device.Rebar.Entries[0];
    HOST_CHECK(PciRebarSetSize(&Device, Entry, 10) == STATUS_SUCCESS);
    HOST_CHECK(Config[0x208 / 4] == (10 << 8 | 1 << 5 | 2) && Entry->SizeIndex == 10);
    HOST_CHECK(Device.BarSize[2] == 0xC000000C && Device.BarSize[3] == 0xFFFFFFFF);

    HOST_CHECK(PciRebarSetSize(&Device, Entry, 11) == STATUS_DEVICE_CONFIGURATION_ERROR);
    HOST_CHECK(Entry->SizeIndex == 10 && Writes == 1);

    Config[0x208 / 4] = 7 << 8 | 1 << 5 | 2;
    PciRebarRestore(&Device);
    HOST_CHECK_MSG(PCI_REBAR_CONTROL_SIZE(Config[0x208 / 4]) == 10, "a card that lost power gets its size back");
    Writes = 0;
    PciRebarRestore(&Device);
    HOST_CHECK(Writes == 0);

    Card(&Device);
    Frozen = 1;
    HOST_CHECK(PciRebarSetSize(&Device, Entry, 10) == STATUS_DEVICE_CONFIGURATION_ERROR);
    HOST_CHECK(Entry->SizeIndex == 7 && Device.BarSize[2] == 0xF800000C);

    Card(&Device);
    Entry->Sizes |= 1 << 13;
    HOST_CHECK(PciRebarSetSize(&Device, Entry, 13) == STATUS_SUCCESS);
    HOST_CHECK(Device.BarSize[2] == 0x0000000C && Device.BarSize[3] == 0xFFFFFFFE);
}

static PIO_RESOURCE_DESCRIPTOR Choice(PIO_RESOURCE_LIST List, UCHAR Option, ULONGLONG Minimum, ULONGLONG Maximum, ULONG Length)
{
    PIO_RESOURCE_DESCRIPTOR Descriptor = &List->Descriptors[List->Count++];

    Descriptor->Option = Option;
    Descriptor->Type = CmResourceTypeMemory;
    Descriptor->ShareDisposition = CmResourceShareDeviceExclusive;
    Descriptor->Flags = CM_RESOURCE_MEMORY_PREFETCHABLE;
    Descriptor->u.Memory.Length = Descriptor->u.Memory.Alignment = Length;
    Descriptor->u.Memory.MinimumAddress.QuadPart = Minimum;
    Descriptor->u.Memory.MaximumAddress.QuadPart = Maximum;
    return Descriptor;
}

static VOID Register(PIO_RESOURCE_LIST List, ULONG Bar)
{
    PIO_RESOURCE_DESCRIPTOR Descriptor = &List->Descriptors[List->Count++];

    Descriptor->Type = CmResourceTypeDevicePrivate;
    Descriptor->u.DevicePrivate.Data[0] = 1;
    Descriptor->u.DevicePrivate.Data[1] = Bar;
}

#define WINDOW 0x380000000000ULL

/* Two lists, as for message and line interrupts: BAR 0, then BAR 2 with the address it has and the bridge's window */
static PIO_RESOURCE_REQUIREMENTS_LIST Requirements(ULONGLONG Base, ULONGLONG WindowEnd)
{
    PIO_RESOURCE_REQUIREMENTS_LIST Result = calloc(1, 4096);
    PIO_RESOURCE_LIST List = Result->List;
    ULONG Index;

    Result->AlternativeLists = 2;
    Result->BusNumber = 1;
    for (Index = 0; Index < 2; Index++)
    {
        List->Version = List->Revision = 1;
        Choice(List, IO_RESOURCE_PREFERRED, 0x81000000, 0x8100FFFF, 0x10000);
        Choice(List, IO_RESOURCE_ALTERNATIVE, 0x81000000, 0x811FFFFF, 0x10000);
        Register(List, 0);
        Choice(List, IO_RESOURCE_PREFERRED, Base, Base + 0x7FFFFFF, 0x8000000);
        Choice(List, IO_RESOURCE_ALTERNATIVE, WINDOW, WindowEnd, 0x8000000);
        Register(List, 2);
        List = (PIO_RESOURCE_LIST)(List->Descriptors + List->Count);
    }
    Result->ListSize = (ULONG)((PUCHAR)List - (PUCHAR)Result);
    return Result;
}

static VOID test_requirements(VOID)
{
    PIO_RESOURCE_REQUIREMENTS_LIST Given, Asked;
    PIO_RESOURCE_LIST List;
    PCI_DEVICE Device;
    ULONG Index;

    Card(&Device);
    Given = Requirements(WINDOW, WINDOW + 0x7FFFFFFFF);
    Asked = DxgkRebarCoreEnlarge(Given, &Device.Rebar, 0);
    HOST_CHECK(Asked != NULL && Asked->AlternativeLists == 2 && Asked->BusNumber == 1);
    List = Asked->List;
    for (Index = 0; Index < 2; Index++)
    {
        PIO_RESOURCE_DESCRIPTOR D = List->Descriptors;

        HOST_CHECK(List->Version == 1 && List->Count == 8);
        HOST_CHECK(RtlEqualMemory(D, Given->List[0].Descriptors, 3 * sizeof(*D)));
        HOST_CHECK(D[3].Option == 0 && D[3].u.Memory.Length == 0x40000000 && D[3].u.Memory.MinimumAddress.QuadPart == WINDOW &&
                   D[3].u.Memory.MaximumAddress.QuadPart == WINDOW + 0x3FFFFFFF);
        HOST_CHECK(D[4].Option == IO_RESOURCE_ALTERNATIVE && D[4].u.Memory.Length == 0x40000000 &&
                   D[4].u.Memory.MaximumAddress.QuadPart == WINDOW + 0x7FFFFFFFF && D[4].Flags == CM_RESOURCE_MEMORY_PREFETCHABLE);
        HOST_CHECK(D[5].Option == (IO_RESOURCE_PREFERRED | IO_RESOURCE_ALTERNATIVE) && D[5].u.Memory.Length == 0x8000000);
        HOST_CHECK(D[6].Option == IO_RESOURCE_ALTERNATIVE && D[7].Type == CmResourceTypeDevicePrivate);
        List = (PIO_RESOURCE_LIST)(List->Descriptors + List->Count);
    }
    HOST_CHECK(Asked->ListSize == (ULONG)((PUCHAR)List - (PUCHAR)Asked));
    HOST_CHECK_MSG(DxgkRebarCoreEnlarge(Asked, &Device.Rebar, 0) == NULL, "a list that was enlarged is not enlarged again");

    HOST_CHECK_MSG(DxgkRebarCoreEnlarge(Requirements(WINDOW, WINDOW + 0xFFFFFFF), &Device.Rebar, 0) == NULL, "no size in between");

    Given = Requirements(WINDOW + 0x8000000, WINDOW + 0x7FFFFFFFF);
    Asked = DxgkRebarCoreEnlarge(Given, &Device.Rebar, 0);
    HOST_CHECK(Asked != NULL && Asked->List[0].Count == 7 && Asked->List[0].Descriptors[3].u.Memory.MaximumAddress.QuadPart == WINDOW + 0x7FFFFFFFF);
    HOST_CHECK_MSG(DxgkRebarCoreEnlarge(Given, &Device.Rebar, WINDOW + 0x8001000) == NULL, "the boot screen keeps its address");
    HOST_CHECK(DxgkRebarCoreEnlarge(Given, &Device.Rebar, WINDOW + 0x10000000) != NULL);

    Given = Requirements(WINDOW, WINDOW + 0x7FFFFFFFF);
    Asked = DxgkRebarCoreEnlarge(Given, &Device.Rebar, WINDOW);
    HOST_CHECK(Asked != NULL && Asked->List[0].Count == 7 && Asked->List[0].Descriptors[3].u.Memory.MaximumAddress.QuadPart == WINDOW + 0x3FFFFFFF);

    Device.Rebar.Entries[0].Sizes |= 1ULL << 13;
    Given = Requirements(WINDOW, WINDOW + 0x7FFFFFFFF);
    Asked = DxgkRebarCoreEnlarge(Given, &Device.Rebar, 0);
    HOST_CHECK(Asked != NULL && Asked->List[0].Descriptors[4].Type == CmResourceTypeMemoryLarge &&
               Asked->List[0].Descriptors[4].u.Memory40.Length40 == 0x200000000ULL >> 8);

    Device.Rebar.Entries[0].SizeIndex = 13;
    HOST_CHECK(DxgkRebarCoreEnlarge(Given, &Device.Rebar, 0) == NULL);
}

static VOID test_assigned(VOID)
{
    union
    {
        CM_PARTIAL_RESOURCE_LIST List;
        UCHAR Space[FIELD_OFFSET(CM_PARTIAL_RESOURCE_LIST, PartialDescriptors) + 4 * sizeof(CM_PARTIAL_RESOURCE_DESCRIPTOR)];
    } Raw;
    PCM_PARTIAL_RESOURCE_DESCRIPTOR D = Raw.List.PartialDescriptors;

    RtlZeroMemory(&Raw, sizeof(Raw));
    Raw.List.Count = 4;
    D[0].Type = CmResourceTypeMemory;
    D[0].u.Memory.Length = 0x10000;
    D[1].Type = CmResourceTypeDevicePrivate;
    D[1].u.DevicePrivate.Data[0] = 1;
    D[2].Type = CmResourceTypeMemory;
    D[2].u.Memory.Length = 0x40000000;
    D[3] = D[1];
    D[3].u.DevicePrivate.Data[1] = 2;
    HOST_CHECK(PciRebarAssignedLength(&Raw.List, 0) == 0x10000 && PciRebarAssignedLength(&Raw.List, 2) == 0x40000000);
    HOST_CHECK(PciRebarAssignedLength(&Raw.List, 1) == 0);
}

int main(void)
{
    test_capability();
    test_program();
    test_requirements();
    test_assigned();
    return HOST_CHECK_DONE();
}
