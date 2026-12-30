# WDDM rewrite

Plan for replacing the WDDM kernel side of LiberNT piece by piece: `drivers/directx/dxgkrnl`, `drivers/directx/dxgmms2` and the WDDM bridge in `subsystems/win/win32k/drivers/wddm`. The order below is a proposal; the measurements are not.

## Method

1. Pick one module. Keep its two borders fixed: D3DKMT towards user mode, DXGKDDI towards the vendor's miniport.
2. Ask Windows 11 with a small program what it does. Run the 64-bit build: a 32-bit one measures WoW64 as well.
3. Turn the answers into tests that pass on Windows 11 and fail on LiberNT.
4. Write the new module as a `_core.c` state machine that the host tests can drive, plus a thin layer that touches the kernel and the miniport.
5. Run the same test binary on Windows 11, LiberNT before and LiberNT after, then drop the old file from the build.
6. Merge upstream between modules, never in the middle of one.

## What was measured (2026-12-25, Windows 11 build 26300.9457)

- 119 D3DKMT tests ran as 64-bit programs on Windows 11 and on LiberNT. None failed on LiberNT. Neither machine has a GPU, and many tests skip on Windows for that reason.
- Four of them fail on Windows. Two of those are a service timeout and a Vulkan instance that could not be created; no cause was looked for. The other two come down to two calls:
  - `SharedPrimaryUnLockNotification` after a lock of the same source: Windows `STATUS_INVALID_PARAMETER`, LiberNT `STATUS_SUCCESS`.
  - `CancelPresents` for an unknown composition surface: Windows `STATUS_SUCCESS`, LiberNT `STATUS_INVALID_PARAMETER`.

  The tests say another Windows 11 build gives LiberNT's answers. INFO_NEEDED: which build changed, and which one LiberNT follows.
- The other failures of the 32-bit run on Windows disappear in the 64-bit run. They describe WoW64, not the graphics kernel.

## Swap chain structures

`D3DKMT_ACQUIRESWAPCHAIN` and `D3DKMT_RELEASESWAPCHAIN` in `sdk/include/ddk/d3dkmthk.h` are too short for build 26300. A caller with the declared size gets an answer that depends on the bytes behind it. Offsets seen on x64, all by calling the functions with a zeroed 256-byte buffer:

| Structure | Offset | Seen |
|---|---|---|
| Acquire | 0, 8, 12 | handle, release-before-acquire, producer, as declared |
| Acquire | 64 | in: nonzero without a pointer gives `STATUS_INVALID_PARAMETER` |
| Acquire | 80 | out: buffer index, 0 then 1 |
| Acquire | 88, 104 | out: values that look like NT handles; the one at 104 was missing in one of six processes |
| Acquire | 120 | out: 1, then 2; looks like the fence value of the acquire |
| Release | 32, 48 | in: nonzero without a pointer gives `STATUS_INVALID_PARAMETER` |

INFO_NEEDED: the purpose of the two values, the fields at 16 to 63, the full sizes, and the 32-bit layout. Do not implement acquire and release on the present declarations.

## Emulated GPU

`modules/rostests/wddm` holds a PCI display adapter that exists only for these tests: the device (`device/testgpu.c`, a separate program that QEMU reaches through `vfio-user-pci`), its miniport (`driver`) and the tests (`user`, built as `wddmgpu_test.exe`). The device misbehaves on request: late, dropped and overtaken flips, lost v-blank interrupts, faults, hangs. The miniport records every call that dxgkrnl makes, and the monitor's picture is checked by its checksum.

Results, checks/failures. The number of checks varies with the calls recorded.

| Test | Windows 11 | LiberNT before | LiberNT after |
|---|---|---|---|
| `start` | 11/0 | 11/0 | 11/0 |
| `display` | 10477/0 | timeout | 3271/0 |
| `overtaken`: a mode set over pending flips | 2889/0 | 5614/5 | 23120/0 |
| `late` | 358/0 | - | 573/0 |
| `lost` | 349/0 | - | 614/0 |
| `dropped` | 350/0 | - | 501/0 |
| `memory`: contents, eviction, two devices | 1402/0 | 332/11 | 319/0 |
| `engine`: order, fences, held engine, patches | 767/0 | 855/7 | 849/0 |
| `preemption` | 92/0 | 67/12 | 84/0 |
| `fault` | 52/0 | 69/1 | 48/0 |
| `hang` | 36716/0 | 83/1 | 104/0 |
| `slow`, whole-GPU reset | 1738111/0 | 748165/2 | 733728/0 |
| `slow`, engine reset (`DriverOptions=4`) | 1665657/0 | 739810/4 | 704287/0 |
| `hang`, engine reset | 147/0 | 1 failure | 54/0 |
| `killed`: the owner of the screen dies with flips queued | 1948/0 | 951/2 | 1053/0 |
| `memory` with windows on the desktop | 1280/0 | 64 wrong values in 4 of 14 boots | 328/0 |
| `answers`: ownership, statistics, sources without a path | 2639/0 | failures, then timeout | 1819/0 |
| `gamma`: ramps, owners, adjustments | 1979/0 | 112/18 | 269/0 |
| `polls` | 3426378/0 | failures, then timeout | 2180894/0 |
| `polllimit` | 3538/0 | - | 782/0 |
| `clocks` | 25/0 | 28/6 | 25/0 |
| `power`: monitors off and on, options 0, 16 and 48 | 0 failures | timeout | 4470/0 |
| `yields`: preemption with GPU virtual addresses, option 48 | 353/0 | engine reset | 111/0 |
| `lists`: modes and monitors, option 256 | 7649105/0 | fails on every monitor | 16761/0 |
| `clone`: 144 Hz and 60 Hz, option 128 | 43041/0 | timeout | 54191/0 |
| `rates`, option 128 | 222563/0 | timeout | 1473/0 |
| `rotation`: turned monitors, option 512 | 14275/0 | 1264/2 | 12421/0 |
| `pointer`: hardware pointer, option 1536 | 3674/0 | 2491/20 | 2078/0 |
| `arrivals`: a second monitor comes and goes | 412704/0 | 3714/2 | 4525/0 |
| `joint_arrivals`: both monitors at once | 116/0 | timeout | 427/0 |
| `reversed_arrivals`: the same, the second one first | 66/0 | timeout | 247/0 |
| `link`: what a new monitor supports, option 2176 | 1257615/0 | 3318/9 | 3278/0 |
| `start` with the display interface of WDDM 2.2, option 6193 | 23/0 | timeout | 23/0 |
| `tearing`: flips that may tear and flips that are replaced, option 6193 | 29550/0 | 39682/6 | 343701/0 |
| `intervals`: flip intervals 0 to 4 and what replaces a waiting plane, option 6193 | 66262/0 | failures, then timeout | 45942/0 |
| `abandoned`: flips left behind by a device that gives its source back, and present counts, option 6193 | 420583/0 | 126571/16, counts wrong | 164526/0 |
| `borderless`: a Direct3D game in a window and in full screen, option 15361 | 3858/0 | 51403/14 | 213282/0 |
| `colors`: which monitors get HDR and what the driver sees of it, option 30769 | 66488/0 | 113 lines fail, then stuck | 1887088/0 |
| `hdrgame`: full-screen games of every pixel format with HDR on and off, option 31745 | 16523/0 | 485 lines fail | 14349/0 |
| `hdrmemory`: monitors that come and go keep their own choice of HDR, option 30769 | 67775/0 | 19 lines fail | 1568/0 |
| `neighbours`: a window beside a game on the main monitor, option 15361. 20 frames take 117 refreshes on Windows, 65 before, 36 after | 17212/1 (the time limit) | passes, slower | passes |
| `taskbars`: each monitor's taskbar and the windows that cover it, option 1 | 757/0 | timeout | 1681/0 |
| `colors` with driver version 3.1, option 30769 | 16551/0 | 1781956/20 | 1806042/0 |
| `hdrgame` with driver version 3.1, option 31745 | 13489 / 0 | fails: HDR goes off in full screen | 17637/0 |
| `borderless` with driver version 3.1, option 15361 | 4194/0 | n/a (the rule is that of Windows alone) | 121618/0 |
| `composedowner`: a program asks for the monitor the compositor uses | 3054/0 | timeout | 695/0 |
| `gamegamma`: gamma of full-screen games, option 31745 | 4074/0 | 1440/4 | 1306/0 |
| `game12`: `borderless` with Direct3D 12, option 539665 | 20673/0 | 76444/11 | 393643/0 |
| `gameformats`: which formats flip directly, Direct3D 11, option 15361 | 2470/0 | 2461/1 with 10 bits | 1142/0 |
| `game12formats`: the same with Direct3D 12, option 539665 | 2845/0 | 1271/3 | 1654/0 |
| `latency`: frames ahead of a game that waits for its turn, option 15361 | 3376/0 | 1858/1 | 2919/0 |
| `latency12`, option 539665 | 4108/0 | no refresh count | 1664/0 |
| host test `dxgkrnl.driver_start_rules`: which versions and caps are refused | n/a (host-native) | fails | passes |
| host test `dxgkrnl.submit_during_reset`: an urgent packet waiting when a claim is given back | n/a (host-native) | 2 checks fail | passes |
| `releases` and `desktop` with a Direct3D driver that refuses a device, option 1 | 508321/0, 455/0 | TIMEOUT | 7605/0, 108/0 |

