# Fixes in other parts of Windows

A graphics driver arrives through an installer, a control program and Windows services. The NVIDIA, AMD and Intel installers were run on both systems with a card that has only the right PCI identity, and each difference was turned into a test. The changes are in [`patches/windows-subsystems.patch`](../patches/windows-subsystems.patch) and [`patches/graphics.patch`](../patches/graphics.patch).

| Part | What changed |
|---|---|
| Device installation (`setupapi`, `cfgmgr32`, `umpnpmgr`) | Device properties, change notifications, driver store folders, checks of INF files |
| Packages (`appxdeploymentclient`, `appresolver`, `appxsip`, `dism`, `kernelbase`) | Installing, provisioning, registering and starting packaged programs such as the vendors' control apps |
| Signatures (`wintrust`, `crypt32`) | Newer catalog files and signed packages |
| Services and thread pool | Lists of driver services, service names in MSI packages, Windows Runtime timers |
| WMI (`wminet_utils`, processor data) | Queries that installers make before they start |
| Network (`iphlpapi`) | Connectivity hints that tell an installer whether it is online |
| Shell and taskbar (`explorer`) | Each monitor's taskbar gives way to a full-screen program |
| Drawing (`d2d1`, `dwrite`) | SVG pictures, patch meshes, private font collections, layouts |
| USB hubs | Several ports that change at the same time |
| Full-screen DirectDraw (`ddraw`) | Faster 16-bit pictures, no permanent slow path after one failed present, and a log in `C:\ddraw.log` |

## Installers

| Vendor | Result in the virtual machines |
|---|---|
| NVIDIA 582.78 | Same pages and same end as on Windows 11: the driver is installed and reports code 43, because the card is not real |
| Intel | Installs, and its app starts. Some tiles of the performance page differ |
| AMD 26.12.1 | Installs. The companion package and a few logs still differ |

The packages step was changed after the last full run of the NVIDIA installer and the AMD companion. **They were not run again.**

## Full-screen DirectDraw games

Plants vs. Zombies and Peggle were slow in full screen with 3D acceleration on a GTX 960, but not in a window. Two causes that fit were fixed: the slow conversion of 16-bit pictures (32 ms, now 2.46 ms; Windows 1.04 ms) and a fallback that stayed on for good after one failure. **Whether this cures the games is not proven.** `C:\ddraw.log` tells: `engine 1` is the fast path and `engine 0` the fallback, followed by the time spent showing and waiting.
