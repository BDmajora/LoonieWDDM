/*
 * PROJECT:     LiberNT DirectX Graphics Kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Asks for the whole video memory of a card with a Resizable BAR
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "rebar_core.h"

#define TAG_DXGK_REBAR 'bRxD'

static
BOOLEAN
DxgkpRebarIsMemory(
    _In_ const IO_RESOURCE_DESCRIPTOR *Descriptor)
{
    return Descriptor->Type == CmResourceTypeMemory || Descriptor->Type == CmResourceTypeMemoryLarge;
}

static
ULONGLONG
DxgkpRebarLengthOf(
    _In_ const IO_RESOURCE_DESCRIPTOR *Descriptor)
{
    ASSERT(DxgkpRebarIsMemory(Descriptor));
    if (Descriptor->Type == CmResourceTypeMemory)
        return Descriptor->u.Memory.Length;
    if (Descriptor->Flags & CM_RESOURCE_MEMORY_LARGE_40)
        return (ULONGLONG)Descriptor->u.Memory40.Length40 << 8;
    if (Descriptor->Flags & CM_RESOURCE_MEMORY_LARGE_48)
        return (ULONGLONG)Descriptor->u.Memory48.Length48 << 16;
    return (ULONGLONG)Descriptor->u.Memory64.Length64 << 32;
}

static
VOID
DxgkpRebarEncode(
    _Out_ PIO_RESOURCE_DESCRIPTOR Descriptor,
    _In_ const IO_RESOURCE_DESCRIPTOR *Model,
    _In_ BOOLEAN Alternative,
    _In_ ULONGLONG Length,
    _In_ ULONGLONG Minimum,
    _In_ ULONGLONG Maximum)
{
    ASSERT(Length != 0 && (Length & (Length - 1)) == 0);
    ASSERT((Minimum & (Length - 1)) == 0);
    ASSERT(Maximum >= Minimum && Maximum - Minimum >= Length - 1);

    *Descriptor = *Model;
    Descriptor->Option = Alternative ? IO_RESOURCE_ALTERNATIVE : 0;
    Descriptor->Flags &= ~(CM_RESOURCE_MEMORY_LARGE_40 | CM_RESOURCE_MEMORY_LARGE_48 | CM_RESOURCE_MEMORY_LARGE_64);
    Descriptor->u.Memory.MinimumAddress.QuadPart = Minimum;
    Descriptor->u.Memory.MaximumAddress.QuadPart = Maximum;
    if (Length <= MAXULONG)
    {
        Descriptor->Type = CmResourceTypeMemory;
        Descriptor->u.Memory.Length = Descriptor->u.Memory.Alignment = (ULONG)Length;
    }
    else if (Length <= CM_RESOURCE_MEMORY_LARGE_40_MAXLEN)
    {
        Descriptor->Type = CmResourceTypeMemoryLarge;
        Descriptor->Flags |= CM_RESOURCE_MEMORY_LARGE_40;
        Descriptor->u.Memory40.Length40 = Descriptor->u.Memory40.Alignment40 = (ULONG)(Length >> 8);
    }
    else
    {
        Descriptor->Type = CmResourceTypeMemoryLarge;
        Descriptor->Flags |= CM_RESOURCE_MEMORY_LARGE_48;
        ASSERT(Length <= CM_RESOURCE_MEMORY_LARGE_48_MAXLEN);
        Descriptor->u.Memory48.Length48 = Descriptor->u.Memory48.Alignment48 = (ULONG)(Length >> 16);
    }
    ASSERT(DxgkpRebarLengthOf(Descriptor) == Length);
}

/* Writes the choices for the largest size of one register, before those it already has; first the address it has now */
static
ULONG
DxgkpRebarLargerChoices(
    _In_reads_(Count) const IO_RESOURCE_DESCRIPTOR *Choices,
    _In_ ULONG Count,
    _In_ ULONGLONG Length,
    _In_ ULONGLONG BootWindow,
    _Out_writes_(Count) PIO_RESOURCE_DESCRIPTOR Larger)
{
    ULONGLONG Current = 0, Minimum, Maximum;
    ULONG Index, Written = 0;
    BOOLEAN Boot = FALSE;

    for (Index = 0; Index < Count; Index++)
    {
        if (!DxgkpRebarIsMemory(&Choices[Index]) || DxgkpRebarLengthOf(&Choices[Index]) >= Length)
            return 0;
        if ((Choices[Index].Option & IO_RESOURCE_PREFERRED) && Current == 0)
        {
            Current = (ULONGLONG)Choices[Index].u.Memory.MinimumAddress.QuadPart;
            Boot = BootWindow != 0 && BootWindow >= Current && BootWindow - Current < DxgkpRebarLengthOf(&Choices[Index]);
        }
    }
    for (Index = 0; Index < Count && Current != 0 && (Current & (Length - 1)) == 0 && Written == 0; Index++)
    {
        Minimum = (ULONGLONG)Choices[Index].u.Memory.MinimumAddress.QuadPart;
        Maximum = (ULONGLONG)Choices[Index].u.Memory.MaximumAddress.QuadPart;
        if (!(Choices[Index].Option & IO_RESOURCE_PREFERRED) && Current >= Minimum && Current <= Maximum && Length - 1 <= Maximum - Current)
            DxgkpRebarEncode(&Larger[Written++], &Choices[Index], FALSE, Length, Current, Current + Length - 1);
    }
    /* TODO: move the boot screen with its register; the kernel keeps the address the firmware gave it */
    for (Index = 0; Index < Count && !Boot; Index++)
    {
        Minimum = (ULONGLONG)Choices[Index].u.Memory.MinimumAddress.QuadPart;
        Maximum = (ULONGLONG)Choices[Index].u.Memory.MaximumAddress.QuadPart;
        if ((Choices[Index].Option & IO_RESOURCE_PREFERRED) || Minimum > MAXULONGLONG - (Length - 1))
            continue;
        Minimum = (Minimum + Length - 1) & ~(Length - 1);
        if (Minimum > Maximum || Length - 1 > Maximum - Minimum)
            continue;
        DxgkpRebarEncode(&Larger[Written], &Choices[Index], Written != 0, Length, Minimum, Maximum);
        Written++;
    }
    ASSERT(Written <= Count);
    return Written;
}