`DriverOptions=1` turns on overlay planes; `display`, `dropped`, `late`, `lost` and `overtaken` pass there on both systems.

### What Windows 11 does with this device

Start:

- An INF without `UserModeDriverName` stops the device with code 43.
- WDDM 2.0 and 2.1 caps without GpuMmu or IoMmu are refused with code 43. LiberNT accepts them, because its own `hdgfx`, `softgpu` and `rdpvdd` report such caps.
- `EnumVidPnCofuncModality` has to set `RotationSupport.Offset0` next to `Identity`, or bug check 0x113 follows.
- `D3DKMTCreatePagingQueue` returns `STATUS_NOT_IMPLEMENTED` for a WDDM 1.x driver. The reported driver version is `DXGK_DRIVERCAPS.WDDMVersion`.

- A driver with `SupportMultiPlaneOverlay` also has to set `SupportDirectFlip`, or the start is refused.
- A WDDM 2.0 driver needs `DxgkDdiCalibrateGpuClock` and `DxgkDdiSetStablePowerState`, or code 43 follows. GPU page tables are used only with `DXGK_PHYSICALADAPTERCAPS.Flags.GpuMmuSupported`.
- With GpuMmu the start continues with `CreateProcess` for the paging process, `CreateDevice`, `CreateContext`, `UpdatePageTable` through the CPU with `InitialUpdate`, and `SetRootPageTable`. Paging and DMA buffers have to be in an aperture segment.

Scheduler:

- An engine gets at most two buffers. Each is patched and submitted as a pair, right before it is dispatched. `DxgkDdiPatch` is left out when no address changed.
- Fences count per engine. LiberNT still counts them per adapter.
- Ready work of a higher priority waits about 14 ms for an engine that is full of lower work; then `DxgkDdiPreemptCommand` follows. The returned buffers are patched again and get new fences.
- With GPU virtual addresses the engine is preempted once as well. The packet of the higher priority goes first; the interrupted ones are submitted again with new fences and `DXGK_SUBMITCOMMANDFLAGS.Resubmission`.

Failures:

- A DMA fault ends the device (`ERROR_DMAFAULT`) without a reset of the GPU, and the engine goes on with the next buffer.
- A hang: `QueryCurrentFence`, `CollectDbgInfo` (0x117), `ResetFromTimeout`, `RestartFromTimeout`. The guilty device becomes `HUNG`, the others `RESET`; rendering on a lost device returns `STATUS_DEVICE_REMOVED`.
- Before `DxgkDdiResetEngine` comes `CollectDbgInfo` (0x141).
- `slow`: a job that runs past the timeout. Without per-engine resets the GPU is reset at once, with no preemption request. With them, `QueryDependentEngineGroup` and `PreemptCommand` follow about every two seconds, and a job that yields is submitted again with a new fence; its device stays active. Windows still resets the engine at some of these preemptions (the 7th to the 35th in eight runs, no pattern in count or time), which looks like a race of its own. LiberNT never resets an engine that yields, as the documentation has it.
- A flip that never completes ends in the same reset. A mode set waits for pending flips first.

Memory:

- Windows never asks a driver without GDI acceleration for a `GDISURFACE`: window contents stay in system memory. LiberNT still uses such a surface when the driver offers an aperture segment for it, because `hdgfx` and the Raspberry Pi drivers depend on it. In local memory it is refused, and win32k takes a section.
- GDI draws through a fixed pointer, so eviction leaves an allocation with `PersistentCpuMapping` in local memory where it is. It used to move, and the text cursor of a console then blinked in memory that belonged to another program.

Presentation:

- An exclusive owner that releases its source or dies: `SetVidPnSourceVisibility(FALSE)` first, then its primaries are destroyed. A pending flip is discarded.

- `D3DKMTReleaseProcessVidPnSourceOwners` for a living process hides every lit source of the adapter, without a commit, when the process owns a source exclusively. A process that owns nothing, or only shared or emulated, causes no call, and a second release hides nothing. The desktop is back on every monitor within about 1.5 seconds.
- An exclusive owner that destroys one of its primaries has to set a mode again; its flips return `STATUS_GRAPHICS_PRESENT_MODE_CHANGED` until then. So does the first flip of a new owner.
- The compositor is a shared owner like any other: a program that asks for shared ownership of its monitor gets `STATUS_GRAPHICS_VIDPN_SOURCE_IN_USE` (winetest `gdi32 driver`, 363/0, before 363/17).
- A source has a normal owner and, apart from it, an emulated one. A shared owner yields to an exclusive one, not to another shared one. Without a path a source cannot be owned (`STATUS_GRAPHICS_SOURCE_NOT_IN_TOPOLOGY`).
- `D3DKMTPresent` refuses a flip with `RestrictVidPnSource`. LiberNT's own Direct3D and win32k use that combination, so LiberNT accepts it.

Desktop:

- The frames of the compositor reach every lit source, whichever source the desktop started on. Windows writes them to a staging surface with paging transfers and copies them to the primary with `DxgkDdiPresent`. LiberNT copies with the CPU to the staging surface.
- A painted window arrives bit for bit. The fourth byte of a pixel is either 0 or 255.
- With GPU page tables an allocation is mapped into an aperture segment only when the driver set `AccessedPhysically`.
- Monitors that arrive together are placed to the right of the others and of each other.
- An arriving monitor is committed once, with `D3DKMDT_MCC_ENFORCE` and a primary, and the sources already lit are left alone. Of two monitors that arrive before either has a mode, the output the driver enumerated first gets source 0, whichever was plugged in first and whatever else the driver would accept.
- An output with `HpdAwarenessInterruptible` is asked for its status once, at the start, with `NonDestructiveOnly` 0. After `DxgkCbIndicateChildStatus` it is not asked again; only its descriptor is read.

Modes:

- Every source that changes gets a `CommitVidPn` of its own, never `D3DDDI_ID_ALL`, and each commit names the primary of its source. A source that lost its path comes first, with `D3DKMDT_MCC_IGNORE` and no primary; the others are committed with `D3DKMDT_MCC_ENFORCE`.
- A lit source is hidden before its commit, then gets its address, then becomes visible. The same modes again commit nothing.

