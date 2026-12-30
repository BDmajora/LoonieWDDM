/*
 * PROJECT:     LiberNT WDDM tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Gives the emulated GPU a Resizable BAR and a trace of its configuration space, preloaded into QEMU
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#define _GNU_SOURCE
#include <assert.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define DRIVER_NAME         "testgpu-pcie"
#define PARENT_NAME         "vfio-user-pci"
#define MODULE_INIT_QOM     3
#define CLASS_SCAN          2048
#define DEVICE_SCAN         8192
#define BAR_OFFSET          0x18
#define BAR_INDEX           2
#define BAR_TYPE            0x0C
#define REBAR_OFFSET        0x100
#define REBAR_SIZE          0x0C
#define REBAR_CAPABILITY    0x0015
#define MEGABYTE_SHIFT      20
#define IOMMU_SCAN          0x4000
#define VTD_VERSION         0x10
#define VTD_CACHING_MODE    (1ull << 7)
#define PERMISSION_WRITE    2

typedef struct
{
    const char *Name, *Parent;
    size_t InstanceSize, InstanceAlign;
    void (*InstanceInit)(void *);
    void (*InstancePostInit)(void *);
    void (*InstanceFinalize)(void *);
    bool Abstract;
    size_t ClassSize;
    void (*ClassInit)(void *, const void *);
    void (*ClassBaseInit)(void *, const void *);
    const void *ClassData;
    void *Interfaces;
} QEMU_TYPE;

typedef struct
{
    uint64_t Address, Size;
    uint8_t Type;
    void *Memory, *Space;
} QEMU_BAR;

typedef struct
{
    void *Target;
    uint64_t Address, Translated, Mask;
    int Permission;
    uint32_t Process;
} QEMU_TRANSLATION;

typedef uint32_t (*READ_CONFIG)(void *, uint32_t, int);
typedef void (*WRITE_CONFIG)(void *, uint32_t, uint32_t, int);

static READ_CONFIG ParentRead;
static WRITE_CONFIG ParentWrite;
static void (*SetRegionSize)(void *, uint64_t);
static uint64_t (*GetRegionSize)(void *);
static QEMU_BAR *Bar;
static uint8_t *Mask, *Space;
static uint32_t SizeIndex, SizesMask;
static FILE *Log;
static void *CardSpace;
static struct timespec Started;

static void *Symbol(const char *Name)
{
    void *Address = dlsym(RTLD_DEFAULT, Name);

    if (!Address)
    {
        fprintf(stderr, "pciecard: this QEMU does not export %s\n", Name);
        abort();
    }
    return Address;
}

static bool Load(const void *Address, void *Data, size_t Size)
{
    struct iovec Local = {Data, Size}, Remote = {(void *)Address, Size};

    return process_vm_readv(getpid(), &Local, 1, &Remote, 1, 0) == (ssize_t)Size;
}

static void Note(const char *What, uint32_t Offset, uint32_t Value, int Size)
{
    struct timespec Now;

    if (!Log)
        return;
    clock_gettime(CLOCK_MONOTONIC, &Now);
    fprintf(Log, "%9.4f %s %03x.%d %0*x\n", (double)(Now.tv_sec - Started.tv_sec) + (double)(Now.tv_nsec - Started.tv_nsec) / 1e9,
            What, Offset, Size, Size * 2, Value);
}

static void Resize(uint32_t Index)
{
    uint64_t Size = 1ull << (Index + MEGABYTE_SHIFT), Bits = ~(Size - 1), Value;

    SizeIndex = Index;
    Bar->Size = Size;
    SetRegionSize(Bar->Memory, Size);
    memcpy(Mask + BAR_OFFSET, &Bits, sizeof(Bits));
    memcpy(&Value, Space + BAR_OFFSET, sizeof(Value));
    Value = (Value & Bits) | BAR_TYPE;
    memcpy(Space + BAR_OFFSET, &Value, sizeof(Value));
}

/* QEMU has no headers for devices outside its tree, so the BAR, the configuration space and its write mask are found by their content */
static void Find(uint8_t *Device)
{
    uint8_t Copy[DEVICE_SCAN], Page[64];
    uint64_t Largest = 0, Bits;
    size_t Limit = sizeof(Copy), Offset, Index = 0;
    uint8_t *Pointers[4];

    while (Limit != 0 && !Load(Device, Copy, Limit))
        Limit -= 512;
    for (Offset = 0; Offset + sizeof(QEMU_BAR) <= Limit; Offset += 8)
    {
        QEMU_BAR Candidate;

        memcpy(&Candidate, Copy + Offset, sizeof(Candidate));
        if (Candidate.Type == BAR_TYPE && Candidate.Size >= (1u << MEGABYTE_SHIFT) && !(Candidate.Size & (Candidate.Size - 1)) &&
            Load(Candidate.Memory, Page, sizeof(Page)) && GetRegionSize(Candidate.Memory) == Candidate.Size)
        {
            Bar = (QEMU_BAR *)(Device + Offset);
            Largest = Candidate.Size;
            break;
        }
    }
    Bits = ~(Largest - 1);
    for (Offset = 0; Bar && Offset + sizeof(Pointers) <= Limit; Offset += 8)
    {
        /* config, cmask, wmask, w1cmask */
        memcpy(Pointers, Copy + Offset, sizeof(Pointers));
        if (Load(Pointers[2], Page, sizeof(Page)) && memcmp(Page + BAR_OFFSET, &Bits, sizeof(Bits)) == 0 &&
            Load(Pointers[0], Page, sizeof(Page)) && Page[BAR_OFFSET] == BAR_TYPE)
        {
            Space = Pointers[0];
            Mask = Pointers[2];
            break;
        }
    }
    if (!Bar || !Mask)
    {
        fprintf(stderr, "pciecard: the device of this QEMU has an unknown layout\n");
        abort();
    }
    while ((Largest >> MEGABYTE_SHIFT) >> Index)
        SizesMask |= 1u << Index++;
    Index = getenv("TESTGPU_BAR") ? (size_t)strtoul(getenv("TESTGPU_BAR"), NULL, 0) : 7;
    assert(Index < 28 && (SizesMask & (1u << Index)));
    SizesMask &= ~((1u << Index) - 1);
    if (getenv("TESTGPU_BAR_SIZES"))
        SizesMask &= strtoul(getenv("TESTGPU_BAR_SIZES"), NULL, 0);
    Resize((uint32_t)Index);
}