PIO_RESOURCE_REQUIREMENTS_LIST
DxgkRebarCoreEnlarge(
    _In_ PIO_RESOURCE_REQUIREMENTS_LIST Requirements,
    _In_ const PCI_REBAR_LIST *Rebar,
    _In_ ULONGLONG BootWindow)
{
    PIO_RESOURCE_REQUIREMENTS_LIST Enlarged;
    PIO_RESOURCE_LIST List, NewList;
    ULONG ListIndex, Index, End, Entry, Total = 0, Added = 0, Written;
    SIZE_T Size;

    PAGED_CODE();
    ASSERT(Requirements != NULL);
    ASSERT(Rebar->Count <= PCI_REBAR_MAXIMUM);

    for (Entry = 0; Entry < Rebar->Count && PciRebarLargest(&Rebar->Entries[Entry]) == Rebar->Entries[Entry].SizeIndex; Entry++)
        NOTHING;
    if (Entry == Rebar->Count)
        return NULL;

    List = Requirements->List;
    for (ListIndex = 0; ListIndex < Requirements->AlternativeLists; ListIndex++)
    {
        Total += List->Count;
        List = (PIO_RESOURCE_LIST)(List->Descriptors + List->Count);
    }
    Size = FIELD_OFFSET(IO_RESOURCE_REQUIREMENTS_LIST, List) + Requirements->AlternativeLists * (SIZE_T)FIELD_OFFSET(IO_RESOURCE_LIST, Descriptors) +
           2 * (SIZE_T)Total * sizeof(IO_RESOURCE_DESCRIPTOR);
    Size = max(Size, sizeof(IO_RESOURCE_REQUIREMENTS_LIST));
    if (Size > MAXULONG)
        return NULL;
    Enlarged = ExAllocatePoolWithTag(PagedPool, Size, TAG_DXGK_REBAR);
    if (Enlarged == NULL)
        return NULL;
    RtlZeroMemory(Enlarged, Size);
    RtlCopyMemory(Enlarged, Requirements, FIELD_OFFSET(IO_RESOURCE_REQUIREMENTS_LIST, List));

    List = Requirements->List;
    NewList = Enlarged->List;
    for (ListIndex = 0; ListIndex < Requirements->AlternativeLists; ListIndex++)
    {
        NewList->Version = List->Version;
        NewList->Revision = List->Revision;
        NewList->Count = 0;
        for (Index = 0; Index < List->Count; Index = End)
        {
            const IO_RESOURCE_DESCRIPTOR *Private;

            End = Index + 1;
            while (End < List->Count && (List->Descriptors[End].Option & IO_RESOURCE_ALTERNATIVE))
                End++;
            Written = 0;
            /* The PCI driver ends the choices of a register with a private descriptor that names it */
            Private = End < List->Count ? &List->Descriptors[End] : NULL;
            if (Private != NULL && Private->Type == CmResourceTypeDevicePrivate && Private->u.DevicePrivate.Data[0] == 1)
            {
                for (Entry = 0; Entry < Rebar->Count; Entry++)
                {
                    ULONG Largest = PciRebarLargest(&Rebar->Entries[Entry]);

                    if (Rebar->Entries[Entry].Bar != Private->u.DevicePrivate.Data[1] || Largest == Rebar->Entries[Entry].SizeIndex)
                        continue;
                    Written = DxgkpRebarLargerChoices(&List->Descriptors[Index], End - Index, PciRebarLength(Largest), BootWindow,
                                                      &NewList->Descriptors[NewList->Count]);
                    break;
                }
            }
            NewList->Count += Written;
            Added += Written;
            RtlCopyMemory(&NewList->Descriptors[NewList->Count], &List->Descriptors[Index], (End - Index) * sizeof(IO_RESOURCE_DESCRIPTOR));
            if (Written != 0)
                NewList->Descriptors[NewList->Count].Option |= IO_RESOURCE_ALTERNATIVE;
            NewList->Count += End - Index;
        }
        List = (PIO_RESOURCE_LIST)(List->Descriptors + List->Count);
        NewList = (PIO_RESOURCE_LIST)(NewList->Descriptors + NewList->Count);
    }
    if (Added == 0)
    {
        ExFreePoolWithTag(Enlarged, TAG_DXGK_REBAR);
        return NULL;
    }
    ASSERT(Added <= Total);
    Enlarged->ListSize = (ULONG)max((SIZE_T)((PUCHAR)NewList - (PUCHAR)Enlarged), sizeof(IO_RESOURCE_REQUIREMENTS_LIST));
    ASSERT(Enlarged->ListSize <= Size);
    return Enlarged;
}