Monitor power:

- Off: every visible source is hidden, every source gets a commit with `PathPowerTransition`, without a path and without a primary, every source is hidden again, and then `DxgkDdiSetPowerState` puts each monitor in D3.
- On: D0 for each monitor, then for each source a commit with `PathPowerTransition` and its primary, the address, and the visibility.
- While they are off, flips, `WaitForVerticalBlankEvent`, `CheckMonitorPowerState` and `CheckVidPnExclusiveOwnership` return `STATUS_GRAPHICS_PRESENT_OCCLUDED`. `SetDisplayMode` succeeds without an effect.
- An exclusive owner loses its source and has to ask for it again.
- Input at any moment after `SC_MONITORPOWER` turns the monitors on again, also when it arrives before they are off. `GUID_CONSOLE_DISPLAY_STATE` always reports the state 1 afterwards, sometimes without the 0 in between.

Gamma:

- Every device keeps a ramp per source. The driver gets the ramp of the device that owns the source, exclusively or shared. A source without such an owner has the normal table (`i * 257`). `DxgkDdiUpdateActiveVidPnPresentPath` follows each `D3DKMTSetGammaRamp` and each change of the owner.
- A DXGI ramp reaches a driver that only reports `Gamma_Rgb256x3x16`.
- `D3DKMTAdjustFullscreenGamma` needs an exclusive owner. The scale has to be from 0.2 to 4.0, the offset less than 0.6 away from zero. The device keeps the adjustment. A table entry becomes `value * scale + 65535 * offset`, cut off and limited to 16 bits; a point of a curve is limited to 0 to 1. A scale of 1 with an offset of 0 leaves the ramp alone.

Polling the outputs (`D3DKMTPollDisplayChildren`):

- The strength of a poll grows from nondestructive, over nondestructive with `PollInterruptible` and destructive, to destructive with `PollInterruptible`. A poll is left out when one at least as strong ran in the last second.
- A poll that is left out returns `STATUS_GRAPHICS_POLLING_TOO_FREQUENTLY`. One that read a monitor descriptor and found nothing new returns `STATUS_ALREADY_COMPLETE`. With `SynchronousPolling`, `DisableModeReset` or `PollAllAdapters` both return success.
- Only a destructive poll reads the descriptors, 256 bytes from offset 0. `PollAllAdapters` with an adapter handle is refused.
- Not known: the status of a poll that finds a change. LiberNT returns success.

Answers for a source without a path:

| Call | Status |
|---|---|
| `CheckMonitorPowerState`, `CheckVidPnExclusiveOwnership` | `STATUS_GRAPHICS_PRESENT_MODE_CHANGED` |
| `GetMultisampleMethodList` | `STATUS_GRAPHICS_MODE_NOT_PINNED` |
| `SetSyncRefreshCountWaitTarget` | `STATUS_GRAPHICS_PRESENT_OCCLUDED` |

Other calls:

- A flip or mode set of a device that owns nothing returns `STATUS_GRAPHICS_NOT_EXCLUSIVE_MODE_OWNER`.
- `CheckVidPnExclusiveOwnership` returns `STATUS_GRAPHICS_PRESENT_UNOCCLUDED` on this device for a source nobody owns. Wine's tests saw both this and success on Windows 11; LiberNT returns success.
- The present statistics of a device (`D3DKMT_DEVICESTATE_PRESENT`) are zero before its first present and describe its last present afterwards, not the current refresh. `PresentCount` is the one the caller gave with `PresentCountValid`, or 0 without that flag.
- `QueryClockCalibration` fails with `STATUS_UNSUCCESSFUL` for a driver below WDDM 2.0, without asking it.
- `D3DKMTWaitForVerticalBlankEvent2` returns `STATUS_INVALID_PARAMETER` for more than 8 objects and `STATUS_ACCESS_DENIED` for an unknown handle.
- `D3DKMTGetSharedPrimaryHandle` gives a handle on every lit source while no source of the adapter has an exclusive owner. While one has, it succeeds with a handle of 0 on all of them. A source that does not exist returns `STATUS_INVALID_PARAMETER`.
- `D3DKMTSharedPrimaryUnLockNotification` returns `STATUS_INVALID_PARAMETER` for a lit source and succeeds for one that does not exist. What it returns after a lock is open.
- `D3DKMTCheckOcclusion` returns `STATUS_GRAPHICS_PRESENT_OCCLUDED` for a visible window whose rectangle, frame included, lies entirely on one monitor that has an exclusive owner. It succeeds for a window with one pixel outside, for one across two owned monitors, for a message window and for the desktop. No window returns `STATUS_INVALID_PARAMETER`.
- With an overlay driver, a source that is lit gets its first picture through `SetVidPnSourceAddress`.
- A new monitor starts at the highest refresh rate that a detailed timing of its base EDID block lists for its native size, also when the driver prefers another one. The rate has to lie within the monitor's range limits. Established and standard timings do not count for it.
- Modes and monitors, measured with the test `lists` on a supplied EDID (option 256):
  - The timings of CTA and DisplayID extensions, established timings III and CVT codes are not used. They count only when the driver adds them in `DxgkDdiRecommendMonitorModes`.
  - A mode of the driver is listed when the monitor or the driver's recommendation has its size at a rate no more than 0.3 % away. When the EDID has a range descriptor, an established or a standard timing, a mode is also listed when an EDID timing is wider (or as wide and at least as high) and the mode is below 62 Hz or not faster than that timing.
  - Range limits hold for all of these except a recommended mode: the refresh rate, the pixel rate, the lowest line rate below 60 Hz and the highest line rate from 62 Hz on.
  - The other modes appear with `EDS_RAWMODE` only, have `ValidatedAgainstMonitorCaps` clear and are refused with `DISP_CHANGE_BADMODE`.
  - GDI and `IntegerRefreshRate` round to the nearest whole number, but 1000/1001 rates of 24 and 30 Hz multiples get the number below (59.94 Hz is 59). If that is taken they get the nearest one. A mode whose number is taken for its size is dropped. A 59.94 Hz mode without a 60 Hz one is listed twice, as 59 and as 60 with `RoundedFakeMode`.
  - The modes keep the driver's order.
  - `CDS_ENABLE_UNSAFE_MODES` and `CDS_DISABLE_UNSAFE_MODES` work only alone. INFO_NEEDED: which unlisted modes the first one allows; its effect differed between runs, so LiberNT accepts the call and keeps refusing them.
- The primary of `D3DKMTSetDisplayMode` names the refresh rate. A listed one is committed once, one that is not listed changes nothing and succeeds. The desktop's own rate comes back with the desktop.
- Clone: one source has a path to each monitor, and each monitor keeps its own refresh rate. With 144 Hz and 60 Hz, a game that waits for every refresh runs at 144 Hz, `D3DKMTWaitForVerticalBlankEvent` follows 144 Hz, and the 60 Hz monitor shows the newest picture at each of its own refreshes.
  - The other source has no display. `SDC_TOPOLOGY_CLONE` and a supplied configuration of two paths from one source do the same, and displays of other adapters leave the desktop.
  - `QueryDisplayConfig` gives both paths one source mode; with `QDC_VIRTUAL_MODE_AWARE` each has its own. The topology of `QDC_DATABASE_CURRENT` is the clone.
  - When either monitor is unplugged, the other one goes on alone at its own rate. The clone comes back with it.
