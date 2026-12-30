/*
 * PROJECT:     LiberNT WDDM tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Emulated GPU served to QEMU's vfio-user-pci device over a UNIX socket
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <linux/vfio.h>
#include <poll.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "../testgpu.h"

_Static_assert(TESTGPU_MESSAGES == 4, "MessageFds starts with one -1 for each");

#define CONFIG_SIZE         4096
#define LEGACY_CONFIG_SIZE  256
#define EXPRESS_OFFSET      0x70
#define MSI_OFFSET          0x50
#define MSIX_OFFSET         0xB0
#define POWER_OFFSET        0x40
#define MAX_MESSAGE         (1 << 20)
#define MAX_MAPPINGS        8192
#define MAX_FDS             8
#define NANOSECONDS         1000000000ull
#define BLANK_LINES(Height) ((Height) / 20 + 1)

enum
{
    CommandVersion = 1,
    CommandDmaMap,
    CommandDmaUnmap,
    CommandGetInfo,
    CommandGetRegionInfo,
    CommandGetRegionIoFds,
    CommandGetIrqInfo,
    CommandSetIrqs,
    CommandRegionRead,
    CommandRegionWrite,
    CommandReset = 13,
    CommandRegionWriteMulti = 15
};

#define MESSAGE_REPLY       0x01
#define MESSAGE_NO_REPLY    0x10
#define MESSAGE_ERROR       0x20

typedef struct
{
    uint16_t Id;
    uint16_t Command;
    uint32_t Size;
    uint32_t Flags;
    uint32_t Error;
} MESSAGE_HEADER;

typedef struct
{
    uint32_t ArgSize;
    uint32_t Flags;
    uint64_t Offset;
    uint64_t Address;
    uint64_t Size;
} DMA_MAP;

typedef struct
{
    uint32_t ArgSize;
    uint32_t Flags;
    uint64_t Address;
    uint64_t Size;
} DMA_UNMAP;

typedef struct
{
    uint64_t Offset;
    uint32_t Region;
    uint32_t Count;
} REGION_ACCESS;

typedef struct
{
    uint64_t Address;
    uint64_t Size;
    uint8_t *Memory;
} MAPPING;

typedef struct
{
    uint32_t Enable;
    uint32_t Address;
    uint32_t Pitch;
    uint32_t Pixel;
    uint32_t Source;
    uint32_t Position;
    uint32_t Size;
    uint64_t PresentId;
} PLANE;

typedef struct
{
    uint32_t Control;
    uint32_t Width;
    uint32_t Height;
    uint32_t Refresh;
    uint32_t ActiveWidth;
    uint32_t ActiveHeight;
    uint32_t ActiveRefresh;
    uint32_t VBlanks;
    uint32_t ManualLine;
    uint32_t Connected;
    PLANE Staged[TESTGPU_PLANES];
    PLANE Pending[TESTGPU_PLANES];
    PLANE Scanned[TESTGPU_PLANES];
    bool FlipArmed;
    uint32_t FlipDelay;
    uint32_t Armed;
    uint32_t Latched;
    uint32_t Overtaken;
    uint32_t Discarded;
    uint32_t DropVsync;
    uint32_t DropImmediate;
    uint32_t Delay;
    uint32_t LoseVBlanks;
    uint32_t AutoStep;
    uint32_t LatchSelected;
    uint32_t LatchBlanks[TESTGPU_LATCH_HISTORY];
    bool StepDue;
    uint64_t LastVBlank;
    int Timer;
} HEAD;

typedef struct
{
    uint64_t Address;
    uint64_t Root;
    uint32_t Length;
    uint32_t Position;
    uint32_t Fence;
} SUBMISSION;

/* A translation stays cached until a flush, whatever happens to the page tables */
typedef struct
{
    uint64_t Root;
    uint64_t Page;
    uint64_t Entry;
} TRANSLATION;

typedef struct
{
    uint64_t Address;
    uint64_t Root;
    uint32_t Length;
    uint32_t Fence;
    SUBMISSION Queue[TESTGPU_ENGINE_QUEUE];
    uint32_t QueueHead;
    uint32_t Queued;
    uint32_t Completed;
    uint32_t Preempted;
    uint32_t State;
    uint32_t Gates;
    uint32_t Refused;
    uint32_t LosePreempt;
    uint32_t Hang;
    uint64_t FaultAddress;
    uint32_t FaultCause;
} ENGINE;

static uint8_t Config[CONFIG_SIZE];
static uint32_t ConfigSize = LEGACY_CONFIG_SIZE;
static uint64_t VramSize = TESTGPU_VRAM_SIZE;
static uint8_t *Vram;
static int VramFd = -1;
static MAPPING Mappings[MAX_MAPPINGS];
static const char *IommuSocket;
static uint8_t *Ram;
static uint64_t RamSize;
static unsigned Remapped;
static uint32_t Aperture[TESTGPU_APERTURE_SIZE / TESTGPU_PAGE_SIZE], ApertureIndex;
static unsigned MappingCount;
static int MessageFds[TESTGPU_MESSAGES] = {-1, -1, -1, -1};
static uint32_t Messages, Synchronized;
static const char *CallName(uint32_t Call)
{
    static const char *const Names[] =
    {
        "None",
#define TESTGPU_CALL_NAME(Name) #Name,
        TESTGPU_DDI_LIST(TESTGPU_CALL_NAME)
#undef TESTGPU_CALL_NAME
    };

    return Call < sizeof(Names) / sizeof(Names[0]) ? Names[Call] : "?";
}

static uint32_t IrqStatus, IrqEnable, Scratch, Sequence, LogArgument[14];
static uint32_t StopLeft = TESTGPU_ALWAYS, StopHeads = TESTGPU_ALWAYS, Window;
static unsigned LogArguments;
static HEAD Heads[TESTGPU_HEADS];
static ENGINE Engines[TESTGPU_ENGINES];
static TRANSLATION Translations[4096];
static FILE *TraceFile;
static uint64_t Started;

static uint64_t Now(void)
{
    struct timespec Time;

    clock_gettime(CLOCK_MONOTONIC, &Time);
    return Time.tv_sec * NANOSECONDS + Time.tv_nsec;
}

static void __attribute__((format(printf, 1, 2))) Trace(const char *Format, ...)
{
    va_list Arguments;

    Sequence++;
    if (!TraceFile)
        return;
    fprintf(TraceFile, "%u %.6f ", Sequence, (Now() - Started) / 1e9);
    va_start(Arguments, Format);
    vfprintf(TraceFile, Format, Arguments);
    va_end(Arguments);
    fputc('\n', TraceFile);
}

static bool Consume(uint32_t *Count)
{
    if (*Count == 0)
        return false;
    if (*Count != TESTGPU_ALWAYS)
        (*Count)--;
    return true;
}

static uint32_t ConnectedMessages(void)
{
    uint32_t Connected = 0;
    unsigned Index;

    for (Index = 0; Index < TESTGPU_MESSAGES; Index++)
        Connected |= (uint32_t)(MessageFds[Index] >= 0) << Index;
    return Connected;
}

/* Bits that were pending and enabled already have had their message */
static void SignalMessages(uint32_t Before)
{
    uint32_t Active = IrqStatus & IrqEnable, Bits;
    uint64_t One = 1;
    unsigned Index;

    for (Index = 0; Index < (Messages ? Messages : 1); Index++)
    {
        Bits = Messages ? TESTGPU_MESSAGE_BITS(Index) : TESTGPU_ALWAYS;
        if ((Active & Bits) && !(Before & Bits) && MessageFds[Index] >= 0 &&
            write(MessageFds[Index], &One, sizeof(One)) != sizeof(One))
        {
            Trace("message %u lost", Index);
        }
    }
}

static void RaiseIrq(uint32_t Bits)
{
    uint32_t Before = IrqStatus & IrqEnable;

    IrqStatus |= Bits;
    SignalMessages(Before);
}

static void SetTimer(HEAD *Head)
{
    struct itimerspec Time = {0};
    uint64_t Period;

    if ((Head->Control & TESTGPU_CONTROL_ENABLE) && Head->ActiveRefresh != 0 &&
        (!(Head->Control & TESTGPU_CONTROL_MANUAL) || Head->StepDue))
    {
        Period = NANOSECONDS * 1000 / Head->ActiveRefresh;
        assert(Period != 0);
        Time.it_value.tv_sec = Period / NANOSECONDS;
        Time.it_value.tv_nsec = Period % NANOSECONDS;
        if (!(Head->Control & TESTGPU_CONTROL_MANUAL))
            Time.it_interval = Time.it_value;
    }
    if (timerfd_settime(Head->Timer, 0, &Time, NULL) != 0)
        abort();
}

static void Latch(unsigned Index, const PLANE *Planes, const char *How)
{
    HEAD *Head = &Heads[Index];

    memcpy(Head->Scanned, Planes, sizeof(Head->Scanned));
    Head->Latched++;
    Head->LatchBlanks[Head->Latched % TESTGPU_LATCH_HISTORY] = Head->VBlanks;
    Trace("head %u latch %s address %08x present %llu", Index, How, Head->Scanned[0].Address,
          (unsigned long long)Head->Scanned[0].PresentId);
}

