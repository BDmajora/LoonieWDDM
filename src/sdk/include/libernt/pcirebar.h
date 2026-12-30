/*
 * PROJECT:     LiberNT Kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Reads the Resizable BAR extended capability of the PCI Express specification
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#pragma once

#define PCI_REBAR_MAXIMUM           6
#define PCI_REBAR_SIZE_SHIFT        20
#define PCI_REBAR_CONTROL_SIZE_MASK 0x00003F00
#define PCI_REBAR_CONTROL_SIZE(Control) (((Control) & PCI_REBAR_CONTROL_SIZE_MASK) >> 8)

typedef ULONG (*PPCI_REBAR_READ)(_In_ PVOID Context, _Out_writes_bytes_(Length) PVOID Buffer, _In_ ULONG Offset, _In_ ULONG Length);

/* Bit n of Sizes stands for 2^n megabytes, as does the value n of SizeIndex */
typedef struct _PCI_REBAR_ENTRY
{
    ULONGLONG Sizes;
    USHORT ControlOffset;
    UCHAR Bar;
    UCHAR SizeIndex;
} PCI_REBAR_ENTRY, *PPCI_REBAR_ENTRY;

typedef struct _PCI_REBAR_LIST
{
    ULONG Count;
    PCI_REBAR_ENTRY Entries[PCI_REBAR_MAXIMUM];
} PCI_REBAR_LIST, *PPCI_REBAR_LIST;

FORCEINLINE
ULONGLONG
PciRebarLength(
    _In_ ULONG SizeIndex)
{
    ASSERT(SizeIndex < 64 - PCI_REBAR_SIZE_SHIFT);
    return 1ULL << (SizeIndex + PCI_REBAR_SIZE_SHIFT);
}

FORCEINLINE
ULONG
PciRebarLargest(
    _In_ const PCI_REBAR_ENTRY *Entry)
{
    ULONG Index = Entry->SizeIndex;
    ULONG Next;

    for (Next = Index + 1; Next < 64 - PCI_REBAR_SIZE_SHIFT; Next++)
    {
        if (Entry->Sizes & (1ULL << Next))
            Index = Next;
    }
    return Index;
}

FORCEINLINE
VOID
PciRebarReadList(
    _In_ PPCI_REBAR_READ Read,
    _In_ PVOID Context,
    _Out_ PPCI_REBAR_LIST List)
{
    ULONG Offset = 0x100, Header, Capability, Control, Count = 0, Index, Hops;

    ASSERT(Read != NULL);
    RtlZeroMemory(List, sizeof(*List));
    for (Hops = 0; Hops < (0x1000 - 0x100) / 8; Hops++)
    {
        if (Offset < 0x100 || Offset > 0x1000 - sizeof(Header) ||
            Read(Context, &Header, Offset, sizeof(Header)) != sizeof(Header) || Header == 0 || Header == MAXULONG)
        {
            return;
        }
        if ((Header & 0xFFFF) == 0x0015)
            break;
        Offset = (Header >> 20) & 0xFFC;
    }
    if (Hops == (0x1000 - 0x100) / 8)
        return;

    for (Index = 0; Index == 0 || Index < Count; Index++)
    {
        PPCI_REBAR_ENTRY Entry = &List->Entries[List->Count];
        ULONG At = Offset + 4 + Index * 8;

        if (At > 0x1000 - 8 || Read(Context, &Capability, At, sizeof(Capability)) != sizeof(Capability) ||
            Read(Context, &Control, At + 4, sizeof(Control)) != sizeof(Control) || Control == MAXULONG)
        {
            return;
        }
        if (Index == 0)
            Count = min((Control >> 5) & 7, PCI_REBAR_MAXIMUM);
        if (Count == 0)
            return;
        if ((Control & 7) >= PCI_TYPE0_ADDRESSES || PCI_REBAR_CONTROL_SIZE(Control) >= 64 - PCI_REBAR_SIZE_SHIFT)
            continue;
        Entry->Sizes = (Capability >> 4) | ((ULONGLONG)(Control >> 16) << 28);
        Entry->ControlOffset = (USHORT)(At + 4);
        Entry->Bar = (UCHAR)(Control & 7);
        Entry->SizeIndex = (UCHAR)PCI_REBAR_CONTROL_SIZE(Control);
        List->Count++;
    }
    ASSERT(List->Count <= PCI_REBAR_MAXIMUM);
}