- Turned monitors (driver with `Rotate90`, `Rotate180` and `Rotate270` in the `RotationSupport` of the path):
  - The source mode, the primary and the signal keep the shape of the monitor; only the path carries the rotation. The desktop surface has the turned shape. Every copy to the primary is a `DxgkDdiPresent` with `Blt` and `Rotate`, also at 180 degrees, whose rectangles are all those of the desktop.
  - A desktop pixel at column c and row r of a desktop W wide and H high is shown at (r, W-1-c) for 90 degrees, (W-1-c, H-1-r) for 180 and (H-1-r, c) for 270.
  - `EnumDisplaySettingsEx` lists the modes of the current orientation, or with `EDS_ROTATEDMODE` all four for each size. `D3DKMTGetDisplayModeList` always lists all four, in the shape of the monitor.
  - `ChangeDisplaySettingsEx` wants the turned size. A size without `DM_DISPLAYORIENTATION` is looked up in the current orientation. Without support in the driver every turn is `DISP_CHANGE_BADMODE`.
  - `QueryDisplayConfig` and `SetDisplayConfig` use the shape of the monitor and the rotation of the path. The turned shape is `ERROR_BAD_CONFIGURATION`, and the rotation 0 means upright.
  - LiberNT copies the frames of the compositor to a turned primary instead of flipping to them, and refuses overlays there. A driver that offers only a quarter turn and not the identity, as `rpi5vc4` does for its panels, turns the scanout itself: its source has the shape of the desktop.
  - The hardware pointer is not turned: the driver gets its position on the desktop and its upright shape, and turns both itself.
  - INFO_NEEDED: the desktop image that `QDC_VIRTUAL_MODE_AWARE` gives for a turned path. The monitors of the test GPU get none from Windows.
- Hardware pointer, measured with the test `pointer` (option 1024): `DxgkDdiSetPointerShape` gets the size of the cursor, a packed pitch and the hot spot. `DxgkDdiSetPointerPosition` gets the top left corner, so the hot spot is already taken off. A shape goes to every source of the adapter, and the pointer is hidden on those it is not on. After `SetCursorPos` the position carries `Procedural`.
- `SetDisplayPrivateDriverFormat` always returns `STATUS_PROCEDURE_NOT_FOUND`.

Start and monitors of a driver with the display interface of WDDM 2.2, measured with the tests `start`, `arrivals` and `link`:

- `DxgkDdiSetTimingsFromVidPn`, `DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay3` and the connection reports are used only when `DXGK_DRIVERCAPS.WDDMVersion` is 2.2 or higher, whatever the interface version. Drivers of 2.3 and 2.4 get the same calls. The test driver does not start as 2.5 or 2.6: the calls end after `DxgkDdiControlModeBehavior` and a few queries (INFO_NEEDED).
- `DxgkDdiControlModeBehavior` is called once with `PrioritizeHDR` right after `DxgkDdiQueryChildRelations`, for every version.
- From 2.2 on, `DxgkDdiDisplayDetectControl` enables hot plug detection, then polls all targets, and `DxgkDdiQueryConnectionChange` is called until it returns `STATUS_ALREADY_COMPLETE`. `DxgkDdiQueryChildStatus` is never called. Below 2.2 it is called once for each target and `DxgkDdiDisplayDetectControl` is not.
- `DxgkDdiSetTimingsFromVidPn` has to queue a `LinkConfigurationSucceeded` change with a new identifier and indicate it, or the path fails with 0xC01E0339.
- `DxgkDdiUpdateMonitorLinkInfo` is called once for each arriving monitor, with everything it asks set to 0. With the interface of WDDM 2.6, `DxgkDdiSetTargetAdjustedColorimetry` comes before it, with a luminance of 5000 to 2700000 for a monitor that describes none.
- A standard allocation other than the primary must not be placed in video memory: Windows 11 stops with 0x7E in `dxgmms2` when it is locked. A primary in the aperture segment stops it with 0x119.

Flip intervals, measured with the tests `tearing` and `intervals`:

- `D3DKMTPresent` accepts the intervals 0 to 4 and returns `STATUS_INVALID_PARAMETER` for others. `D3DKMTPresentMultiPlaneOverlay3` with one plane accepts 0 and 1.
- A flip at interval N stays for N refreshes. The interval holds the next flip, not the flip itself, and an immediate flip does not wait for it.
- An immediate present reaches the driver with `FlipImmediate`. A lone plane at interval 0 does so only with `TrueImmediate`; without it the plane is programmed with `FlipOnNextVSync`, while `DxgkDdiPresent` still sees interval 0.
- A plane at interval 0 without `TrueImmediate` that still waits for its turn is dropped when any other flip is queued behind it, a plane or a present. The present statistics count it all the same.
- After the first flip of a new owner Windows calls `DxgkDdiSetVidPnSourceVisibility`. Flips presented before that are held until the next vertical blank.
- While a flip waits for its vertical blank, `D3DKMTEscape` may not reach the driver. A blank that never comes ends in a reset after two to three seconds. The tests therefore map the registers.

Giving a source back and full screen, measured with the tests `abandoned` and `borderless`:

- `D3DKMTSetVidPnSourceOwner` waits until the flip that the driver has is shown. The flips that the driver has not seen are dropped: they never count, and the device stays usable.
- A full-screen swap chain flips its own buffers. At interval 0 every frame is an immediate flip that waits for no blank. `DXGI_PRESENT_ALLOW_TEARING` returns `DXGI_ERROR_INVALID_CALL` there.
- When the flips that wait for no blank and may not tear come faster than the monitor, about two of them per refresh leave `D3DKMTPresentMultiPlaneOverlay3`: replaced flips keep their place in the queue until the flip before them is shown. LiberNT does the same, so it leaves those frames of a borderless window to the compositor.
- A display driver whose Direct3D driver refuses a device still shows the desktop. LiberNT composes it in software until the adapter restarts.

Direct3D driver (option 8192, `modules/rostests/wddm/umd`):

- The Direct3D 11 runtime asks for the caps 130, the versions twice, 128, 129, 131, 132 and 134, then creates the device with interface 000b000f and version 0000000a.
- Feature level 11_0 without the compute shader cap ends in `DXGI_ERROR_UNSUPPORTED` before the device is created. After it, every format is checked: one with sample counts but no `MULTISAMPLE_RENDERTARGET`, or a typeless one that lacks what its members offer, refuses the driver.
- Swap chain buffers that the driver marks as visible to the CPU are refused with `E_INVALIDARG`.
- A driver of WDDM 2.x has to bring its allocations in with a paging queue, or `pfnRenderCb` fails.
- INFO_NEEDED: Windows answers 0 for `KMTQAITYPE_DIRECTFLIP_SUPPORT` and `KMTQAITYPE_MULTIPLANEOVERLAY_SUPPORT` whatever the test GPU reports, so the compositor of Windows never hands the monitor to a borderless window there. LiberNT answers what the driver reports.

Direct output of a borderless window, LiberNT's own design because Windows keeps the test GPU composed:

- The compositor's source is lent to the device of a flip-model Direct3D 11 or Direct3D 12 swap chain whose window covers the monitor with nothing above it (`IOCTL_RXGK_LENDSOURCE`, `DWM_ROUTINE_DIRECTOUTPUT`). There is no mode change and the monitor never goes dark.
- Presents at interval 1 to 4 and presents that may tear go to the driver, the latter with `FlipImmediate`, which a variable refresh rate needs. Every frame is published as well, so the compositor has it when it takes the monitor back.
- The loan ends as soon as anything appears above the window, the window changes, or a program asks for the source.
- 8-bit, 10-bit and FP16 frames qualify while their color space is the default of the format. The surfaces on the monitor are BGRA; a shader turns FP16 frames into sRGB. HDR10 color spaces and outputs in HDR stay with the compositor, which alone knows the white level of the desktop.
- Direct3D 11 publishes 10-bit and FP16 frames as they are. Before, the driver flattened them to 8 bits, and nothing brighter than white reached the compositor.
- A swap chain with a waitable object is held back to one frame ahead of the monitor, flipped directly or composed. A game that allows two frames gets one all the same.
- DXGI and `DwmGetCompositionTimingInfo` read the refresh count from `D3DKMT_DEVICESTATE_PRESENT_DWM`. `D3DKMT_DEVICESTATE_PRESENT` describes the last present of the device that asks, and theirs presents nothing.
- Gamma of a full-screen game goes through the compositor, which shows it as long as the game is in front. The driver gets the curve as `D3DDDI_GAMMARAMP_DXGI_1`, and an identity ramp of 256 entries when the game goes back to a window.