static void VBlank(unsigned Index)
{
    HEAD *Head = &Heads[Index];

    if (!(Head->Control & TESTGPU_CONTROL_ENABLE))
        return;
    Head->VBlanks++;
    Head->StepDue = false;
    Head->LastVBlank = Now();
    if (Head->FlipArmed)
    {
        if (Head->FlipDelay != 0)
        {
            Head->FlipDelay--;
        }
        else
        {
            Head->FlipArmed = false;
            if (Consume(&Head->DropVsync))
                Trace("head %u drop vsync address %08x", Index, Head->Pending[0].Address);
            else
                Latch(Index, Head->Pending, "vsync");
        }
    }
    if (Consume(&Head->LoseVBlanks))
        Trace("head %u vblank %u lost", Index, Head->VBlanks);
    else
        RaiseIrq(TESTGPU_IRQ_VBLANK(Index));
}

static void Flip(unsigned Index, uint32_t Flags)
{
    HEAD *Head = &Heads[Index];

    Head->Armed++;
    Trace("head %u flip %s address %08x present %llu", Index, (Flags & TESTGPU_FLIP_IMMEDIATE) ? "immediate" : "vsync",
          Head->Staged[0].Address, (unsigned long long)Head->Staged[0].PresentId);
    if (Head->FlipArmed)
    {
        Head->Overtaken++;
        Head->FlipArmed = false;
    }
    if (Flags & TESTGPU_FLIP_IMMEDIATE)
    {
        if (Consume(&Head->DropImmediate))
            Trace("head %u drop immediate address %08x", Index, Head->Staged[0].Address);
        else
            Latch(Index, Head->Staged, "immediate");
        return;
    }
    memcpy(Head->Pending, Head->Staged, sizeof(Head->Pending));
    Head->FlipDelay = Head->Delay;
    Head->FlipArmed = true;
    if ((Head->Control & TESTGPU_CONTROL_MANUAL) && Consume(&Head->AutoStep))
    {
        Head->StepDue = true;
        SetTimer(Head);
    }
}

static void CommitMode(unsigned Index)
{
    HEAD *Head = &Heads[Index];

    if (Head->FlipArmed)
    {
        Head->FlipArmed = false;
        Head->Discarded++;
        Trace("head %u mode set discards flip address %08x", Index, Head->Pending[0].Address);
    }
    Head->ActiveWidth = Head->Width;
    Head->ActiveHeight = Head->Height;
    Head->ActiveRefresh = Head->Refresh;
    Head->LastVBlank = Now();
    Trace("head %u mode %ux%u %u mHz", Index, Head->ActiveWidth, Head->ActiveHeight, Head->ActiveRefresh);
    SetTimer(Head);
}

static uint32_t ScanLine(const HEAD *Head, bool *InVBlank)
{
    uint64_t Period, Since;
    uint32_t Blank = BLANK_LINES(Head->ActiveHeight), Line;

    *InVBlank = false;
    if (!(Head->Control & TESTGPU_CONTROL_ENABLE) || Head->ActiveRefresh == 0 || Head->ActiveHeight == 0)
        return 0;
    if (Head->Control & TESTGPU_CONTROL_MANUAL)
    {
        *InVBlank = Head->ManualLine >= Head->ActiveHeight;
        return Head->ManualLine;
    }
    Period = NANOSECONDS * 1000 / Head->ActiveRefresh;
    Since = (Now() - Head->LastVBlank) % Period;
    Line = (uint32_t)(Since * (Head->ActiveHeight + Blank) / Period);
    if (Line < Blank)
    {
        *InVBlank = true;
        return Head->ActiveHeight + Line;
    }
    return Line - Blank;
}

static uint32_t Crc(uint32_t Value, const uint8_t *Data, size_t Length)
{
    static uint32_t Table[256];
    uint32_t Entry;
    unsigned Index, Bit;

    if (Table[1] == 0)
    {
        for (Index = 0; Index < 256; Index++)
        {
            Entry = Index;
            for (Bit = 0; Bit < 8; Bit++)
                Entry = (Entry >> 1) ^ ((Entry & 1) ? 0xEDB88320 : 0);
            Table[Index] = Entry;
        }
    }
    Value = ~Value;
    while (Length--)
        Value = Table[(Value ^ *Data++) & 0xFF] ^ (Value >> 8);
    return ~Value;
}

static uint32_t PixelSize(const PLANE *Plane)
{
    return Plane->Pixel == 8 ? 8 : 4;
}

static uint64_t MiddlePixel(const HEAD *Head)
{
    const PLANE *Plane = &Head->Scanned[0];
    uint32_t X = (Plane->Source & 0xFFFF) + (Plane->Size & 0xFFFF) / 2, Y = (Plane->Source >> 16) + (Plane->Size >> 16) / 2;
    uint64_t Offset = Plane->Address + (uint64_t)Plane->Pitch * Y + (uint64_t)X * PixelSize(Plane), Value = 0;

    if (Plane->Enable && Offset + PixelSize(Plane) <= TESTGPU_VRAM_SIZE)
        memcpy(&Value, Vram + Offset, PixelSize(Plane));
    return Value;
}

static uint32_t ScreenCrc(const HEAD *Head)
{
    const uint32_t Pixel = PixelSize(&Head->Scanned[0]);
    size_t Size = (size_t)Head->ActiveWidth * Head->ActiveHeight * Pixel;
    uint32_t Row, Width, Height, Left, Top, Value;
    uint8_t *Screen;
    unsigned Index;

    if (!(Head->Control & TESTGPU_CONTROL_ENABLE) || Size == 0 || Size > TESTGPU_VRAM_SIZE)
        return 0;
    Screen = calloc(1, Size);
    if (!Screen)
        return 0;
    for (Index = 0; (Head->Control & TESTGPU_CONTROL_VISIBLE) && Index < TESTGPU_PLANES; Index++)
    {
        const PLANE *Plane = &Head->Scanned[Index];

        Left = Plane->Position & 0xFFFF;
        Top = Plane->Position >> 16;
        if (!Plane->Enable || PixelSize(Plane) != Pixel || Left >= Head->ActiveWidth || Top >= Head->ActiveHeight)
            continue;
        Width = Plane->Size & 0xFFFF;
        Height = Plane->Size >> 16;
        if (Width > Head->ActiveWidth - Left)
            Width = Head->ActiveWidth - Left;
        if (Height > Head->ActiveHeight - Top)
            Height = Head->ActiveHeight - Top;
        for (Row = 0; Row < Height; Row++)
        {
            uint64_t Offset = Plane->Address + (uint64_t)Plane->Pitch * ((Plane->Source >> 16) + Row) +
                              (uint64_t)(Plane->Source & 0xFFFF) * Pixel;

            if (Offset + (uint64_t)Width * Pixel > TESTGPU_VRAM_SIZE)
                break;
            memcpy(Screen + ((size_t)(Top + Row) * Head->ActiveWidth + Left) * Pixel, Vram + Offset, (size_t)Width * Pixel);
        }
    }
    Value = Crc(0, Screen, Size);
    free(Screen);
    return Value;
}

/* TESTGPU_IOMMU=<socket> asks pciecard.c there what the IOMMU makes of each page */
static bool Translate(uint64_t *Address, bool Write)
{
    static int Socket = -1;
    struct sockaddr_un Name = {.sun_family = AF_UNIX};
    uint64_t Data[2] = {*Address, Write};

    if (Socket < 0)
    {
        strncpy(Name.sun_path, IommuSocket, sizeof(Name.sun_path) - 1);
        Socket = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (Socket < 0 || connect(Socket, (struct sockaddr *)&Name, sizeof(Name)) != 0)
        {
            perror(IommuSocket);
            exit(1);
        }
    }
    if (send(Socket, Data, sizeof(Data), MSG_NOSIGNAL) != (ssize_t)sizeof(Data) ||
        recv(Socket, Data, sizeof(Data), MSG_WAITALL) != (ssize_t)sizeof(Data))
    {
        return false;
    }
    if (Data[1] && *Address != Data[0] && Remapped++ < 64)
        Trace("remapped %llx to %llx", (unsigned long long)*Address, (unsigned long long)Data[0]);
    if (!Data[1])
        Trace("iommu refuses %s %llx", Write ? "write" : "read", (unsigned long long)*Address);
    *Address = Data[0];
    return Data[1] != 0;
}