/* Answers what the IOMMU makes of an address of the card: 16 bytes in, address and write; 16 bytes out, physical address and success */
static void *Translate(void *Listener)
{
    QEMU_TRANSLATION (*GetEntry)(void *, uint64_t, bool, uint64_t) = Symbol("address_space_get_iotlb_entry");
    int Socket;

    ((void (*)(void))Symbol("rcu_register_thread"))();
    Socket = accept((int)(intptr_t)Listener, NULL, NULL);
    for (;;)
    {
        QEMU_TRANSLATION Entry;
        uint64_t Data[2];

        if (recv(Socket, Data, sizeof(Data), MSG_WAITALL) != (ssize_t)sizeof(Data))
            break;
        Entry = GetEntry(CardSpace, Data[0], Data[1] != 0, 0);
        Data[1] = (Entry.Permission & (Data[1] ? PERMISSION_WRITE : 1)) != 0;
        Data[0] = Entry.Translated | (Data[0] & Entry.Mask);
        if (send(Socket, Data, sizeof(Data), MSG_NOSIGNAL) != (ssize_t)sizeof(Data))
            break;
    }
    close(Socket);
    return NULL;
}

/* TESTGPU_IOMMU=<socket> answers the card's translations there. QEMU accepts this card only behind an IOMMU in caching mode,
   and Windows 11 translates no DMA with such an IOMMU, so the bit is not shown to the guest */
