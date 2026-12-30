# Status

State on 29 December 2026. The rows of the first table without a date are from the build of 28 December, called wddm92.

## In short

- With the emulated card, the tested parts agree with Windows 11, except for the differences listed below.
- **It is not a complete WDDM 3.2.** Drivers up to 3.2 start and get the calls of their version, but several features of recent versions are missing.
- **It is not proven on real graphics cards.**

## What has been shown

| Check | Result |
|---|---|
| Emulated card, full set | 37 tests, 0 failures, no failed assertion |
| Emulated card, power and memory rounds | 46 test runs in 10 starts of the machine, 0 failures |
| Emulated card on PCI Express, 29 December | Resizable BAR, MSI-X, power components, loss of settings in D3, remapping: 0 failures |
| Host tests of graphics kernel, win32k and PCI, 29 December | 165 programs, 0 failed |
| Kernel-mode tests of the graphics kernel | 61 programs, 0 failed |
| C host tests of the graphics kernel | 129 programs, 0 failed |
| Python host tests in this repository | 23 programs, 0 failed |
| Monitor settings and DirectDraw programs | 33 programs, 0 failed |
| DXGI, Direct3D 9 and 11, compositor and GDI programs | 273 programs, 9 with failures, listed below |
| D3DKMT programs, 32-bit and 64-bit | Match Windows 11 except for the differences listed below (earlier build, wddm89) |

`colors`, `borderless` and other names are tests of the emulated card. A pass means that LiberNT treated that driver as expected. Results of single tests on Windows 11, before and after are in [`WDDM.md`](../src/media/doc/WDDM.md).

## Missing features

| Feature | State |
|---|---|
| Native fences, user-mode submission | Off, as on the Windows build used for comparison. Nothing could be measured, and they would not work |
| Linked cards (SLI and similar) | Missing |
| Hybrid graphics in laptops | Missing |
| GPU partitioning for virtual machines | Missing |
| Miracast | Missing |
| Built-in panels | Link and orientation are used. Native timing, colorimetry and DisplayID are not |
| Direct output of borderless games | Direct3D 11, 8-bit and upright only. The compositor draws the rest |
| Overlay planes and direct output with HDR | Off while HDR is on |
| Clones with display-only drivers | Missing |
| Dependent engines with hardware scheduling | Not reset together |
| Suspending contexts around mode changes | Not done. Drivers are allowed to go without it |
| Idle card | Engines and memory lose power. The whole card is never sent to D3 while a system runs |
| Remapping (IOMMU) | Works per card. No fault reports, identity ranges or interrupt remapping |
| Resizable BAR of the boot card | Grows only when its address can stay |
| Power states of engines (`SetPowerPState`) | Never requested |
| Hardware flip queue | One flip at a time, as Windows did in every test |

## Not proven

- **Any real card.** Especially the first flip that waits for the refresh on a GTX 960, which never completed there.
- **G-Sync, FreeSync and Adaptive-Sync.** Tearing flips reach the driver, but no such monitor or driver was tested.
- **Full-screen speed of Plants vs. Zombies and Peggle** on a real card. Look at `C:\ddraw.log`.
- **HDR colours by eye.** Only the values are tested.
- **Resizable BAR, D3 and remapping on real boards.** Firmware and chipsets add rules that the emulator lacks.
- **System sleep.**
- **arm64 and i386 systems.** Both build. Only amd64 was run, with 32-bit and 64-bit programs.

## Programs that still fail

| Test | Failures | Windows 11 | Reason |
|---|---|---|---|
| `gdi32 driver` | 17 | 0 | Shared ownership of a monitor is allowed while the compositor uses it. LiberNT's DXGI needs this for gamma |
| `dxgi dxgi` | 81 | 6 | Mostly full screen on a display with a single mode |
| `d3d9 device` | 36 | 2 | Mostly tiny YUY2 surfaces |
| `d3d11 geometry_patches` | 36 | 0 | The software renderer gives no output |
| `dwm_second` | 1 | skipped | The 32-bit test cannot see the 64-bit `dwm.exe` |
| `desktop_erase`, `dwmstack`, `flush_tree`, `progressive_blur` | 7 | 26 | They test LiberNT's own compositor; not investigated |

Two more failures of this run, `window_thread` and `render_stop`, were wrong expectations of the tests. Corrected, both pass on the same build.

Of 30 service programs, five fail (48 checks): `LockServiceDatabase`, `MaximumAllowedServiceAccess`, `QueryServiceConfig2`, `ServiceNetwork` and the Wine test `service`. The same checks fail on a build from before the changes to the service manager.

The Direct3D ones belong to LoonieDX, those of the compositor to the Desktop Window Manager work.

## Deliberate differences from Windows 11

- WDDM 2.0 drivers without GPU page tables are accepted, because the software drivers need it.
- From version 2.4 on, a full-screen game still owns its monitor while HDR is off. Windows leaves it to the compositor.
- Below 2.4, HDR returns after every full-screen game. Windows brings it back only after 8-bit ones.
- A flip whose refresh never comes is copied to the screen after two seconds. Windows resets the card.
- `CancelPresents` and `SharedPrimaryUnLockNotification` follow the answers of another Windows 11 build.
- A flip with `RestrictVidPnSource` is accepted.
- A driver that refuses the questions about power components starts without power management. Windows does not start it.
- All PCI Express controls are restored after D3, not only the payload size.

## Unexplained

- Why Windows refuses the emulated card when it has a built-in panel.
- Why Windows stops with 0x119, first parameter 0xD, in `display`, `intervals` and `heads` at version 3.1 and in `display` at 3.2.
- Why Windows never lets the emulated card show a borderless window directly.
- What the unnamed features that Windows reports as enabled stand for.
- Which Windows builds changed the two answers named above.

## Known faults

- Engine fences are numbered per adapter, not per engine.
- After a reset of the card, the log can show a vertical interrupt that could not be turned on again, and one failed desktop repaint. The picture returns.
- Input that arrives in the short time between the kernel and the window manager turning the monitors off is lost. This needs a change in the kernel.
- An application's hardware-queue flip that would have to be copied is refused.