static uint8_t *Resolve(uint64_t Address, uint64_t Length, bool Write)
{
    unsigned Index;

    if (Address & TESTGPU_ADDRESS_VRAM)
    {
        Address &= ~TESTGPU_ADDRESS_VRAM;
        if (Address > TESTGPU_VRAM_SIZE || Length > TESTGPU_VRAM_SIZE - Address)
            return NULL;
        return Vram + Address;
    }
    if (Address & TESTGPU_ADDRESS_APERTURE)
    {
        Address &= ~TESTGPU_ADDRESS_APERTURE;
        if (Address >= TESTGPU_APERTURE_SIZE || Length > TESTGPU_PAGE_SIZE - Address % TESTGPU_PAGE_SIZE ||
            Aperture[Address / TESTGPU_PAGE_SIZE] == 0)
        {
            return NULL;
        }
        Address = (uint64_t)Aperture[Address / TESTGPU_PAGE_SIZE] * TESTGPU_PAGE_SIZE + Address % TESTGPU_PAGE_SIZE;
    }
    if (IommuSocket)
    {
        if (Length > TESTGPU_PAGE_SIZE - Address % TESTGPU_PAGE_SIZE || !Translate(&Address, Write))
            return NULL;
        /* A q35 machine has at most the first 2 GB of its memory below 4 GB */
        if (Address >= 1ull << 32)
            Address -= (1ull << 32) - (RamSize < 1ull << 31 ? RamSize : 1ull << 31);
        return Ram && Address < RamSize ? Ram + Address : NULL;
    }
    for (Index = 0; Index < MappingCount; Index++)
    {
        const MAPPING *Mapping = &Mappings[Index];

        if (Mapping->Memory && Address >= Mapping->Address && Address - Mapping->Address < Mapping->Size &&
            Length <= Mapping->Size - (Address - Mapping->Address))
        {
            return Mapping->Memory + (Address - Mapping->Address);
        }
    }
    return NULL;
}

static void FlushTranslations(uint64_t Root)
{
    unsigned Index;

    for (Index = 0; Index < sizeof(Translations) / sizeof(Translations[0]); Index++)
    {
        if (Root == 0 || Translations[Index].Root == Root)
            Translations[Index].Root = 0;
    }
}

static bool EngineFault(ENGINE *Engine, uint64_t Address, uint32_t Cause)
{
    Engine->FaultAddress = Address;
    Engine->FaultCause = Cause;
    Engine->State = TESTGPU_STATE_FAULTED;
    return false;
}

static uint64_t WalkTables(uint64_t Root, uint64_t Address)
{
    uint64_t Entry = Root & TESTGPU_ENTRY_ADDRESS;
    const uint8_t *Table;
    unsigned Level;

    if (Address >> TESTGPU_VIRTUAL_BITS)
        return 0;
    for (Level = TESTGPU_TABLE_LEVELS; Level-- > 0;)
    {
        Table = Resolve(Entry & TESTGPU_ENTRY_ADDRESS, TESTGPU_PAGE_SIZE, false);
        if (!Table)
            return 0;
        memcpy(&Entry, Table + (Address >> (TESTGPU_PAGE_SHIFT + Level * TESTGPU_TABLE_BITS)) % TESTGPU_TABLE_ENTRIES * sizeof(Entry),
               sizeof(Entry));
        if (!(Entry & (TESTGPU_ENTRY_VALID | TESTGPU_ENTRY_ZERO)))
            return 0;
        if (Entry & TESTGPU_ENTRY_ZERO)
            break;
    }
    return Entry;
}

static uint8_t *Access(ENGINE *Engine, uint64_t Root, uint64_t Address, uint32_t *Length, bool Write)
{
    static uint8_t Zeroes[TESTGPU_PAGE_SIZE], Discarded[TESTGPU_PAGE_SIZE];
    uint32_t Offset = Address % TESTGPU_PAGE_SIZE;
    uint64_t Page = Address >> TESTGPU_PAGE_SHIFT;
    TRANSLATION *Cached;
    uint8_t *Memory;

    if (Root == 0)
    {
        if ((IommuSocket || (Address & TESTGPU_ADDRESS_APERTURE)) && *Length > TESTGPU_PAGE_SIZE - Offset)
            *Length = TESTGPU_PAGE_SIZE - Offset;
        Memory = Resolve(Address, *Length, Write);
        if (!Memory)
            EngineFault(Engine, Address, TESTGPU_FAULT_ADDRESS);
        return Memory;
    }
    if (*Length > TESTGPU_PAGE_SIZE - Offset)
        *Length = TESTGPU_PAGE_SIZE - Offset;
    Cached = &Translations[(Page ^ Root >> TESTGPU_PAGE_SHIFT) % (sizeof(Translations) / sizeof(Translations[0]))];
    if (Cached->Root != Root || Cached->Page != Page)
    {
        uint64_t Entry = WalkTables(Root, Address);

        if (Entry == 0)
        {
            EngineFault(Engine, Address, TESTGPU_FAULT_NOT_MAPPED);
            return NULL;
        }
        Cached->Root = Root;
        Cached->Page = Page;
        Cached->Entry = Entry;
    }
    if (Cached->Entry & TESTGPU_ENTRY_ZERO)
        return (Write ? Discarded : Zeroes) + Offset;
    if (Write && (Cached->Entry & TESTGPU_ENTRY_READ_ONLY))
    {
        EngineFault(Engine, Address, TESTGPU_FAULT_READ_ONLY);
        return NULL;
    }
    Memory = Resolve(Cached->Entry & TESTGPU_ENTRY_ADDRESS, TESTGPU_PAGE_SIZE, Write);
    if (!Memory)
    {
        EngineFault(Engine, Address, TESTGPU_FAULT_ADDRESS);
        return NULL;
    }
    return Memory + Offset;
}

static bool FillMemory(ENGINE *Engine, uint64_t Root, uint64_t Address, uint32_t Length, uint32_t Value)
{
    uint32_t Part, Position;
    uint8_t *Target;

    for (; Length != 0; Address += Part, Length -= Part)
    {
        Part = Length;
        Target = Access(Engine, Root, Address, &Part, true);
        if (!Target)
            return false;
        for (Position = 0; Position < Part; Position += 4)
            memcpy(Target + Position, &Value, 4);
    }
    return true;
}

static bool CopyMemory(ENGINE *Engine, uint64_t Root, uint64_t To, uint64_t From, uint32_t Length)
{
    uint32_t Part;
    uint8_t *Target, *Source;

    for (; Length != 0; To += Part, From += Part, Length -= Part)
    {
        Part = Length;
        Source = Access(Engine, Root, From, &Part, false);
        if (!Source)
            return false;
        Target = Access(Engine, Root, To, &Part, true);
        if (!Target)
            return false;
        memmove(Target, Source, Part);
    }
    return true;
}

static bool WriteEntries(ENGINE *Engine, uint64_t Root, const TESTGPU_COMMAND *Command)
{
    uint64_t Value = Command->Source;
    uint32_t Position, Part;
    uint8_t *Target;

    for (Position = 0; Position < Command->Length; Position += sizeof(Value), Value += Command->SourcePitch)
    {
        Part = sizeof(Value);
        Target = Access(Engine, Root, Command->Target + Position, &Part, true);
        if (!Target)
            return false;
        memcpy(Target, &Value, sizeof(Value));
    }
    return true;
}

static bool Execute(ENGINE *Engine, unsigned Index, uint64_t Root, const TESTGPU_COMMAND *Command)
{
    uint32_t Row, Pixel, Rows = Command->Rows ? Command->Rows : 1;
    uint64_t Target = Command->Target, Source = Command->Source;

    if (Command->Operation & TESTGPU_CMD_PHYSICAL)
        Root = 0;
    switch (Command->Operation & ~TESTGPU_CMD_PHYSICAL)
    {
        case TESTGPU_CMD_NOP:
            return true;

        case TESTGPU_CMD_GATE:
            if (Consume(&Engine->Gates))
                return true;
            if (Engine->State != TESTGPU_STATE_GATED)
                Trace("engine %u waits at a gate", Index);
            Engine->State = TESTGPU_STATE_GATED;
            return false;

        case TESTGPU_CMD_FILL:
        case TESTGPU_CMD_WRITE:
            if ((Command->Length & 3) || (Root != 0 && (Target & 3)))
                return EngineFault(Engine, Target, TESTGPU_FAULT_COMMAND);
            for (Row = 0; Row < Rows; Row++, Target += Command->TargetPitch)
            {
                if (!FillMemory(Engine, Root, Target, Command->Length, Command->Value))
                    return false;
            }
            return true;

        case TESTGPU_CMD_COPY:
            for (Row = 0; Row < Rows; Row++, Target += Command->TargetPitch, Source += Command->SourcePitch)
            {
                if (!CopyMemory(Engine, Root, Target, Source, Command->Length))
                    return false;
            }
            return true;

        case TESTGPU_CMD_TURN:
            for (Row = 0; Row < Rows; Row++, Target += (int64_t)(int32_t)Command->TargetPitch, Source += Command->SourcePitch)
            {
                for (Pixel = 0; Pixel < Command->Length / 4; Pixel++)
                {
                    if (!CopyMemory(Engine, Root, Target + (int64_t)Pixel * (int32_t)Command->TargetStep, Source + Pixel * 4, 4))
                        return false;
                }
            }
            return true;

        case TESTGPU_CMD_ENTRIES:
            if ((Command->Length & 7) || (Target & 7))
                return EngineFault(Engine, Target, TESTGPU_FAULT_COMMAND);
            return WriteEntries(Engine, Root, Command);

        case TESTGPU_CMD_FLUSH:
            FlushTranslations(Source);
            return true;
    }
    return EngineFault(Engine, Target, TESTGPU_FAULT_COMMAND);
}

static bool FetchCommand(ENGINE *Engine, const SUBMISSION *Current, TESTGPU_COMMAND *Command)
{
    uint32_t Position, Part;
    const uint8_t *Memory;

    for (Position = 0; Position < sizeof(*Command); Position += Part)
    {
        Part = sizeof(*Command) - Position;
        Memory = Access(Engine, Current->Root, Current->Address + Current->Position + Position, &Part, false);
        if (!Memory)
            return false;
        memcpy((uint8_t *)Command + Position, Memory, Part);
    }
    return true;
}