static void ServeIommu(void *Device)
{
    static bool Serving;
    struct sockaddr_un Address = {.sun_family = AF_UNIX};
    uint8_t *Iommu = ((void *(*)(void))Symbol("x86_iommu_get_default"))();
    uint64_t Capabilities;
    uint32_t Version;
    pthread_t Thread;
    size_t Offset;
    int Listener;

    if (!getenv("TESTGPU_IOMMU") || !Iommu)
        return;
    for (Offset = 0; Offset < IOMMU_SCAN; Offset += 8)
    {
        uint64_t Extended;

        if (!Load(Iommu + Offset, &Version, 4) || Version != VTD_VERSION)
            continue;
        if (Load(Iommu + Offset + 8, &Capabilities, 8) && Load(Iommu + Offset + 16, &Extended, 8) && Capabilities >> 32 != 0 && Extended != 0 &&
            (Capabilities & VTD_CACHING_MODE))
        {
            Capabilities &= ~VTD_CACHING_MODE;
            memcpy(Iommu + Offset + 8, &Capabilities, 8);
            Note("caching mode hidden", (uint32_t)Offset, (uint32_t)Capabilities, 4);
        }
    }
    if (Serving)
        return;
    Serving = true;
    CardSpace = ((void *(*)(void *))Symbol("pci_device_iommu_address_space"))(Device);
    strncpy(Address.sun_path, getenv("TESTGPU_IOMMU"), sizeof(Address.sun_path) - 1);
    Listener = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (Listener < 0 || bind(Listener, (struct sockaddr *)&Address, sizeof(Address)) != 0 || listen(Listener, 1) != 0 ||
        pthread_create(&Thread, NULL, Translate, (void *)(intptr_t)Listener) != 0)
    {
        perror(Address.sun_path);
        abort();
    }
}

static uint32_t RebarRegister(uint32_t Offset)
{
    switch (Offset)
    {
        case 0: return REBAR_CAPABILITY | 1 << 16;
        case 4: return SizesMask << 4;
        case 8: return BAR_INDEX | 1 << 5 | SizeIndex << 8;
    }
    return 0;
}

/* TESTGPU_LOSE_SETTINGS=1: what the firmware set in the PCI Express controls and the BARs is gone after D3, as without No_Soft_Reset */
#define POWER_STATE_OFFSET 0x44

static struct { uint32_t Offset, Firmware, Default, Value; } Settings[] =
{
    {0x78, 0x5936, 0x2810, 0x5936}, {0x80, 0x0140, 0x0000, 0x0140}, {0x98, 0x0406, 0x0000, 0x0406}, {0xA0, 0x0003, 0x0004, 0x0003},
};

static int Setting(uint32_t Offset)
{
    int Index;

    for (Index = 0; getenv("TESTGPU_LOSE_SETTINGS") && Index < 4; Index++)
    {
        if (Offset == Settings[Index].Offset)
            return Index;
    }
    return -1;
}

static void LoseSettings(void *Device)
{
    uint32_t Offset;
    int Index;

    for (Index = 0; Index < 4; Index++)
        Settings[Index].Value = Settings[Index].Default;
    ParentWrite(Device, 0x04, 0, 2);
    for (Offset = 0x10; Offset < 0x28; Offset += 4)
        ParentWrite(Device, Offset, 0, 4);
    Note("lost", POWER_STATE_OFFSET, 0, 2);
}

