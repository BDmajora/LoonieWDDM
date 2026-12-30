/*
 * PROJECT:     LiberNT PCI host tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     What the Resizable BAR header needs from the kernel headers
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <assert.h>
#ifndef ASSERT
#define ASSERT assert
#endif
#ifndef min
#define min(a, b) ((a) < (b) ? (a) : (b))
#endif
#ifndef MAXULONG
#define MAXULONG 0xFFFFFFFFu
#endif
#ifndef RtlZeroMemory
#define RtlZeroMemory(Destination, Length) memset(Destination, 0, Length)
#endif
#include "../../../../../sdk/include/libernt/pcirebar.h"