static void RunEngine(unsigned Index)
{
    ENGINE *Engine = &Engines[Index];

    while (Engine->Queued != 0 && Engine->State != TESTGPU_STATE_HUNG && Engine->State != TESTGPU_STATE_FAULTED)
    {
        SUBMISSION *Current = &Engine->Queue[Engine->QueueHead];

        if (Current->Position == 0 && Engine->State != TESTGPU_STATE_GATED && Consume(&Engine->Hang))
        {
            Engine->State = TESTGPU_STATE_HUNG;
            Trace("engine %u hangs at fence %u", Index, Current->Fence);
            return;
        }
        while (Current->Position < Current->Length)
        {
            TESTGPU_COMMAND Command;

            if (FetchCommand(Engine, Current, &Command) && Execute(Engine, Index, Current->Root, &Command))
            {
                Engine->State = TESTGPU_STATE_IDLE;
                Current->Position += sizeof(Command);
                continue;
            }
            if (Engine->State == TESTGPU_STATE_FAULTED)
            {
                Trace("engine %u fault address %llx fence %u cause %u root %llx", Index, (unsigned long long)Engine->FaultAddress,
                      Current->Fence, Engine->FaultCause, (unsigned long long)Current->Root);
                RaiseIrq(TESTGPU_IRQ_FAULT(Index));
            }
            return;
        }
        Engine->Completed = Current->Fence;
        Engine->QueueHead = (Engine->QueueHead + 1) % TESTGPU_ENGINE_QUEUE;
        Engine->Queued--;
        Trace("engine %u completes fence %u", Index, Engine->Completed);
        RaiseIrq(TESTGPU_IRQ_ENGINE(Index));
    }
}

static void Submit(unsigned Index)
{
    ENGINE *Engine = &Engines[Index];
    SUBMISSION *Next;

    if (Engine->Queued == TESTGPU_ENGINE_QUEUE || Engine->Length % sizeof(TESTGPU_COMMAND) != 0)
    {
        Engine->Refused++;
        Trace("engine %u refuses fence %u", Index, Engine->Fence);
        return;
    }
    Next = &Engine->Queue[(Engine->QueueHead + Engine->Queued) % TESTGPU_ENGINE_QUEUE];
    Next->Address = Engine->Address;
    Next->Root = Engine->Root;
    Next->Length = Engine->Length;
    Next->Position = 0;
    Next->Fence = Engine->Fence;
    Engine->Queued++;
    Trace("engine %u submit fence %u length %u", Index, Next->Fence, Next->Length);
}

static void Preempt(unsigned Index, uint32_t Fence)
{
    ENGINE *Engine = &Engines[Index];

    if (Consume(&Engine->LosePreempt) || Engine->State == TESTGPU_STATE_HUNG || Engine->State == TESTGPU_STATE_FAULTED)
    {
        Trace("engine %u ignores preemption %u", Index, Fence);
        return;
    }
    Engine->Queued = 0;
    Engine->State = TESTGPU_STATE_IDLE;
    Engine->Preempted = Fence;
    Trace("engine %u preempted %u after fence %u", Index, Fence, Engine->Completed);
    RaiseIrq(TESTGPU_IRQ_ENGINE(Index));
}

static void SkipFault(unsigned Index)
{
    ENGINE *Engine = &Engines[Index];

    if (Engine->State != TESTGPU_STATE_FAULTED)
        return;
    Trace("engine %u skips fence %u", Index, Engine->Queue[Engine->QueueHead].Fence);
    Engine->QueueHead = (Engine->QueueHead + 1) % TESTGPU_ENGINE_QUEUE;
    Engine->Queued--;
    Engine->State = TESTGPU_STATE_IDLE;
}

static void ResetEngine(unsigned Index)
{
    ENGINE *Engine = &Engines[Index];

    Trace("engine %u reset after fence %u", Index, Engine->Completed);
    Engine->Queued = 0;
    Engine->QueueHead = 0;
    Engine->Gates = 0;
    Engine->State = TESTGPU_STATE_IDLE;
    Engine->FaultAddress = 0;
    Engine->FaultCause = 0;
}

static void ResetDevice(void)
{
    unsigned Index;

    for (Index = 0; Index < TESTGPU_HEADS; Index++)
    {
        int Timer = Heads[Index].Timer;

        memset(&Heads[Index], 0, sizeof(Heads[Index]));
        Heads[Index].Timer = Timer;
        SetTimer(&Heads[Index]);
    }
    memset(Engines, 0, sizeof(Engines));
    FlushTranslations(0);
    IrqStatus = 0;
    IrqEnable = 0;
    Scratch = 0;
    Trace("device reset");
}

static uint32_t ReadPlane(const HEAD *Head, unsigned Index, uint32_t Register)
{
    const PLANE *Staged = &Head->Staged[Index], *Scanned = &Head->Scanned[Index];

    switch (Register)
    {
        case TESTGPU_PLANE_ENABLE: return Staged->Enable;
        case TESTGPU_PLANE_ADDRESS: return Staged->Address;
        case TESTGPU_PLANE_PITCH: return Staged->Pitch;
        case TESTGPU_PLANE_PIXEL: return Staged->Pixel;
        case TESTGPU_PLANE_SOURCE: return Staged->Source;
        case TESTGPU_PLANE_POSITION: return Staged->Position;
        case TESTGPU_PLANE_SIZE: return Staged->Size;
        case TESTGPU_PLANE_PRESENT_LOW: return (uint32_t)Staged->PresentId;
        case TESTGPU_PLANE_PRESENT_HIGH: return (uint32_t)(Staged->PresentId >> 32);
        case TESTGPU_PLANE_SCANNED: return Scanned->Address;
        case TESTGPU_PLANE_SCANNED_LOW: return (uint32_t)Scanned->PresentId;
        case TESTGPU_PLANE_SCANNED_HIGH: return (uint32_t)(Scanned->PresentId >> 32);
        case TESTGPU_PLANE_SHOWN: return Scanned->Enable;
    }
    return 0;
}

static uint32_t ReadHead(unsigned Index, uint32_t Register)
{
    const HEAD *Head = &Heads[Index];
    bool InVBlank;
    uint32_t Line;

    if (Register >= TESTGPU_PLANE_BASE)
    {
        Register -= TESTGPU_PLANE_BASE;
        if (Register / TESTGPU_PLANE_STRIDE >= TESTGPU_PLANES)
            return 0;
        return ReadPlane(Head, Register / TESTGPU_PLANE_STRIDE, Register % TESTGPU_PLANE_STRIDE);
    }
    switch (Register)
    {
        case TESTGPU_HEAD_CONTROL: return Head->Control;
        case TESTGPU_HEAD_WIDTH: return Head->ActiveWidth;
        case TESTGPU_HEAD_HEIGHT: return Head->ActiveHeight;
        case TESTGPU_HEAD_REFRESH: return Head->ActiveRefresh;
        case TESTGPU_HEAD_VBLANKS: return Head->VBlanks;
        case TESTGPU_HEAD_SCANLINE: return ScanLine(Head, &InVBlank);
        case TESTGPU_HEAD_STATUS:
            Line = ScanLine(Head, &InVBlank);
            (void)Line;
            return (InVBlank ? TESTGPU_STATUS_IN_VBLANK : 0) | (Head->FlipArmed ? TESTGPU_STATUS_FLIP_ARMED : 0);
        case TESTGPU_HEAD_CRC: return ScreenCrc(Head);
        case TESTGPU_HEAD_PIXEL_LOW: return (uint32_t)MiddlePixel(Head);
        case TESTGPU_HEAD_PIXEL_HIGH: return (uint32_t)(MiddlePixel(Head) >> 32);
        case TESTGPU_HEAD_CONNECTED: return Head->Connected;
        case TESTGPU_HEAD_ARMED: return Head->Armed;
        case TESTGPU_HEAD_LATCHED: return Head->Latched;
        case TESTGPU_HEAD_OVERTAKEN: return Head->Overtaken;
        case TESTGPU_HEAD_DISCARDED: return Head->Discarded;
        case TESTGPU_HEAD_DROP_VSYNC: return Head->DropVsync;
        case TESTGPU_HEAD_DROP_IMMEDIATE: return Head->DropImmediate;
        case TESTGPU_HEAD_DELAY: return Head->Delay;
        case TESTGPU_HEAD_LOSE_VBLANKS: return Head->LoseVBlanks;
        case TESTGPU_HEAD_AUTO_STEP: return Head->AutoStep;
        case TESTGPU_HEAD_LATCH_BLANK: return Head->LatchBlanks[Head->LatchSelected % TESTGPU_LATCH_HISTORY];
    }
    return 0;
}