Driver versions 2.2 to 3.2, set with the registry values `DriverVersion` and `InterfaceVersion` of the test driver. What follows depends on the version in `DXGK_DRIVERCAPS.WDDMVersion`, not on the interface:

- From 2.4 on, exclusive full screen of a Direct3D game is only a name: the compositor keeps the output, the monitor stays in or out of HDR, and interval 0 gives no immediate flips. LiberNT leaves HDR alone in the same way, but lets the game own the output while HDR is off, because its frames then reach the monitor sooner.
- A Direct3D 12 game never owns the output, not even with a driver of 2.3: its buffers are no primaries, and full screen is a window that covers the monitor. LiberNT does the same.
- From 2.5 on, a driver that sets both `HdrFP16ScanoutSupport` and `HdrARGB10ScanoutSupport` is refused with code 43 and `STATUS_INVALID_PARAMETER`.
- From 2.5 on, `DxgkDdiSetTargetAdjustedColorimetry` is called again for every active monitor after each mode set. Windows repeats the call up to four times; LiberNT makes it once.
- At 3.1, no mode is set on any monitor when `DxgkDdiUpdateMonitorLinkInfo` is missing (which version starts this is not measured). At 3.2, such a driver is refused with code 43 and `STATUS_REVISION_MISMATCH` (reason 19, `StartAdapter_DxgkDdiUpdateMonitorLinkInfoIsNull`), whether or not it has the feature interface; with the call it starts, also without that interface (test driver value `LinkInfo`). LiberNT refuses at 3.2 as well and lights the monitors of older drivers.
- No picture appears from a driver of 3.1 without a Direct3D driver.
- From 2.2 on with GPU page tables, `DxgkDdiRender` gets no physical addresses and `DxgkDdiPatch` is not called. LiberNT still gives both.
- The interface of WDDM 2.7 and later turns the vertical blank interrupts of all outputs on and off with one `DxgkDdiControlInterrupt3` call for `D3DDDI_ID_ALL`.
- With version 3.2, but without a Direct3D driver, every frame of the compositor is refused with `STATUS_GRAPHICS_SETDISPLAYMODE_REQUIRED`. With a Direct3D driver (options 145409) modes are set and pictures shown, so the comparison covers 3.2 as well.
- What of 3.1 and 3.2 cannot be compared: with the Direct3D driver of the test GPU, which draws nothing, the picture checks of `rotation` wait forever on both systems; without it Windows shows no picture. `display`, `intervals` and `heads` with overlay planes stop Windows at 3.1, and `display` at 3.2, with 0x119, first parameter 0xD (cause unknown, INFO_NEEDED). LiberNT passes them: at 3.1 `display` 5001/0, `heads` 4309/0, `intervals` 20536/0, `rotation` 13541/0 (option 7681); at 3.2 `display` 2094/0, `rotation` 15210/0 (option 138753).
- A driver with the display interface of WDDM 2.2 gets its modes through `DxgkDdiSetTimingsFromVidPn` alone. A test that waits for `DxgkDdiCommitVidPn` waits forever.

HDR, measured with the tests `colors` (option 30769), `hdrmemory` (option 30769) and `hdrgame` (option 31745):

- A monitor can show HDR only when the driver has the display interface of WDDM 2.2, the link reports `HighColorSpace`, the descriptor offers SMPTE ST 2084, and the descriptor declares at least 10 bits. With EDID 1.4 the depth comes from byte 20, with EDID 1.3 from the deep color flags of the HDMI vendor block. BT.2020 colors alone are not enough.
- Switching HDR on is one mode set: the wire goes to BT.2020 with ST 2084 and 10 bits per channel, also for a 12-bit monitor. The source mode is not committed again; instead the compositor flips FP16 surfaces, described as linear BT.709 (`RGB_FULL_G10_NONE_P709`) with white level 0 and without metadata.
- The white of the desktop goes from 80 to 240 cd/m2 (`DISPLAYCONFIG_SDR_WHITE_LEVEL` 1000 and 3000).
- When the driver offers only 8-bit source modes, HDR becomes enabled by the user but never active.
- `DxgkDdiSetTargetAdjustedColorimetry` is called once for each arrival, before `DxgkDdiUpdateMonitorLinkInfo`. Without luminance in the descriptor the driver gets 0.5, 270 and 270 cd/m2. Luminance codes become 500000 * 1.0219^(code % 32) * 2^(code / 32) ten-thousandths of a cd/m2, truncated.
- Turning HDR on or off for a monitor that cannot show it returns `ERROR_NOT_SUPPORTED`.
- Not measurable: the pixels Windows composes, because the Direct3D driver of the test GPU has no shaders and Windows refuses HDR without it. LiberNT follows Microsoft's documentation: linear values, 1.0 for 80 cd/m2, each window converted before it is blended. The test `whitelevel` checks this on LiberNT with option 30769 and a compositor built to draw in software.
- The choice belongs to the monitor, not to the output, and survives a restart: `HDREnabled` in `GraphicsDrivers\MonitorDataStore\<maker><product><serial>_<week>_<year>_<checksum>`, for example `LBN00A2162_01_07EA_EE`. The key appears with the first choice.
- The color space of a flip follows from the pixels alone, in full screen as on the desktop: FP16 is `RGB_FULL_G10_NONE_P709`, also with HDR off; 8 and 10 bits are `RGB_FULL_G22_NONE_P709`, even after `SetColorSpace1` with an HDR10 color space. White level and metadata are never given.
- Below version 2.4, while a full-screen game with 8 or 10 bits owns the output, HDR is inactive (the wire goes back to BT.709, still with 10 bits). An FP16 game leaves HDR on.
- `CheckColorSpaceSupport` does not depend on HDR: 0, 2, 3, 12, 14, 17, 20 and 21 for 8 and 10 bits, only 1 for FP16.

Below version 2.4 LiberNT differs on purpose in two places: it returns to HDR after every full-screen game, where Windows does so only after one with 8 bits, and it shows full-screen HDR10 games through the compositor, which converts them, where Windows with this driver shows them as if they were sRGB.

Taskbars, measured with the test `taskbars`:

- Each monitor's taskbar goes to the bottom while the front window of that monitor covers it, active or not, and comes back afterwards.
- Tool windows and windows always on top do not count as the front window unless they cover the monitor. A smaller window of the same thread leaves the taskbar down; one of another thread brings it back.

Disabling:

- A lit source is hidden and committed away first. Allocations, contexts, devices and processes follow, and `DxgkDdiStopDevice` comes last.
- Handles of a disabled adapter return `STATUS_DEVICE_REMOVED`, and each can still be destroyed once.

Synchronization objects:

- Mutexes, semaphores and fences belong to the process and survive their device; a monitored fence dies with it.
- A wait is accepted only after the matching signal was queued.

### Open

