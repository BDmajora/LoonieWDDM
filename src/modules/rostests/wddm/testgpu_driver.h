/*
 * PROJECT:     LiberNT WDDM tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Private data, escapes and call trace of the test GPU's miniport, shared with the tests
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#ifndef _TESTGPU_DRIVER_H_
#define _TESTGPU_DRIVER_H_

#include "testgpu.h"

#define TESTGPU_SEGMENT             1
/* With page tables only: DMA buffers have a GPU virtual address only in such a segment */
#define TESTGPU_SEGMENT_APERTURE    2
#define TESTGPU_SEGMENT_BASE        0x20000000ull
#define TESTGPU_APERTURE_BASE       0x40000000ull
#define TESTGPU_PITCH_ALIGNMENT     64

#define TESTGPU_OPTION_MPO          0x00000001
#define TESTGPU_OPTION_NO_IMMEDIATE 0x00000002
#define TESTGPU_OPTION_ENGINE_TDR   0x00000004
#define TESTGPU_OPTION_FINE_PREEMPT 0x00000008
#define TESTGPU_OPTION_GPU_MMU      0x00000010
#define TESTGPU_OPTION_CPU_TABLES   0x00000020
#define TESTGPU_OPTION_FIXED_HEADS  0x40
#define TESTGPU_OPTION_CLONE        0x80
/* The driver has many more modes for the second monitor */
#define TESTGPU_OPTION_LISTS        0x100
/* The driver supports paths that turn their source by 90, 180 and 270 degrees */
#define TESTGPU_OPTION_ROTATION     0x200
#define TESTGPU_OPTION_POINTER      0x400
/* The driver is asked about the link of each monitor, and adds the bits of its LinkCapabilities value to the answer */
#define TESTGPU_OPTION_LINK         0x800
/* The driver has the display interface of WDDM 2.2: timings with a color space, and flips with the color and HDR data of each plane */
#define TESTGPU_OPTION_TIMINGS      0x1000
/* The driver has a Direct3D user-mode driver */
#define TESTGPU_OPTION_D3D          0x2000
/* The desktop can have 10-bit and 16-bit floating point formats as well, and every link has HighColorSpace */
#define TESTGPU_OPTION_DEEP         0x4000
/* The driver offers hardware scheduling, and every engine has it if the system enables it */
#define TESTGPU_OPTION_HWSCH        0x8000
/* The driver asks for the hardware flip queue and plays one itself: up to TESTGPU_FLIPS flips wait for their time in it */
#define TESTGPU_OPTION_FLIPS        0x10000
#define TESTGPU_FLIPS               4
/* The driver has native fences, and reports every finished packet of a hardware queue as one that may have signaled some */
#define TESTGPU_OPTION_FENCES       0x20000
#define TESTGPU_FENCE_STRIDE        64
/* The first monitor is the panel of the machine. It can show HDR, and only the answer about the panel says that its link can */
#define TESTGPU_OPTION_PANEL        0x40000
#define TESTGPU_OPTION_D3D12        0x80000
/* Runtime power management: a power component for each engine, one for the memory and one that is the driver's own */
#define TESTGPU_OPTION_POWER        0x100000
/* With TESTGPU_OPTION_POWER, one more component, that lets the whole card go to D3 */
#define TESTGPU_OPTION_D3           0x200000
/* The driver has the interface of WDDM 3.0 and takes logical addresses, so its card can be behind an IOMMU */
#define TESTGPU_OPTION_IOMMU        0x400000
/* Allocations in system memory go through the aperture segment instead of the GPU's page tables alone */
#define TESTGPU_OPTION_APERTURE     0x800000
#define TESTGPU_POWER_MEMORY        TESTGPU_ENGINES
#define TESTGPU_POWER_OTHER         (TESTGPU_ENGINES + 1)
#define TESTGPU_POWER_D3            (TESTGPU_ENGINES + 2)
#define TESTGPU_PANEL               0
/* What Arguments[5 + monitor] of SetTimings says: the turn of a lit monitor, and the size of its source */
#define TESTGPU_TIMING_STATE(Rotation, Width, Height) ((ULONG64)(Rotation) << 56 | (ULONG64)(Width) << 24 | (Height))
/* DXGKQAITYPE_INTEGRATED_DISPLAY_DESCRIPTOR of WDDM 2.3 and its successor of 2.4 */
#define TESTGPU_QUERY_PANEL         17
#define TESTGPU_QUERY_PANEL2        23
#define TESTGPU_POINTER_MARK        0x123456