static uint32_t ReadEngine(const ENGINE *Engine, uint32_t Register)
{
    switch (Register)
    {
        case TESTGPU_ENGINE_ADDRESS_LOW: return (uint32_t)Engine->Address;
        case TESTGPU_ENGINE_ADDRESS_HIGH: return (uint32_t)(Engine->Address >> 32);
        case TESTGPU_ENGINE_LENGTH: return Engine->Length;
        case TESTGPU_ENGINE_FENCE: return Engine->Fence;
        case TESTGPU_ENGINE_QUEUED: return Engine->Queued;
        case TESTGPU_ENGINE_COMPLETED: return Engine->Completed;
        case TESTGPU_ENGINE_PREEMPTED: return Engine->Preempted;
        case TESTGPU_ENGINE_STATE: return Engine->State;
        case TESTGPU_ENGINE_FAULT_LOW: return (uint32_t)Engine->FaultAddress;
        case TESTGPU_ENGINE_FAULT_HIGH: return (uint32_t)(Engine->FaultAddress >> 32);
        case TESTGPU_ENGINE_FAULT_CAUSE: return Engine->FaultCause;
        case TESTGPU_ENGINE_ROOT_LOW: return (uint32_t)Engine->Root;
        case TESTGPU_ENGINE_ROOT_HIGH: return (uint32_t)(Engine->Root >> 32);
        case TESTGPU_ENGINE_REFUSED: return Engine->Refused;
        case TESTGPU_ENGINE_LOSE_PREEMPT: return Engine->LosePreempt;
        case TESTGPU_ENGINE_HANG: return Engine->Hang;
        case TESTGPU_ENGINE_CURRENT: return Engine->Queued ? Engine->Queue[Engine->QueueHead].Fence : 0;
    }
    return 0;
}

static uint32_t ReadRegister(uint32_t Register)
{
    if (Register >= TESTGPU_ENGINE_BASE && Register < TESTGPU_ENGINE(TESTGPU_ENGINES, 0))
    {
        Register -= TESTGPU_ENGINE_BASE;
        return ReadEngine(&Engines[Register / TESTGPU_ENGINE_STRIDE], Register % TESTGPU_ENGINE_STRIDE);
    }
    if (Register >= TESTGPU_HEAD_BASE && Register < TESTGPU_HEAD(TESTGPU_HEADS, 0))
    {
        Register -= TESTGPU_HEAD_BASE;
        return ReadHead(Register / TESTGPU_HEAD_STRIDE, Register % TESTGPU_HEAD_STRIDE);
    }
    switch (Register)
    {
        case TESTGPU_REG_ID: return TESTGPU_ID;
        case TESTGPU_REG_VERSION: return TESTGPU_VERSION;
        case TESTGPU_REG_SCRATCH: return Scratch;
        case TESTGPU_REG_VRAM_SIZE: return TESTGPU_VRAM_SIZE;
        case TESTGPU_REG_HEADS: return TESTGPU_HEADS;
        case TESTGPU_REG_ENGINES: return TESTGPU_ENGINES;
        case TESTGPU_REG_PLANES: return TESTGPU_PLANES;
        case TESTGPU_REG_IRQ_STATUS: return IrqStatus;
        case TESTGPU_REG_IRQ_ENABLE: return IrqEnable;
        case TESTGPU_REG_SEQUENCE: return Sequence;
        case TESTGPU_REG_STOP_LEFT: return StopLeft;
        case TESTGPU_REG_BOARD_MEMORY: return (uint32_t)(VramSize >> 20);
        case TESTGPU_REG_WINDOW: return Window;
        case TESTGPU_REG_MESSAGES: return Messages;
        case TESTGPU_REG_CONNECTED: return ConnectedMessages();
        case TESTGPU_REG_SYNCHRONIZED: return Synchronized;
        case TESTGPU_REG_STOP_HEADS: return StopHeads;
        case TESTGPU_REG_LOG: return getenv("TESTGPU_LOG") && atoi(getenv("TESTGPU_LOG"));
    }
    return 0;
}

static void WritePlane(PLANE *Plane, uint32_t Register, uint32_t Value)
{
    switch (Register)
    {
        case TESTGPU_PLANE_ENABLE: Plane->Enable = Value; break;
        case TESTGPU_PLANE_ADDRESS: Plane->Address = Value; break;
        case TESTGPU_PLANE_PITCH: Plane->Pitch = Value; break;
        case TESTGPU_PLANE_PIXEL: Plane->Pixel = Value; break;
        case TESTGPU_PLANE_SOURCE: Plane->Source = Value; break;
        case TESTGPU_PLANE_POSITION: Plane->Position = Value; break;
        case TESTGPU_PLANE_SIZE: Plane->Size = Value; break;
        case TESTGPU_PLANE_PRESENT_LOW:
            Plane->PresentId = (Plane->PresentId & 0xFFFFFFFF00000000ull) | Value;
            break;
        case TESTGPU_PLANE_PRESENT_HIGH:
            Plane->PresentId = (Plane->PresentId & 0xFFFFFFFFull) | (uint64_t)Value << 32;
            break;
    }
}

static void WriteHead(unsigned Index, uint32_t Register, uint32_t Value)
{
    HEAD *Head = &Heads[Index];

    if (Register >= TESTGPU_PLANE_BASE)
    {
        Register -= TESTGPU_PLANE_BASE;
        if (Register / TESTGPU_PLANE_STRIDE < TESTGPU_PLANES)
            WritePlane(&Head->Staged[Register / TESTGPU_PLANE_STRIDE], Register % TESTGPU_PLANE_STRIDE, Value);
        return;
    }
    switch (Register)
    {
        case TESTGPU_HEAD_CONTROL:
            if (Head->Control == Value)
                break;
            Trace("head %u control %x", Index, Value);
            Head->Control = Value;
            SetTimer(Head);
            break;
        case TESTGPU_HEAD_WIDTH: Head->Width = Value; break;
        case TESTGPU_HEAD_HEIGHT: Head->Height = Value; break;
        case TESTGPU_HEAD_REFRESH: Head->Refresh = Value; break;
        case TESTGPU_HEAD_MODE_COMMIT: CommitMode(Index); break;
        case TESTGPU_HEAD_SCANLINE: Head->ManualLine = Value; break;
        case TESTGPU_HEAD_STEP:
            if (Head->Control & TESTGPU_CONTROL_MANUAL)
                VBlank(Index);
            break;
        case TESTGPU_HEAD_CONNECTED:
            if (Head->Connected == Value)
                break;
            Head->Connected = Value;
            Trace("head %u monitor %s", Index, Value ? "connected" : "gone");
            RaiseIrq(TESTGPU_IRQ_HOTPLUG(Index));
            break;
        case TESTGPU_HEAD_FLIP: Flip(Index, Value); break;
        case TESTGPU_HEAD_DROP_VSYNC: Head->DropVsync = Value; break;
        case TESTGPU_HEAD_DROP_IMMEDIATE: Head->DropImmediate = Value; break;
        case TESTGPU_HEAD_DELAY: Head->Delay = Value; break;
        case TESTGPU_HEAD_LOSE_VBLANKS: Head->LoseVBlanks = Value; break;
        case TESTGPU_HEAD_AUTO_STEP: Head->AutoStep = Value; break;
        case TESTGPU_HEAD_LATCH_BLANK: Head->LatchSelected = Value; break;
    }
}

static void WriteEngine(unsigned Index, uint32_t Register, uint32_t Value)
{
    ENGINE *Engine = &Engines[Index];

    switch (Register)
    {
        case TESTGPU_ENGINE_ADDRESS_LOW:
            Engine->Address = (Engine->Address & 0xFFFFFFFF00000000ull) | Value;
            break;
        case TESTGPU_ENGINE_ADDRESS_HIGH:
            Engine->Address = (Engine->Address & 0xFFFFFFFFull) | (uint64_t)Value << 32;
            break;
        case TESTGPU_ENGINE_ROOT_LOW:
            Engine->Root = (Engine->Root & 0xFFFFFFFF00000000ull) | Value;
            break;
        case TESTGPU_ENGINE_ROOT_HIGH:
            Engine->Root = (Engine->Root & 0xFFFFFFFFull) | (uint64_t)Value << 32;
            break;
        case TESTGPU_ENGINE_LENGTH: Engine->Length = Value; break;
        case TESTGPU_ENGINE_FENCE: Engine->Fence = Value; break;
        case TESTGPU_ENGINE_SUBMIT: Submit(Index); break;
        case TESTGPU_ENGINE_PREEMPT: Preempt(Index, Value); break;
        case TESTGPU_ENGINE_OPEN_GATE: Engine->Gates = Value; break;
        case TESTGPU_ENGINE_RESET: ResetEngine(Index); break;
        case TESTGPU_ENGINE_SKIP: SkipFault(Index); break;
        case TESTGPU_ENGINE_LOSE_PREEMPT: Engine->LosePreempt = Value; break;
        case TESTGPU_ENGINE_HANG: Engine->Hang = Value; break;
    }
}

/* One argument comes as its low half, several come as two halves each */
static void LogCall(uint32_t Value)
{
    char Text[14 * 10] = "";
    unsigned Index, Length = 0;

    for (Index = 0; Index + 1 < LogArguments; Index += 2)
        Length += snprintf(Text + Length, sizeof(Text) - Length, " %llx",
                           (unsigned long long)LogArgument[Index + 1] << 32 | LogArgument[Index]);
    Trace("call %s(%#x) irql %u%s", CallName(Value & 0xFFFF), LogArguments ? LogArgument[0] : 0, Value >> 16, Text);
    LogArguments = 0;
}

