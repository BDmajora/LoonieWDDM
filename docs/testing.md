# Testing

```mermaid
flowchart LR
    W[Ask Windows 11 with a test] --> F[Same test fails on LiberNT]
    F --> C[Change the code]
    C --> P[Test passes]
    P --> N[Run the neighbouring tests]
    N --> W
```

## Kinds of tests

| Kind | Needs | Finds |
|---|---|---|
| Python host tests | This repository | Wrong rules in single functions |
| C host tests | A configured LiberNT tree | Races and failures forced in a chosen order, in the real kernel files |
| Emulated card | QEMU, a LiberNT image or Windows 11 | Differences in what a driver sees |
| D3DKMT, DXGI, DirectDraw, user32 | The same | Differences in what a program sees |

## Requirements

QEMU 11 with KVM and `vfio-user-pci`, OVMF, Python 3 with Pillow, `socat`, `mkfs.vfat`, GCC and MinGW-w64. Each virtual machine needs 4 GB of memory.

Settings are in [`vm/env.sh`](../vm/env.sh); override them in the environment. They keep the `LDX_` names of LoonieDX, so both repositories can share one setup.

| Variable | Default | Meaning |
|---|---|---|
| `LDX_TREE` | `~/libernt` | LiberNT tree, path without spaces |
| `LDX_OUT64`, `LDX_OUT32` | `output-Clang-…-debug` in the tree | Build folders |
| `LDX_WORK` | `~/.local/share/looniedx` | Results and working files |
| `LDX_WIN11` | `~/win11-ref` | Windows 11 reference image |
| `LDX_TRUN`, `LDX_TRUN32` | `bin64/trun.exe`, `bin32/trun.exe` in `LDX_WORK` | The program that runs the tests. The name must stay `trun.exe` |

Build the test runner once:

```bash
. vm/env.sh; mkdir -p "${LDX_TRUN%/*}" "${LDX_TRUN32%/*}"; x86_64-w64-mingw32-gcc -O2 -o "$LDX_TRUN" vm/guest/trun.c && i686-w64-mingw32-gcc -O2 -o "$LDX_TRUN32" vm/guest/trun.c
```

Build the card's driver and tests in LiberNT:

```bash
ninja -C ~/libernt/output-Clang-amd64-debug wddmgpu wddmgpu_um wddmgpu_test
```

## On LiberNT

`start` installs the driver, so it always comes first. The number is a time limit for the whole run in seconds:

```bash
REGOPTS="DriverOptions=1" vm/run-gpu-tests.sh first LiberNT.iso 300 start display heads
```

## On Windows 11

Bring your own Windows 11 and licence. `vm/win11` prepares the reference image, as described in [LoonieDX's VM lab](https://github.com/BDmajora/LoonieDX/blob/main/docs/vm-lab.md). It is never changed afterwards. The next command makes a throwaway copy that accepts test-signed drivers:

```bash
vm/win-gpu-tests.sh prep
```

```bash
REGOPTS="DriverOptions=1" vm/win-gpu-tests.sh run first 400 start display heads
```

`ETW=1` also records what the Windows graphics kernel says about itself. `vm/analysis/etwerr.py` prints its error texts, which usually name the reason why a driver was refused.

Delete `$LDX_WORK/wddmwin` when finished.

## Traps

- **Separate registry values with spaces.** Commas are ignored without a message.
- **QEMU 11.0.3 can lose wake-ups.** The guest then waits for seconds. `win-gpu-tests.sh` keeps QEMU awake through `poke.py`.
- **Run only one Windows machine at a time.** The port and the screen are fixed.
- **Never run Direct3D 11 programs on Windows with Direct3D 12 options.** Windows stops with 0x119.
- **`hwhang` needs `DriverOptions=38965`.** It checks resets of single engines, and 38961 leaves those out.
- **Test the test on Windows with the same options.** A 3.x driver without a Direct3D driver shows no picture there.
- **Tests run on Windows only when linked with LiberNT's `anyhost.c`.** Otherwise they exit at once.
