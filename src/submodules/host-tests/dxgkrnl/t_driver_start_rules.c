/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     What a driver has to offer at the WDDM version it declares, as Windows 11 accepts it
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "drivers/directx/dxgkrnl/adapter_start_core.c"
#include <hostrt.h>

int main(void)
{
    static const struct {ULONG Wddm, Interface; BOOLEAN BothRefused;} Versions[] =
    {
        {0x2000, 0x5023, FALSE}, {0x2100, 0x6003, FALSE}, {0x2200, 0x700A, FALSE}, {0x2200, 0x11007, FALSE},
        {0x2300, 0x8001, FALSE}, {0x2400, 0x9006, FALSE}, {0x2400, 0xB004, FALSE}, {0x2500, 0xA00B, TRUE},
        {0x2500, 0xB004, TRUE}, {0x2600, 0xB004, TRUE}, {0x2700, 0xC004, TRUE}, {0x2800, 0xD001, TRUE},
        {0x2900, 0xE003, TRUE}, {0x3000, 0xF003, TRUE}, {0x3100, 0x10004, TRUE}, {0x3200, 0x11007, TRUE},
    };
    ULONG Index, Formats, Sources;
    NTSTATUS Status, Expected;

    for (Index = 0; Index < RTL_NUMBER_OF(Versions); Index++)
    {
        for (Formats = 0; Formats < 4; Formats++)
        {
            DXGK_ADAPTER_START_CAPS Caps = {0};

            Caps.InterfaceVersion = Versions[Index].Interface;
            Caps.WddmVersion = Versions[Index].Wddm;
            Caps.NumberOfVideoPresentSources = 1;
            Caps.HasUpdateMonitorLinkInfo = TRUE;
            Caps.HdrFP16Scanout = (Formats & 1) != 0;
            Caps.HdrARGB10Scanout = (Formats & 2) != 0;
            Expected = Formats == 3 && Versions[Index].BothRefused ? STATUS_INVALID_PARAMETER : STATUS_SUCCESS;
            Status = DxgkAdapterStartValidateCaps(&Caps);
            HOST_CHECK_MSG(Status == Expected, "WDDM %x, interface %x, formats %u: %08x instead of %08x",
                           (unsigned)Versions[Index].Wddm, (unsigned)Versions[Index].Interface, (unsigned)Formats, (unsigned)Status, (unsigned)Expected);
        }
        for (Sources = 0; Sources < 2; Sources++)
        {
            DXGK_ADAPTER_START_CAPS Caps = {0};

            Caps.InterfaceVersion = Versions[Index].Interface;
            Caps.WddmVersion = Versions[Index].Wddm;
            Caps.NumberOfVideoPresentSources = Sources;
            Expected = Sources != 0 && Versions[Index].Wddm >= 0x3200 ? STATUS_REVISION_MISMATCH : STATUS_SUCCESS;
            Status = DxgkAdapterStartValidateCaps(&Caps);
            HOST_CHECK_MSG(Status == Expected, "WDDM %x, %u sources without link information: %08x instead of %08x",
                           (unsigned)Versions[Index].Wddm, (unsigned)Sources, (unsigned)Status, (unsigned)Expected);
        }
    }
    return HOST_CHECK_DONE();
}