static void WriteRegister(uint32_t Register, uint32_t Value)
{
    unsigned Index;
    if (Register >= TESTGPU_ENGINE_BASE && Register < TESTGPU_ENGINE(TESTGPU_ENGINES, 0))
    {
        Register -= TESTGPU_ENGINE_BASE;
        WriteEngine(Register / TESTGPU_ENGINE_STRIDE, Register % TESTGPU_ENGINE_STRIDE, Value);
        return;
    }
    if (Register >= TESTGPU_HEAD_BASE && Register < TESTGPU_HEAD(TESTGPU_HEADS, 0))
    {
        Register -= TESTGPU_HEAD_BASE;
        WriteHead(Register / TESTGPU_HEAD_STRIDE, Register % TESTGPU_HEAD_STRIDE, Value);
        return;
    }
    switch (Register)
    {
        case TESTGPU_REG_SCRATCH: Scratch = Value; break;
        case TESTGPU_REG_WINDOW: Window = Value; break;
        case TESTGPU_REG_SYNCHRONIZED: Synchronized = Value; break;
        case TESTGPU_REG_RESET: ResetDevice(); break;
        case TESTGPU_REG_IRQ_STATUS:
            IrqStatus &= ~Value;
            SignalMessages(Messages ? ~Value : 0);
            break;
        case TESTGPU_REG_IRQ_ENABLE:
            IrqEnable = Value;
            SignalMessages(0);
            break;
        case TESTGPU_REG_IRQ_RAISE: RaiseIrq(Value); break;
        case TESTGPU_REG_APERTURE_INDEX: ApertureIndex = Value; break;
        case TESTGPU_REG_APERTURE_PAGE:
            if (ApertureIndex < sizeof(Aperture) / sizeof(Aperture[0]))
                Aperture[ApertureIndex++] = Value;
            break;
        case TESTGPU_REG_MARK: Trace("mark %u", Value); break;
        case TESTGPU_REG_LOG_ARGUMENT:
            if (LogArguments < sizeof(LogArgument) / sizeof(LogArgument[0]))
                LogArgument[LogArguments++] = Value;
            break;
        case TESTGPU_REG_LOG:
            LogCall(Value);
            break;
        case TESTGPU_REG_LOG_STATUS: Trace("call failed %08x", Value); break;
        case TESTGPU_REG_STOP_LEFT:
            StopLeft = Value;
            StopHeads = 0;
            for (Index = 0; Index < TESTGPU_HEADS; Index++)
                StopHeads |= (Heads[Index].Control & (TESTGPU_CONTROL_ENABLE | TESTGPU_CONTROL_VISIBLE)) ? 1u << Index : 0;
            Trace("stopped with %u allocations, heads %x", StopLeft, StopHeads);
            break;
    }
}

static bool RegionRead(uint32_t Region, uint64_t Offset, uint32_t Count, uint8_t *Data)
{
    uint32_t Position, Value;

    memset(Data, 0, Count);
    if (Region == VFIO_PCI_CONFIG_REGION_INDEX)
    {
        if (Offset < ConfigSize && Count <= ConfigSize - Offset)
            memcpy(Data, Config + Offset, Count);
        return true;
    }
    if (Region == TESTGPU_VRAM_BAR && Offset < VramSize && Count <= VramSize - Offset)
    {
        memcpy(Data, Vram + Offset, Count);
        return true;
    }
    if (Region != TESTGPU_REGISTER_BAR || Offset >= TESTGPU_REGISTER_SIZE || Count > TESTGPU_REGISTER_SIZE - Offset ||
        (Offset & 3) || (Count & 3))
    {
        return false;
    }
    for (Position = 0; Position < Count; Position += 4)
    {
        Value = ReadRegister((uint32_t)Offset + Position);
        memcpy(Data + Position, &Value, 4);
    }
    return true;
}

static bool RegionWrite(uint32_t Region, uint64_t Offset, uint32_t Count, const uint8_t *Data)
{
    uint32_t Position, Value;

    if (Region == VFIO_PCI_CONFIG_REGION_INDEX)
    {
        for (Position = 0; Position < Count && Offset + Position < ConfigSize; Position++)
        {
            uint64_t Byte = Offset + Position;

            if (Byte == 4 || Byte == 5 || Byte == 0x3C || (Byte >= MSI_OFFSET + 2 && Byte < MSI_OFFSET + 14) ||
                Byte == POWER_OFFSET + 4 || (Messages && Byte == MSIX_OFFSET + 3))
            {
                Config[Byte] = Data[Position];
            }
        }
        return true;
    }
    if (Region == TESTGPU_VRAM_BAR && Offset < VramSize && Count <= VramSize - Offset)
    {
        memcpy(Vram + Offset, Data, Count);
        return true;
    }
    if (Region != TESTGPU_REGISTER_BAR || Offset >= TESTGPU_REGISTER_SIZE || Count > TESTGPU_REGISTER_SIZE - Offset ||
        (Offset & 3) || (Count & 3))
    {
        return false;
    }
    for (Position = 0; Position < Count; Position += 4)
    {
        memcpy(&Value, Data + Position, 4);
        WriteRegister((uint32_t)Offset + Position, Value);
    }
    return true;
}

static void Reply(int Socket, const MESSAGE_HEADER *Request, const void *Payload, size_t Length, int Error, int Fd)
{
    MESSAGE_HEADER Header = *Request;
    char Control[CMSG_SPACE(sizeof(int))] = {0};
    struct iovec Vector[2];
    struct msghdr Message = {0};
    struct cmsghdr *Ancillary;

    if (Request->Flags & MESSAGE_NO_REPLY)
        return;
    if (Error)
        Length = 0;
    Header.Size = (uint32_t)(sizeof(Header) + Length);
    Header.Flags = MESSAGE_REPLY | (Error ? MESSAGE_ERROR : 0);
    Header.Error = (uint32_t)Error;
    Vector[0].iov_base = &Header;
    Vector[0].iov_len = sizeof(Header);
    Vector[1].iov_base = (void *)Payload;
    Vector[1].iov_len = Length;
    Message.msg_iov = Vector;
    Message.msg_iovlen = Length ? 2 : 1;
    if (Fd >= 0 && !Error)
    {
        Message.msg_control = Control;
        Message.msg_controllen = sizeof(Control);
        Ancillary = CMSG_FIRSTHDR(&Message);
        Ancillary->cmsg_level = SOL_SOCKET;
        Ancillary->cmsg_type = SCM_RIGHTS;
        Ancillary->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(Ancillary), &Fd, sizeof(int));
    }
    if (sendmsg(Socket, &Message, MSG_NOSIGNAL) != (ssize_t)Header.Size)
        Trace("reply to command %u was cut short", Request->Command);
}

static int MapMemory(const DMA_MAP *Map, int Fd)
{
    int Protection = ((Map->Flags & 1) ? PROT_READ : 0) | ((Map->Flags & 2) ? PROT_WRITE : 0);
    MAPPING *Mapping;
    unsigned Index;

    for (Index = 0; Index < MappingCount; Index++)
    {
        if (Map->Address < Mappings[Index].Address + Mappings[Index].Size &&
            Mappings[Index].Address < Map->Address + Map->Size)
        {
            return EEXIST;
        }
    }
    if (MappingCount == MAX_MAPPINGS)
        return ENOSPC;
    Mapping = &Mappings[MappingCount];
    Mapping->Address = Map->Address;
    Mapping->Size = Map->Size;
    Mapping->Memory = NULL;
    if (Fd >= 0 && IommuSocket)
    {
        struct stat Status;

        if (!Ram && fstat(Fd, &Status) == 0 && Status.st_size >= 1 << 28)
        {
            Ram = mmap(NULL, (size_t)Status.st_size, PROT_READ | PROT_WRITE, MAP_SHARED, Fd, 0);
            if (Ram == MAP_FAILED)
                Ram = NULL;
            else
                RamSize = (uint64_t)Status.st_size;
        }
    }
    else if (Fd >= 0)
    {
        Mapping->Memory = mmap(NULL, Map->Size, Protection, MAP_SHARED, Fd, (off_t)Map->Offset);
        if (Mapping->Memory == MAP_FAILED)
            return errno;
    }
    else
    {
        Trace("memory %llx is not shared with the device", (unsigned long long)Map->Address);
    }
    if (getenv("TESTGPU_LOG_DMA"))
        Trace("dma map %llx + %llx at %llx access %u", (unsigned long long)Map->Address, (unsigned long long)Map->Size,
              (unsigned long long)Map->Offset, Map->Flags);
    MappingCount++;
    return 0;
}

static int UnmapMemory(const DMA_UNMAP *Unmap)
{
    unsigned Index;

    if (getenv("TESTGPU_LOG_DMA"))
        Trace("dma unmap %llx + %llx", (unsigned long long)Unmap->Address, (unsigned long long)Unmap->Size);
    for (Index = 0; Index < MappingCount; Index++)
    {
        if (Mappings[Index].Address != Unmap->Address || Mappings[Index].Size != Unmap->Size)
            continue;
        if (Mappings[Index].Memory)
            munmap(Mappings[Index].Memory, Mappings[Index].Size);
        Mappings[Index] = Mappings[--MappingCount];
        return 0;
    }
    return ENOENT;
}

