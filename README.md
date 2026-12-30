# LoonieWDDM

LoonieWDDM is the Windows Display Driver Model (WDDM) work done in and for [LiberNT](https://github.com/LiberNT/LiberNT), gathered in one repository for future use in LoonieNT. It holds the graphics kernel, the part of `win32k` that connects it to the desktop, an emulated graphics card with its driver, the tests that compare the system with Windows 11, and the fixes this work needed in other parts of Windows.

It is the companion of [LoonieDX](https://github.com/BDmajora/LoonieDX), which holds the DirectX side.

| | |
|---|---|
| **Status** | Source snapshot. It does not build alone; it needs a LiberNT-style SDK and build system |
| **Driver versions** | Drivers from WDDM 1.x to 3.2 start. **This is not a complete WDDM 3.2**: see [what is missing](docs/status.md) |
| **Tested on** | An emulated card in virtual machines, with the same test program on Windows 11 and LiberNT. **Not yet on real graphics cards** |
| **Based on** | LiberNT, [base commits](patches/libernt-base.txt) plus uncommitted work, 29 December 2026 |
| **Report** | [Technical report (PDF)](report/looniewddm-report.pdf) |

## What is included

| Part | What it does | Source |
|---|---|---|
| Graphics kernel | `dxgkrnl.sys`: adapters, modes, memory, presents, flips, synchronisation | [`dxgkrnl`](src/drivers/directx/dxgkrnl) |
| Scheduler and memory manager | `dxgmms2.sys`: order of GPU work, eviction | [`dxgmms2`](src/drivers/directx/dxgmms2) |
| PCI Express | Resizable BAR and settings that a card loses in D3 | [`pci`](src/drivers/bus/pci) |
| Desktop connection | `win32k`'s bridge to the graphics kernel, display drivers, mode changes | [`win32k`](src/subsystems/win/win32k) and [a patch](patches/graphics.patch) |
| Compositor | `dwm.exe`: HDR, clones, direct output for borderless games | [`dwm`](src/base/system/dwm) |
| **Virtual devices** | An emulated PCI graphics card, its kernel driver and its Direct3D driver | [`wddm`](src/modules/rostests/wddm) |
| Software drivers | `softgpu` and `hdgfx`, used when there is no vendor driver | [`softgpu`](src/drivers/directx/softgpu), [`hdgfx`](src/drivers/directx/hdgfx) |
| Tests | Emulated card, D3DKMT, kernel-mode and host tests | [`rostests`](src/modules/rostests), [`host-tests`](src/submodules/host-tests) |
| Other Windows parts | Setup, packages, device installation and more, needed by driver installers | [a patch](patches/windows-subsystems.patch), [explained here](docs/subsystem-fixes.md) |

## Repository layout

| Path | Contents |
|---|---|
| `src/` | Sources at the same relative paths as in LiberNT |
| `patches/` | Changes to files that are not in `src/`, and the base commits |
| `vm/` | Virtual machine, Windows 11, trace and crash dump tools |
| `scripts/` | Refresh the snapshot, run the host tests |
| `docs/` | Architecture, measured Windows behaviour, testing, status |
| `report/` | The technical report |

## Quick start

The Python host tests need Python 3 and GCC, and no virtual machine:

```bash
python3 scripts/run-python-host-tests.py
```

The C host tests compile the real kernel files, so they need a configured LiberNT tree:

```bash
scripts/run-c-host-tests.sh ~/libernt/output-Clang-amd64-debug /tmp/wddm-host-tests
```

Refresh the snapshot from a LiberNT checkout. This replaces `src/` and `patches/` and does not change the checkout's files:

```bash
scripts/sync-from-libernt.sh /path/to/LiberNT <commit or tree the patches start from>
```

To run the emulated card in a virtual machine, see [Testing](docs/testing.md).

## Documentation

| Document | Read it to |
|---|---|
| [Architecture](docs/architecture.md) | Learn how a picture gets from a program to the monitor |
| [Virtual devices](docs/virtual-devices.md) | Use or extend the emulated graphics card |
| [Windows behaviour](docs/windows-behaviour.md) | Look up the rules measured on Windows 11 |
| [Testing](docs/testing.md) | Run the same test on this system and on Windows 11 |
| [Other subsystem fixes](docs/subsystem-fixes.md) | See what else had to change |
| [Status](docs/status.md) | See what is missing, unproven or unexplained |

## Credits and licences

- **LiberNT** and its contributors wrote most of the graphics kernel, the `win32k` bridge, the compositor and the software drivers. This work changes and extends them.
- **ReactOS** and **Wine** are the origin of much of the rest of the tree.
- **Microsoft**'s public headers and documentation define the interfaces.

The repository's [licence](LICENSE) is GPL-3.0. Every file keeps the licence in its own header. No Windows file is included, and no leaked source was used. AI tools were used for the code and the documents.

Windows, DirectX and Direct3D are trademarks of Microsoft. This project is not affiliated with Microsoft, NVIDIA, AMD or Intel.