- `Procedural` is never set for a pointer that a program moved: `DrvMovePointer` does not tell the two apart.
- When one monitor of a clone is unplugged, Windows brings the displays of other adapters back: in the layout it remembers for the monitors that are left, or else to the right of the desktop. When the monitor returns, they leave again. LiberNT shows them again only when the desktop is extended.
- A clone supplied from the second source keeps that source; Windows moves it to the first one.
- An arriving monitor that gives the desktop source another size commits it without a primary (TODO in `DxgkpCommitSources`).
- Windows reads the descriptor of a new monitor three times: 256 bytes from 0, then 128 from 0 and 128 from 128. LiberNT reads the blocks it needs.
- Drivers with `DxgkDdiSetTimingsFromVidPn` and display-only drivers keep their paths while the monitors are off; what Windows does with them is not measured.
- System sleep is not tested.
- Built-in panels: Microsoft documents that `DXGK_QUERYINTEGRATEDDISPLAYOUT2` describes the link of a panel instead of `DxgkDdiUpdateMonitorLinkInfo`, and that its fields override the EDID. LiberNT follows this for `LinkCapabilities` and `DitheringSupport` and for the orientation (test `panel`, option 292865). `NativeTiming`, `Colorimetry`, a DisplayID descriptor and the WDDM 2.3 query are not used yet.
- INFO_NEEDED: what Windows 11 wants from a driver with a built-in panel. It refuses the test GPU with code 43, reason `StartAdapter_DpiFdoEnumChildDevicesFailed`, `STATUS_NOT_SUPPORTED`, right after `DxgkDdiQueryChildRelations`, as soon as an output is `TypeIntegratedDisplay` or a `TypeVideoOutput` of type internal, LVDS or embedded DisplayPort. An external output that is always connected starts. These make no difference: hot-plug awareness, descriptor length, ACPI identifier, driver versions 2.0 to 2.6, `DxgkDdiQueryInterface`, `DxgkDdiNotifyAcpiEvent`, being the only display adapter. So nothing about panels is compared with Windows.
- When the kernel turns the monitors off for idleness, it tells the drivers before win32k. Input in between is still lost. This needs a change in the kernel.
- A power change of the adapter releases the placement that GDI still draws into (`DxgkpVidMmPrepareForIdle`).
- An owner that shows DMA flips is not hidden when it leaves.
- `D3DKMTDestroyDevice` returned `STATUS_DEVICE_BUSY` once in the `engine` test. It has not come back. Each preempted packet with GPU virtual addresses used to leak its fence slot, which could end in this status; that is fixed (`t_preempted_fence.c`).
- A flip whose vertical blank never comes is copied to the shared primary after two seconds. Windows resets the GPU.
- Overlays at interval 0 with several planes, `D3DKMTPresentMultiPlaneOverlay` and its second version, and planes at interval 0 from different devices are not measured.
- `FlipImmediateNoTearing` belongs to drivers of WDDM 2.6 and is not measured.
- Direct output is missing for turned monitors (Windows composes these too unless the game turns its frames itself), for outputs in HDR, and for frames at interval 0 that may not tear. These stay composed.
- Direct3D 11 games on the test GPU stop Windows with 0x119, first parameter 0xD, when the options of the Direct3D 12 driver are set (cause unknown, INFO_NEEDED). The two are tested separately.
- Windows counts next to no refreshes of the test GPU and shows a game none, so the refresh count and the frames ahead of a directly flipped game are checked on LiberNT only.

## Order

| Step | Module | Now | Why at this place |
|---|---|---|---|
| 1 | Presentation and flips | `present.c`, 8.4k lines, and the scan-out part of `display.c` | Holds the known hardware fault: on the GTX 960 the first flip synchronised to the refresh never latches, while immediate flips do. Marked gap: a flip that the GPU carries out is counted when submitted, not when shown. |
| 2 | Modes and VidPN | `vidpn.c` and `display.c`, 19k lines | Step 1 needs a defined order between a mode set and a pending flip. |
| 3 | Scheduler | `vidsch.c` and `context_order.c`, 8k lines | `dxgmms2` already decides the order of work; the rest of the scheduler still sits in `dxgkrnl`. |
| 4 | Video memory | `vidmm.c`, `gpuva.c` and `paging.c`, 29k lines | Same split. The largest risk, so it comes after the scheduler has settled. |
| 5 | Adapter, PnP, power | `adapter.c` and `pnp.c`, 23k lines | Mostly glue between the modules above. |
| 6 | D3DKMT entry points | `d3dkmt.c`, 17k lines | Already matches Windows where it could be measured. |

## Needed from the kernel

Not measured yet. Each step starts by listing the kernel interfaces its module calls, so that work on the new kernel and on WDDM can agree on them before either side changes one.

## PCI Express, power and DMA remapping (measured on Windows 11)

The test GPU sits behind a real PCI Express root port here (`device/pciecard.c`), with a Resizable BAR capability, MSI-X, power management and, when asked for, a VT-d IOMMU of the emulator in front of it.

### Resizable BAR