static void HandleVersion(int Socket, const MESSAGE_HEADER *Header, const uint8_t *Payload, size_t Length)
{
    static const char Capabilities[] =
        "{\"capabilities\":{\"max_msg_fds\":8,\"max_data_xfer_size\":1048576,\"pgsizes\":4096,\"write_multiple\":true}}";
    uint8_t Buffer[4 + sizeof(Capabilities)];
    uint16_t Major = 0, Minor;

    if (Length >= 4)
        memcpy(&Major, Payload, 2);
    if (Length < 4 || Major != 0)
    {
        Reply(Socket, Header, NULL, 0, EINVAL, -1);
        return;
    }
    memcpy(&Minor, Payload + 2, 2);
    if (Minor > 1)
        Minor = 1;
    memcpy(Buffer, &Major, 2);
    memcpy(Buffer + 2, &Minor, 2);
    memcpy(Buffer + 4, Capabilities, sizeof(Capabilities));
    Reply(Socket, Header, Buffer, sizeof(Buffer), 0, -1);
}

static void HandleRegionInfo(int Socket, const MESSAGE_HEADER *Header, const uint8_t *Payload)
{
    struct vfio_region_info Info;
    int Fd = -1;

    memcpy(&Info, Payload, sizeof(Info));
    Info.argsz = sizeof(Info);
    Info.flags = 0;
    Info.cap_offset = 0;
    Info.size = 0;
    Info.offset = 0;
    if (Info.index == TESTGPU_REGISTER_BAR)
        Info.size = TESTGPU_REGISTER_SIZE;
    else if (Info.index == TESTGPU_VRAM_BAR)
        Info.size = VramSize;
    else if (Info.index == VFIO_PCI_CONFIG_REGION_INDEX)
        Info.size = ConfigSize;
    if (Info.size)
        Info.flags = VFIO_REGION_INFO_FLAG_READ | VFIO_REGION_INFO_FLAG_WRITE;
    if (Info.index == TESTGPU_VRAM_BAR)
    {
        Info.flags |= VFIO_REGION_INFO_FLAG_MMAP;
        Fd = VramFd;
    }
    Reply(Socket, Header, &Info, sizeof(Info), 0, Fd);
}

static void CloseMessages(uint32_t First, uint32_t Count)
{
    for (; Count != 0 && First < TESTGPU_MESSAGES; First++, Count--)
    {
        if (MessageFds[First] >= 0)
            close(MessageFds[First]);
        MessageFds[First] = -1;
    }
}

static void HandleSetIrqs(int Socket, const MESSAGE_HEADER *Header, const uint8_t *Payload, int *Fds, unsigned FdCount)
{
    struct vfio_irq_set Set;
    unsigned Index;

    memcpy(&Set, Payload, sizeof(Set));
    if (Set.index == (Messages ? VFIO_PCI_MSIX_IRQ_INDEX : VFIO_PCI_MSI_IRQ_INDEX) && (Set.flags & VFIO_IRQ_SET_ACTION_TRIGGER))
    {
        if (Set.flags & VFIO_IRQ_SET_DATA_EVENTFD)
        {
            CloseMessages(Set.start, Set.count);
            for (Index = 0; Index < FdCount && Set.start < TESTGPU_MESSAGES && Index < TESTGPU_MESSAGES - Set.start; Index++)
            {
                MessageFds[Set.start + Index] = Fds[Index];
                Fds[Index] = -1;
            }
        }
        else if (Set.count == 0)
        {
            CloseMessages(0, TESTGPU_MESSAGES);
        }
        else
        {
            SignalMessages(0);
        }
        Trace("messages %x", ConnectedMessages());
    }
    Reply(Socket, Header, NULL, 0, 0, -1);
}

static void HandleAccess(int Socket, const MESSAGE_HEADER *Header, uint8_t *Payload, size_t Length, uint8_t *Buffer)
{
    REGION_ACCESS Access;
    bool Write = Header->Command == CommandRegionWrite;

    memcpy(&Access, Payload, sizeof(Access));
    if (Access.Count > MAX_MESSAGE - sizeof(Access) || (Write && Length < sizeof(Access) + Access.Count))
    {
        Reply(Socket, Header, NULL, 0, EINVAL, -1);
        return;
    }
    memcpy(Buffer, &Access, sizeof(Access));
    if (Write)
    {
        if (!RegionWrite(Access.Region, Access.Offset, Access.Count, Payload + sizeof(Access)))
            Reply(Socket, Header, NULL, 0, EINVAL, -1);
        else
            Reply(Socket, Header, Buffer, sizeof(Access), 0, -1);
        return;
    }
    if (!RegionRead(Access.Region, Access.Offset, Access.Count, Buffer + sizeof(Access)))
        Reply(Socket, Header, NULL, 0, EINVAL, -1);
    else
        Reply(Socket, Header, Buffer, sizeof(Access) + Access.Count, 0, -1);
}

static void HandleWriteMulti(int Socket, const MESSAGE_HEADER *Header, const uint8_t *Payload, size_t Length)
{
    uint64_t Count, Index;

    memcpy(&Count, Payload, sizeof(Count));
    for (Index = 0; Index < Count && Length >= sizeof(Count) + (Index + 1) * (sizeof(REGION_ACCESS) + 8); Index++)
    {
        const uint8_t *Entry = Payload + sizeof(Count) + Index * (sizeof(REGION_ACCESS) + 8);
        REGION_ACCESS Access;

        memcpy(&Access, Entry, sizeof(Access));
        if (Access.Count <= 8)
            RegionWrite(Access.Region, Access.Offset, Access.Count, Entry + sizeof(Access));
    }
    Reply(Socket, Header, &Index, sizeof(Index), 0, -1);
}

static size_t MinimumPayload(uint16_t Command)
{
    switch (Command)
    {
        case CommandDmaMap: return sizeof(DMA_MAP);
        case CommandDmaUnmap: return sizeof(DMA_UNMAP);
        case CommandGetInfo: return 16;
        case CommandGetRegionInfo: return sizeof(struct vfio_region_info);
        case CommandGetIrqInfo: return sizeof(struct vfio_irq_info);
        case CommandSetIrqs: return sizeof(struct vfio_irq_set);
        case CommandRegionRead:
        case CommandRegionWrite: return sizeof(REGION_ACCESS);
        case CommandRegionWriteMulti: return sizeof(uint64_t);
    }
    return 0;
}

static bool HandleMessage(int Socket)
{
    static uint8_t Payload[MAX_MESSAGE], Buffer[MAX_MESSAGE + 64];
    char Control[CMSG_SPACE(MAX_FDS * sizeof(int))];
    MESSAGE_HEADER Header;
    struct iovec Vector = {&Header, sizeof(Header)};
    struct msghdr Message = {0};
    struct cmsghdr *Ancillary;
    int Fds[MAX_FDS];
    unsigned FdCount = 0, Index;
    size_t Length, Done = 0;
    ssize_t Received;

    Message.msg_iov = &Vector;
    Message.msg_iovlen = 1;
    Message.msg_control = Control;
    Message.msg_controllen = sizeof(Control);
    Received = recvmsg(Socket, &Message, MSG_WAITALL | MSG_CMSG_CLOEXEC);
    if (Received != sizeof(Header) || Header.Size < sizeof(Header) || Header.Size - sizeof(Header) > MAX_MESSAGE)
        return false;
    for (Ancillary = CMSG_FIRSTHDR(&Message); Ancillary; Ancillary = CMSG_NXTHDR(&Message, Ancillary))
    {
        if (Ancillary->cmsg_level != SOL_SOCKET || Ancillary->cmsg_type != SCM_RIGHTS)
            continue;
        FdCount = (unsigned)((Ancillary->cmsg_len - CMSG_LEN(0)) / sizeof(int));
        assert(FdCount <= MAX_FDS);
        memcpy(Fds, CMSG_DATA(Ancillary), FdCount * sizeof(int));
    }
    Length = Header.Size - sizeof(Header);
    while (Done < Length)
    {
        Received = recv(Socket, Payload + Done, Length - Done, 0);
        if (Received <= 0)
            return false;
        Done += (size_t)Received;
    }

    if (Length < MinimumPayload(Header.Command))
    {
        Reply(Socket, &Header, NULL, 0, EINVAL, -1);
    }
    else switch (Header.Command)
    {
        case CommandVersion:
            HandleVersion(Socket, &Header, Payload, Length);
            break;

        case CommandDmaMap:
        {
            DMA_MAP Map;

            memcpy(&Map, Payload, sizeof(Map));
            Reply(Socket, &Header, NULL, 0, MapMemory(&Map, FdCount ? Fds[0] : -1), -1);
            break;
        }

        case CommandDmaUnmap:
        {
            DMA_UNMAP Unmap;

            memcpy(&Unmap, Payload, sizeof(Unmap));
            Reply(Socket, &Header, &Unmap, sizeof(Unmap), UnmapMemory(&Unmap), -1);
            break;
        }

        case CommandGetInfo:
        {
            uint32_t Info[4] = {16, VFIO_DEVICE_FLAGS_RESET | VFIO_DEVICE_FLAGS_PCI, VFIO_PCI_NUM_REGIONS, VFIO_PCI_NUM_IRQS};

            Reply(Socket, &Header, Info, sizeof(Info), 0, -1);
            break;
        }

        case CommandGetRegionInfo:
            HandleRegionInfo(Socket, &Header, Payload);
            break;

        case CommandGetIrqInfo:
        {
            struct vfio_irq_info Info;

            memcpy(&Info, Payload, sizeof(Info));
            Info.argsz = sizeof(Info);
            Info.count = Info.index == VFIO_PCI_MSI_IRQ_INDEX ? 1 : Info.index == VFIO_PCI_MSIX_IRQ_INDEX ? Messages : 0;
            Info.flags = Info.count ? VFIO_IRQ_INFO_EVENTFD : 0;
            Reply(Socket, &Header, &Info, sizeof(Info), 0, -1);
            break;
        }

        case CommandSetIrqs:
            HandleSetIrqs(Socket, &Header, Payload, Fds, FdCount);
            break;

        case CommandRegionRead:
        case CommandRegionWrite:
            HandleAccess(Socket, &Header, Payload, Length, Buffer);
            break;

        case CommandReset:
            ResetDevice();
            Reply(Socket, &Header, NULL, 0, 0, -1);
            break;

        case CommandRegionWriteMulti:
            HandleWriteMulti(Socket, &Header, Payload, Length);
            break;

        default:
            Reply(Socket, &Header, NULL, 0, ENOTSUP, -1);
            break;
    }
    for (Index = 0; Index < FdCount; Index++)
    {
        if (Fds[Index] >= 0)
            close(Fds[Index]);
    }
    return true;
}

