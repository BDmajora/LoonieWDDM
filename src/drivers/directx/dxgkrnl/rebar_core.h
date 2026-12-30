/*
 * PROJECT:     LiberNT DirectX Graphics Kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Asks for the whole video memory of a card with a Resizable BAR
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#pragma once

#include <ntddk.h>
#include <libernt/pcirebar.h>

/* Returns a longer list to use in place of this one, or NULL to keep it. A register at BootWindow keeps its address. */
PIO_RESOURCE_REQUIREMENTS_LIST
DxgkRebarCoreEnlarge(
    _In_ PIO_RESOURCE_REQUIREMENTS_LIST Requirements,
    _In_ const PCI_REBAR_LIST *Rebar,
    _In_ ULONGLONG BootWindow);