- The PCI driver offers the sizes a card supports and the graphics kernel asks for the largest one that the port and the driver accept ([Resizable BAR support](https://learn.microsoft.com/en-us/windows-hardware/drivers/display/resizable-bar-support)). Host tests: `pci.resizable_bar`, `dxgkrnl.driver_start_rules`.
- Difference: a card that shows the boot screen grows only when its BAR keeps its address.

### Interrupts

- MSI-X vectors are routed to the driver as on Windows (test `messages`).

### Power at run time

- Engines and memory are power components of the adapter. An engine loses power when it has nothing to do, memory when nothing is placed in it, and work waits until the driver has its power back (`nodepower.c`, `nodepower_core.c`, test `components`, host test `dxgkrnl.node_power`).
- With the options `POWER` and `D3`, Windows also takes the whole card to D3 when it is idle and has no monitor. TODO: LiberNT does not.
- LiberNT never asks query 9 and never calls `DxgkDdiSetPowerPState`. It continues without power management when a driver refuses the component queries; Windows does not start such a driver.

### Settings lost with the power

`TESTGPU_LOSE_SETTINGS=1` lets the card forget its BARs and PCI Express controls when it leaves D3, as a card without `No_Soft_Reset` does.

- Windows writes the BARs, then the command register without bus mastering, then the device control register, then the command register again. Of the device control register it sets only the payload size: a card that the firmware had set to 5936 ends with 2830, its reset value plus the payload size. Link control, device control 2 and link control 2 are not written.
- LiberNT restores all four controls and the latency limits, when a running device leaves D3 (`drivers/bus/pci/express.c`, host test `pci.express_state`). When a device is started again, both systems set only the payload size. Windows raised port and card to the 256 bytes that both support; LiberNT keeps the size of the port, which was 128 here, and sets the card to it. TODO: the L1 PM substates.

### DMA remapping

- From interface 2.9 on, a driver states how much physical memory it reaches (query 34) and whether it wants remapped addresses (query 35), right before `DxgkDdiStartDevice`. A driver that reaches less than the machine has needs remapping or gets code 43 ([IOMMU DMA remapping](https://learn.microsoft.com/en-us/windows-hardware/drivers/display/iommu-dma-remapping)).
- With remapping the card sees logical addresses only: everything it reaches (backing memory, DMA buffers, fence pages, page tables, the saved boot picture) is mapped in a domain of its own. An aperture is filled with `DXGK_OPERATION_MAP_APERTURE_SEGMENT2`: one contiguous range with remapping, a page list without.
- LiberNT: `remap.c` and `remap_core.c`, host test `dxgkrnl.remap`. The IOMMU of the emulator confirmed that translation was on.
- Differences: no fault reporting (Windows stops with 0xE6 at an illegal access), no identity ranges, no interrupt remapping. These need the kernel's IOMMU provider.

### Removal

- Windows closes the display device before the driver is stopped and never opens it again in between. win32k could reopen it during an update pass. The device name now stays taken until the removal ends or is cancelled (host test `win32k.removed_display_in_use`).
- Memory whose destruction was put off used to keep the driver from being stopped: eviction refused allocations that were being destroyed, `DxgkDdiStopDevice` was left out and the card's registers were unmapped under a running driver, bugcheck 0x1E. The stop now evicts these too (`dxgkrnl.stop_evicts_destroyed`).
- Memory destroyed during a change of the monitor power stayed until the adapter stopped. The worker now waits for the change or the reset to end (`dxgkrnl.destroy_during_monitor_power`).

### Results

Checks / failures. The counts differ because the tests check every call of a trace.

| Test | Windows 11 | LiberNT before | LiberNT after |
|---|---|---|---|
| `window` (Resizable BAR) | 19 / 0 | 19 / 2 | 19 / 0 |
| `messages` (MSI-X) | 247 / 0 | 239 / 0 | 239 / 0 |
| `components` (run-time power) | 1638102 / 0 | no end | 2735356 / 0 |
| `remapping`, 32-bit card behind an IOMMU | 185 / 0 | 128 / 7 | 136 / 0 |
| `remapping`, 47-bit card behind an IOMMU | 176 / 0 | not run | 130 / 0 |
| `memory`, `virtual` with remapping | 355 / 0, 1499 / 0 | not run | 946 / 0, 1374 / 0 |
| `remapping`, 32-bit card without an IOMMU | 4 / 0 | 5 / 2 | 4 / 0 |
| `partly` (display off the desktop, then card disabled) | 38230 / 0 | not run | 2631 / 0 |
| `power`, `disabled`, 24 rounds | not run in a row | bugcheck 0x1E | 0 failures |
| `disabled`, `power`, card forgets its settings in D3 | `disabled` 21364 / 0 | not run | 5693 / 0, 2626 / 0 |
| `win32k.removed_display_in_use` | n/a (host-native) | 4 failures | passes |
| `dxgkrnl.stop_evicts_destroyed` | n/a (host-native) | 3 failures | passes |
| `dxgkrnl.destroy_during_monitor_power` | n/a (host-native) | 2 failures | passes |

## What a virtual machine cannot show

Whether a vendor's miniport latches a flip, real v-sync timing, hardware power transitions and GPU resets. A module that passes here is ready to try on hardware, not proven on it.

## Hardware-accelerated GPU scheduling (measured on Windows 11)

Measured with a WDDM 2.7 driver, interface 2.9, `DriverOptions=38960` and `HwSchMode=2` in `HKLM\SYSTEM\CurrentControlSet\Control\GraphicsDrivers`. The tests `start` (55 checks) and `hwqueue` (746 checks) pin these facts and pass on Windows 11. LiberNT refused the feature and could not create a hardware queue; it now passes `start` and `hwqueue` too. Open: the display driver's context, which still submits the old way.

- The driver offers `DXGK_FEATURE_HWSCH` in StartDevice through `DxgkCbQueryFeatureSupport`. The limits are then 3 (2.7), 6 (2.9) and 0 (3.0).
- At start the kernel calls `SetupPriorityBands`, creates the paging context, sets its band (3, level 7, quantum 20000, grace 10000 and 0), creates its queue and gives every node a log of 0x800 entries with the interrupt entry 0x600. At stop the logs go first, then the paging queue.
- `DxgkDdiSignalMonitoredFence` is mandatory: Windows calls it without a check. The driver appends the fence write to a paging buffer, which is then submitted with flag 1. The paging fence starts at 0xFFFFFF9C.
- Contexts without `HwQueueSupported` fail with STATUS_UNSUCCESSFUL. New contexts are in band 1. Priority -7 is band 0, -6 to 7 are band 1, others are refused; every accepted call reaches the driver.
- A queue has its own progress fence that starts at 0. Destroying that fence gives STATUS_ACCESS_DENIED. Destroying a context destroys its queues first.
- `SubmitCommandToHwQueue` runs at DISPATCH_LEVEL on another thread. The root page table is set only before the first submission. An empty submission is sent too.
- A wait in a queue holds later submissions back in software. Signals and waits do not reach the driver.
- A submission whose fence is never signalled gets the adapter reset, also when its context is gone.
- `D3DKMTSubmitPresentToHwQueue` takes flips. The driver gets the ordinary `DxgkDdiPresent` on the context of the queue and then the address of the flip; nothing is submitted. The tests `intervals` (41652 checks) and `tearing` (7774) pass with `DriverOptions=38961`.
- The desktop is drawn through a kernel context (flags 0x16, band 1) with a queue of its own. A copy calls `DxgkDdiPresentToHwQueue`, then `DxgkDdiSignalMonitoredFence` with submission type 2, then `SubmitCommandToHwQueue` with flag 2 (present). Its fence starts at 0, and the first copy signals 1.
- A page fault of queue work is reported with `DXGK_INTERRUPT_HWQUEUE_PAGE_FAULTED`. `DXGK_INTERRUPT_DMA_PAGE_FAULTED` with a fence the kernel did not hand out stops Windows with 0x119.
- `DXGKARG_CREATEHWQUEUE::hHwQueue` holds the graphics kernel's handle of the queue on input and the driver's on output (Microsoft documentation). The driver names the faulted queue and context by the graphics kernel's handles; its own handle stops Windows with 0xD1.
- After a page fault `D3DKMTGetDeviceState` gives the address, with `DXGK_PAGE_FAULT_WRITE` for a write to a read-only page. Another submission of that device gives `STATUS_GRAPHICS_GPU_EXCEPTION_ON_DEVICE`, with and without hardware scheduling; an empty one succeeds without it. Other devices go on.
- Windows calls `DxgkDdiSuspendContext` and `DxgkDdiResumeContext` around the creation of a full-screen picture (only the contexts of that process), around monitor changes (every context of the adapter) and for the contexts of a program that was killed. The fence of a context starts at 1 and rises with each suspension. Destroying a context, moving memory in `memory` and mapping in `virtual` suspend nothing. LiberNT holds back new work and waits until the device is idle instead, and never suspends a context (TODO). These two are the only entry points that Windows was seen to call in any recording and LiberNT does not use.
- Not measured: D3D and DWM on hardware queues, focus, the number of submissions the driver gets at once.

### Hung hardware queues

Test `hwhang` with options 38965 (engine resets) and 38961 (none), driver 2.7, interface 2.9.

- With `SupportPerEngineTDR`, a hung engine gives, about 3 s later, `QueryDependentEngineGroup`, `CollectDbgInfo(0x141)`, `ResetHwEngine` and, 1 to 2 ms after that, `ResumeHwEngine`. `PreemptCommand`, `ResetEngine`, `ResetFromTimeout` and `RestartFromTimeout` are not called.
- Without it, the adapter is reset after 2 s: `CollectDbgInfo(0x117)`, `ResetFromTimeout`, `RestartFromTimeout`.
- The driver names the hung context itself, with `DxgkCbInvalidateHwContext` inside `ResetHwEngine`. The handle is the one the system gave to `CreateContext`. A driver that names none gets the same reset every 3 s, without an end.
- The device of the named context is in state `D3DKMT_DEVICEEXECUTION_HUNG`. The fence of its queue jumps to the maximum value and waits on it succeed. Another submission to the queue gives `STATUS_GRAPHICS_GPU_EXCEPTION_ON_DEVICE`. Other devices, on the same engine too, go on.
- INFO_NEEDED: dependent engines that have hardware queues. LiberNT neither preempts nor resets them.

### Presents and locks

- Flips through `D3DKMTSubmitPresentToHwQueue` give the usual `Present` and address calls. The context in the private data is ignored. An array, queue 0 or a context handle gives `STATUS_INVALID_PARAMETER`, and so does a copy.
- `Present` comes at once for a flip behind held work; its address only when the fence of the queue is reached.
- `D3DKMTLock` waits for all the work of a device with virtual addresses, whichever allocation it names. With `DonotWait` it gives `STATUS_GRAPHICS_ALLOCATION_BUSY`.
- `D3DKMTRender` on a context made for hardware queues gives `STATUS_INVALID_PARAMETER`, also after the adapter was restarted.

## Hardware flip queue (measured on Windows 11)

Options 104497, drivers 2.9, 3.0 and 3.2.

- `DxgkCbQueryFeatureSupport(HWFLIPQUEUE)` answers "not enabled" until the driver has the feature interface. The driver is asked on demand for hardware scheduling and the flip queue, and during the start for features 0x21, 0x2d, 0x25, 4, 0x20, 0x29 and 0x2e. The version range in these calls is an output; it is 0 on input.
- `KMTQAITYPE_WDDM_3_0_CAPS` is 6. `D3DKMTIsFeatureEnabled` gives version 1 and 0x1F for features 0 and 1. Bit 4 has no name in the headers; Windows sets it when the system supports the feature.
- `SetFlipQueueLogBuffer` comes for each of the 4 layers, with 0x40 entries, before the first flip and whenever the vertical interrupt is turned on again; with 0 entries before it is turned off. LiberNT keeps the buffers until the display stops.
- Flips are sent one at a time with a `TargetFlipTime`: when the previous flip was shown plus its interval in periods, or minus half a period for interval 0. `CancelFlips` was never seen. Windows' times are 0.3 periods before to 1.1 after this.
- `SetInterruptTargetPresentId` follows each flip, at device IRQL.
- Without vertical interrupts, `UpdateFlipQueueLog` comes for each layer after about 2 s.

## Native fences (measured on Windows 11)

The reference build asks the driver for feature 0x25 and finds it supported, but keeps it off, also with a 3.2 driver and the documented registry overrides: version 0, value 0xE, `KMTQAITYPE_WDDM_3_1_CAPS` 0. `D3DKMTCreateNativeFence` gives `STATUS_INVALID_PARAMETER` without asking the driver. LiberNT does the same. INFO_NEEDED: everything about working native fences.

## Media swap chains and full-screen DirectDraw (measured on Windows 11)

- `IDXGISwapChainMedia` is offered by Direct3D 11 swap chains only; a Direct3D 12 one answers `E_NOINTERFACE`.
- `GetFrameStatisticsMedia` of a blit chain fails with `DXGI_ERROR_UNSUPPORTED` and zeroes the structure. A flip chain answers `S_OK` or `DXGI_ERROR_FRAME_STATISTICS_DISJOINT` with an approved duration of 0. The composition mode is 0 (composed) or 2 (none).
- `CheckPresentDurationSupport` succeeds with 0 for both neighbours. `SetPresentDuration` accepts any value, and `DXGI_PRESENT_USE_DURATION` is accepted.
- One full-screen 16-bit DirectDraw picture without 3D takes 1.04 ms in the reference virtual machine. LiberNT took 32 ms, because each pixel was converted by itself, and takes 2.46 ms now.
- The Direct3D swap chain of a DirectDraw program that failed once is tried again after 1, 2, 4 and at most 64 pictures. Before, one failure left the program with the slow path until it ended.

## Graphics kernel interface for 32-bit programs (measured on Windows 11)

- `NtGdiDdDDIGetPresentHistory` answers `STATUS_NOT_IMPLEMENTED` whatever its argument is. A 64-bit process other than the compositor gets `STATUS_ACCESS_DENIED`.
- Opening a resource converts whole 48-byte entries. A 16-byte entry at the end of a page fails with `STATUS_ACCESS_VIOLATION`, and `GpuVirtualAddress` is written. The 64-bit call does neither.
- Build 26300 gives two answers that differ from the ones recorded upstream on another build: `D3DKMTCancelPresents` succeeds for an unknown composition surface, and `D3DKMTSharedPrimaryUnLockNotification` is refused after a lock of the same source. LiberNT keeps the upstream answers. INFO_NEEDED: whether the build or the display decides.
- Two more answers for 32-bit programs differ from LiberNT: `D3DKMTCreateAllocation` with an unmapped list gives `STATUS_ACCESS_VIOLATION` (LiberNT: `STATUS_INVALID_PARAMETER`, as for 64-bit programs), and an unshared monitored fence still writes `SharedHandle`.
- A driver of WDDM 3.x runs without hardware scheduling, so the reported version says nothing about `KMTQAITYPE_WDDM_2_9_CAPS`.

## Feature answers (measured on Windows 11)

`D3DKMTIsFeatureEnabled` with a 3.2 driver and hardware scheduling (options 235569):

- Windows knows 50 driver features, 10 system ones, 3 bug fixes and 19 test ones, most without a name in the headers. The others give success, version 0 and value 0.
- Without an adapter a known feature gives `STATUS_INVALID_PARAMETER`, except GPUVAIOMMU, all system features, bug fix 2 and test 18. With an adapter these answer too.
- The driver is asked once for features 2, 3, 5, 31 and 49, and never for 4, 32 and 33. The answers for 0, 1 and 37 come from the start.
- A feature of the system alone that is on gives value 0x13.
- LiberNT knows the same features, but reports as enabled only what it has. INFO_NEEDED: what the unnamed ones Windows enables stand for (system 0, 3, 5 and 6, bug fixes 0 to 2, and test ones), and feature 49.

## Performance data (measured on Windows 11)

`ADAPTERPERFDATA_CAPS` and `GPUVERSION` are read from the driver once, when an adapter of 2.4 or later starts, and answered from there: zeros when the driver refuses. `NODEPERFDATA` and `ADAPTERPERFDATA` ask the driver each time and give its `STATUS_NOT_SUPPORTED`.

| Test | Windows 11 | LiberNT before | LiberNT after |
|---|---|---|---|
| `hwhang` (38965) | 113/0 | 115/11 | 113/0 |
| `pagefault` (38961) | 337/0 | 341/13 (without the empty submission) | 337/0 |
| `features` (235569, 3.2) | 4852/0 | not run | 4850/0 |
| dxgi `swapchain_methods` | 2141/66 (frame statistics of that virtual machine) | 8 failures | 2141/0 |
| d3dkmt `badptr`, 32-bit | 137/3 with the old expectations | 138/1 | 138/0 |
| d3dkmt `D3dkmtPresent`, 32-bit | 9/2 with the old expectations | 9/2 | 9/0 |
| host `ddraw.chain_retry` | n/a (host-native) | fails | passes |
| `nativefence` (235569, 3.2) | 40/0 | skipped, the driver did not start | 40/0 |
| `flipqueue` (104497) | 683/0 | adapter does not start | 1813/0 |
| `start` (38965) | 71/0 | 73/6 | 71/0 |

The 61 kernel-mode tests of the graphics kernel (`kmtest`, built with `ENABLE_KMTESTS`) pass on LiberNT. They check its internal functions, so there is no Windows 11 result.

## Log of full screen DirectDraw programs

`ddraw.dll` adds a line to `ddraw.log` in the root of the system drive for the first 64 pictures of a full screen program and for every 64 that took more than one and a half times their refresh intervals, at most 200 lines for each DirectDraw object, up to 1 MB in all. Setup creates the file, because only administrators can create files there; every user can add to it (test `ddraw:PresentLog`). It tells the time spent showing and waiting, and `engine 1` for the fast path or `engine 0` for the fallback.