static void Put16(unsigned Offset, uint16_t Value)
{
    memcpy(Config + Offset, &Value, sizeof(Value));
}

/* TESTGPU_IDS=vendor:device:subsystem vendor:subsystem:revision, all hexadecimal, makes the device pose as another card */
static bool PoseAs(const char *Ids)
{
    unsigned Vendor, Device, SubsystemVendor, Subsystem, Revision;
    int Length = 0;

    if (sscanf(Ids, "%4x:%4x:%4x:%4x:%2x%n", &Vendor, &Device, &SubsystemVendor, &Subsystem, &Revision, &Length) != 5 || Ids[Length] != 0)
    {
        fprintf(stderr, "TESTGPU_IDS=%s is not five hexadecimal numbers\n", Ids);
        return false;
    }
    Put16(0x00, Vendor);
    Put16(0x02, Device);
    Put16(0x2C, SubsystemVendor);
    Put16(0x2E, Subsystem);
    Config[0x08] = Revision;
    return true;
}

static void InitializeConfig(void)
{
    uint32_t Bar;

    Put16(0x00, TESTGPU_VENDOR_ID);
    Put16(0x02, TESTGPU_DEVICE_ID);
    Put16(0x06, 0x0010);
    Config[0x08] = TESTGPU_VERSION;
    Config[0x0A] = 0x80;
    Config[0x0B] = 0x03;
    Bar = 0;
    memcpy(Config + 0x10, &Bar, 4);
    Bar = 0x0000000C;
    memcpy(Config + 0x18, &Bar, 4);
    Put16(0x2C, TESTGPU_VENDOR_ID);
    Put16(0x2E, TESTGPU_DEVICE_ID);
    Config[0x34] = POWER_OFFSET;
    Config[POWER_OFFSET] = 0x01;
    Config[POWER_OFFSET + 1] = MSI_OFFSET;
    Put16(POWER_OFFSET + 2, 0x0003);
    Config[MSI_OFFSET] = 0x05;
    Put16(MSI_OFFSET + 2, 0x0080);
    if (ConfigSize != CONFIG_SIZE)
        return;
    Config[MSI_OFFSET + 1] = EXPRESS_OFFSET;
    if (Messages)
    {
        uint32_t Table = TESTGPU_MESSAGE_TABLE | TESTGPU_REGISTER_BAR, Pending = TESTGPU_MESSAGE_PENDING | TESTGPU_REGISTER_BAR;

        Config[EXPRESS_OFFSET + 1] = MSIX_OFFSET;
        Config[MSIX_OFFSET] = 0x11;
        Put16(MSIX_OFFSET + 2, (uint16_t)(Messages - 1));
        memcpy(Config + MSIX_OFFSET + 4, &Table, 4);
        memcpy(Config + MSIX_OFFSET + 8, &Pending, 4);
    }
    Config[EXPRESS_OFFSET] = 0x10;
    Put16(EXPRESS_OFFSET + 0x02, 0x0002);
    Put16(EXPRESS_OFFSET + 0x04, 0x8001);
    Put16(EXPRESS_OFFSET + 0x06, 0x1000);
    Put16(EXPRESS_OFFSET + 0x0C, 0x0104);
    Put16(EXPRESS_OFFSET + 0x12, 0x0104);
    Put16(EXPRESS_OFFSET + 0x2C, 0x001E);
    Put16(EXPRESS_OFFSET + 0x30, 0x0004);
}

static void Disconnect(void)
{
    while (MappingCount != 0)
    {
        MappingCount--;
        if (Mappings[MappingCount].Memory)
            munmap(Mappings[MappingCount].Memory, Mappings[MappingCount].Size);
    }
    CloseMessages(0, TESTGPU_MESSAGES);
}

static void Serve(int Socket)
{
    struct pollfd Polls[1 + TESTGPU_HEADS];
    uint64_t Expirations;
    unsigned Index;

    for (;;)
    {
        Polls[0].fd = Socket;
        Polls[0].events = POLLIN;
        for (Index = 0; Index < TESTGPU_HEADS; Index++)
        {
            Polls[1 + Index].fd = Heads[Index].Timer;
            Polls[1 + Index].events = POLLIN;
        }
        if (poll(Polls, 1 + TESTGPU_HEADS, -1) < 0)
        {
            if (errno == EINTR)
                continue;
            return;
        }
        for (Index = 0; Index < TESTGPU_HEADS; Index++)
        {
            if ((Polls[1 + Index].revents & POLLIN) &&
                read(Heads[Index].Timer, &Expirations, sizeof(Expirations)) == sizeof(Expirations))
            {
                VBlank(Index);
            }
        }
        if (Polls[0].revents && !HandleMessage(Socket))
            return;
        for (Index = 0; Index < TESTGPU_ENGINES; Index++)
            RunEngine(Index);
    }
}

int main(int Count, char **Arguments)
{
    struct sockaddr_un Address = {.sun_family = AF_UNIX};
    unsigned Index;
    int Listener, Socket;

    if (Count < 2 || Count > 3 || strlen(Arguments[1]) >= sizeof(Address.sun_path))
    {
        fprintf(stderr, "Usage: testgpu <socket> [trace file]\n");
        return 2;
    }
    if (Count == 3)
    {
        TraceFile = fopen(Arguments[2], "w");
        if (!TraceFile)
        {
            perror(Arguments[2]);
            return 1;
        }
        setvbuf(TraceFile, NULL, _IOLBF, 0);
    }
    Started = Now();
    IommuSocket = getenv("TESTGPU_IOMMU");
    /* TESTGPU_EXPRESS=<megabytes> makes the device a PCI Express endpoint with that much video memory, for pciecard.c */
    if (getenv("TESTGPU_EXPRESS"))
    {
        ConfigSize = CONFIG_SIZE;
        VramSize = strtoull(getenv("TESTGPU_EXPRESS"), NULL, 0) << 20;
        if (VramSize < TESTGPU_VRAM_SIZE || (VramSize & (VramSize - 1)))
        {
            fprintf(stderr, "TESTGPU_EXPRESS is not a power of two of at least %u\n", TESTGPU_VRAM_SIZE >> 20);
            return 1;
        }
        /* TESTGPU_MESSAGES=1 adds MSI-X, with a message for each engine */
        if (getenv("TESTGPU_MESSAGES"))
            Messages = TESTGPU_MESSAGES;
    }
    VramFd = memfd_create("testgpu-vram", MFD_CLOEXEC);
    if (VramFd < 0 || ftruncate(VramFd, (off_t)VramSize) != 0)
    {
        perror("video memory");
        return 1;
    }
    Vram = mmap(NULL, VramSize, PROT_READ | PROT_WRITE, MAP_SHARED, VramFd, 0);
    if (Vram == MAP_FAILED)
    {
        perror("video memory");
        return 1;
    }
    for (Index = 0; Index < TESTGPU_HEADS; Index++)
    {
        Heads[Index].Timer = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
        if (Heads[Index].Timer < 0)
        {
            perror("timer");
            return 1;
        }
    }
    InitializeConfig();
    if (getenv("TESTGPU_IDS") && !PoseAs(getenv("TESTGPU_IDS")))
        return 1;
    Listener = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    strcpy(Address.sun_path, Arguments[1]);
    if (Listener < 0 || bind(Listener, (struct sockaddr *)&Address, sizeof(Address)) != 0 || listen(Listener, 1) != 0)
    {
        perror(Arguments[1]);
        return 1;
    }
    Socket = accept4(Listener, NULL, NULL, SOCK_CLOEXEC);
    unlink(Arguments[1]);
    close(Listener);
    if (Socket < 0)
    {
        perror("accept");
        return 1;
    }
    Serve(Socket);
    Disconnect();
    Trace("disconnected");
    return 0;
}