static uint32_t ReadConfig(void *Device, uint32_t Offset, int Size)
{
    uint32_t Value;

    if (!Bar)
        Find(Device);
    if (Offset == 0)
        ServeIommu(Device);
    if (!getenv("TESTGPU_NO_REBAR") && Offset >= REBAR_OFFSET && Offset < REBAR_OFFSET + REBAR_SIZE)
    {
        Value = RebarRegister((Offset - REBAR_OFFSET) & ~3u) >> (Offset & 3) * 8;
        if (Size < 4)
            Value &= (1u << Size * 8) - 1;
    }
    else
    {
        Value = ParentRead(Device, Offset, Size);
        if (Size >= 2 && Setting(Offset) >= 0)
            Value = (Size == 4 ? Value & 0xFFFF0000 : 0) | Settings[Setting(Offset)].Value;
    }
    if (Offset >= 0x40)
        Note("r", Offset, Value, Size);
    return Value;
}

static void WriteConfig(void *Device, uint32_t Offset, uint32_t Value, int Size)
{
    uint32_t Control = REBAR_OFFSET + 8;

    if (!Bar)
        Find(Device);
    Note("w", Offset, Value, Size);
    if (!getenv("TESTGPU_NO_REBAR") && Offset >= REBAR_OFFSET && Offset < REBAR_OFFSET + REBAR_SIZE)
    {
        if (Offset <= Control + 1 && Offset + (uint32_t)Size > Control + 1)
        {
            uint32_t Index = Value >> (Control + 1 - Offset) * 8 & 0x3F;

            if (Index != SizeIndex && Index < 28 && (SizesMask & (1u << Index)))
            {
                if (Space[4] & 2)
                    Note("resized while decoding", Offset, Value, Size);
                Resize(Index);
            }
        }
        return;
    }
    if (Size >= 2 && Setting(Offset) >= 0)
        Settings[Setting(Offset)].Value = Value & 0xFFFF;
    if (Offset == POWER_STATE_OFFSET && getenv("TESTGPU_LOSE_SETTINGS") && (Value & 3) == 0 && (ParentRead(Device, Offset, 2) & 3) == 3)
    {
        ParentWrite(Device, Offset, Value, Size);
        LoseSettings(Device);
        return;
    }
    ParentWrite(Device, Offset, Value, Size);
}

static void InitializeClass(void *Class, const void *Data)
{
    void **Slots = Class;
    size_t Index;
    unsigned Found = 0;

    (void)Data;
    ParentRead = (READ_CONFIG)Symbol("vfio_pci_read_config");
    ParentWrite = (WRITE_CONFIG)Symbol("vfio_pci_write_config");
    SetRegionSize = (void (*)(void *, uint64_t))Symbol("memory_region_set_size");
    GetRegionSize = (uint64_t (*)(void *))Symbol("memory_region_size");
    for (Index = 0; Index < CLASS_SCAN / sizeof(void *) && Found != 3; Index++)
    {
        void *Value;

        if (!Load(&Slots[Index], &Value, sizeof(Value)))
            break;
        if (Value == (void *)ParentRead)
        {
            Slots[Index] = (void *)ReadConfig;
            Found |= 1;
        }
        else if (Value == (void *)ParentWrite)
        {
            Slots[Index] = (void *)WriteConfig;
            Found |= 2;
        }
    }
    if (Found != 3)
    {
        fprintf(stderr, "pciecard: the class of this QEMU has an unknown layout\n");
        abort();
    }
}

static void RegisterType(void)
{
    static const QEMU_TYPE Type = {.Name = DRIVER_NAME, .Parent = PARENT_NAME, .ClassInit = InitializeClass};

    ((void *(*)(const QEMU_TYPE *))Symbol("type_register_static"))(&Type);
}

__attribute__((constructor)) static void Start(void)
{
    if (!dlsym(RTLD_DEFAULT, "register_module_init"))
        return;
    clock_gettime(CLOCK_MONOTONIC, &Started);
    if (getenv("TESTGPU_CONFIG_LOG"))
    {
        Log = fopen(getenv("TESTGPU_CONFIG_LOG"), "w");
        if (Log)
            setvbuf(Log, NULL, _IOLBF, 0);
    }
    ((void (*)(void (*)(void), int))Symbol("register_module_init"))(RegisterType, MODULE_INIT_QOM);
}