typedef enum _TESTGPU_DDI
{
    TestGpuNone,
#define TESTGPU_DDI_ENUM(Name) TestGpu##Name,
    TESTGPU_DDI_LIST(TESTGPU_DDI_ENUM)
#undef TESTGPU_DDI_ENUM
    TestGpuDdiCount
} TESTGPU_DDI;

#define TESTGPU_TRACE_ARGUMENTS     7
#define TESTGPU_TRACE_PENDING       0x00000103

typedef struct _TESTGPU_TRACE_RECORD
{
    LONG64 Number;
    ULONG64 Thread;
    ULONG Ddi;
    ULONG Status;
    ULONG Irql;
    ULONG DeviceSequence;
    ULONG64 Arguments[TESTGPU_TRACE_ARGUMENTS];
} TESTGPU_TRACE_RECORD, *PTESTGPU_TRACE_RECORD;

#define TESTGPU_ALLOCATION_MAGIC    0x4C415447

#define TESTGPU_ALLOCATION_PRIMARY      0x00000001
#define TESTGPU_ALLOCATION_CPU_VISIBLE  0x00000002
#define TESTGPU_ALLOCATION_UPLOAD       0x00000004 /* always in video memory, where the copies of the Direct3D driver reach it */

typedef struct _TESTGPU_ALLOCATION_DATA
{
    ULONG Magic;
    ULONG Flags;
    ULONG Width;
    ULONG Height;
    ULONG Pitch;
    ULONG Format;
    ULONG Size;
    ULONG Source;
    ULONG Refresh;
} TESTGPU_ALLOCATION_DATA, *PTESTGPU_ALLOCATION_DATA;

/* A command from user mode names an allocation of the submission's list instead of an address */
#define TESTGPU_NO_ALLOCATION       0xFFFFFFFF

typedef struct _TESTGPU_USER_COMMAND
{
    TESTGPU_COMMAND Command;
    ULONG TargetIndex;
    ULONG SourceIndex;
} TESTGPU_USER_COMMAND, *PTESTGPU_USER_COMMAND;

#define TESTGPU_ESCAPE_MAGIC        0x43534547

#define TESTGPU_ESCAPE_READ         1
#define TESTGPU_ESCAPE_WRITE        2
#define TESTGPU_ESCAPE_TRACE        3
/* Offset is the head, Count the bytes; the driver recommends 1366x768 at Value tenths of a Hz unless it is 0 */
#define TESTGPU_ESCAPE_DESCRIPTOR   4

/* For one process at a time. Windows 11 holds the escapes back while a flip waits for its vertical blank. */
#define TESTGPU_ESCAPE_MAP          5
#define TESTGPU_ESCAPE_UNMAP        6

#define TESTGPU_DESCRIPTOR_SIZE     512

#define TESTGPU_TRACE_SIZE          65536

typedef struct _TESTGPU_TRACE
{
    volatile LONG64 Count;
    LONG64 Reserved;
    TESTGPU_TRACE_RECORD Ring[TESTGPU_TRACE_SIZE];
} TESTGPU_TRACE, *PTESTGPU_TRACE;

typedef struct _TESTGPU_ESCAPE
{
    ULONG Magic;
    ULONG Operation;
    ULONG Offset;
    ULONG Value;
    LONG64 First;
    LONG64 Last;
    ULONG Count;
    ULONG Reserved;
    TESTGPU_TRACE_RECORD Records[1];
} TESTGPU_ESCAPE, *PTESTGPU_ESCAPE;

#endif
