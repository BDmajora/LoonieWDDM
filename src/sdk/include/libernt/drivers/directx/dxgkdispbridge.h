/*
 * PROJECT:     LiberNT DirectX graphics kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Driver-specific VIDEO_MODE_INFORMATION flags of the display bridge
 * COPYRIGHT:   Copyright 2026 Ahmed ARIF <arif.ing@outlook.com>
 */

#pragma once

/* The framebuffer MAP_VIDEO_MEMORY returns is the system-memory shadow PresentDisplayOnly reads */
#define DXGK_DISP_DRIVERSPEC_SYSMEM_FB          0x0001
/* The monitor does not list the mode; EnumDisplaySettingsEx shows it only with EDS_RAWMODE */
#define DXGK_DISP_DRIVERSPEC_UNLISTED           0x0002
#define DXGK_DISP_DRIVERSPEC_ORIENTATION_SHIFT  8
#define DXGK_DISP_DRIVERSPEC_ORIENTATION_MASK   0x0300
#define DXGK_DISP_DRIVERSPEC_ORIENTATION_180    0x0200

#define DXGK_DISP_DRIVERSPEC_ORIENTATION(Flags) \
    (((Flags) & DXGK_DISP_DRIVERSPEC_ORIENTATION_MASK) >> DXGK_DISP_DRIVERSPEC_ORIENTATION_SHIFT)
#define DXGK_DISP_DRIVERSPEC_FROM_ORIENTATION(Orientation) \
    (((Orientation) << DXGK_DISP_DRIVERSPEC_ORIENTATION_SHIFT) & DXGK_DISP_DRIVERSPEC_ORIENTATION_MASK)

/* What dmReserved1 holds from DrvGetModes to win32k for such a mode */
#define DXGK_DISP_DEVMODE_UNLISTED              1
