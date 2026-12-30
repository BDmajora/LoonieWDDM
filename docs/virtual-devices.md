# Virtual devices

Real cards cannot be told to fail on request, and their drivers do not say what the system asked of them. The emulated card does both. It consists of three programs in [`src/modules/rostests/wddm`](../src/modules/rostests/wddm), and the same files run on Windows 11 and on LiberNT.

```mermaid
flowchart LR
    subgraph Host
        D["device/testgpu.c<br/>the card: 2 monitors, engines, memory"]
        T[(gpu.trace)]
        D --> T
    end
    subgraph Guest
        K["driver/ wddmgpu.sys<br/>records every call"]
        U["umd/ wddmgpu_um.dll<br/>Direct3D driver"]
        X["user/ wddmgpu_test.exe<br/>the tests"]
    end
    D <-->|vfio-user-pci in QEMU| K
    U --> K
    X -->|D3DKMT, Direct3D, GDI| K
```

- **The card** runs outside the virtual machine. It has two monitor outputs, engines that execute small commands, memory, page tables and a hardware flip queue. It can delay, drop or overtake flips, lose interrupts, fault and hang. A checksum of each monitor's picture lets a test see what is really shown.
- **The kernel driver** records each call from the graphics kernel with its arguments, the interrupt level and the result. Most tests compare these records with rules measured on Windows.
- **The Direct3D driver** accepts devices, swap chains and presents, but draws nothing. It has no shaders and no Direct3D 12.

## Options

Two registry values of the service `wddmgpu` choose the version: `DriverVersion` (2.0 = 8192, 2.7 = 9984, 3.2 = 12800) and `InterfaceVersion` (2.0 = 20515, 2.7 = 49156, 3.2 = 69639). `DriverOptions` is a sum of:

| Value | Meaning | Value | Meaning |
|---|---|---|---|
| 1 | Overlay planes | 1024 | Hardware pointer |
| 2 | No immediate flips | 2048 | Link description |
| 4 | Reset of single engines | 4096 | Modes through `SetTimingsFromVidPn` |
| 8 | Fine preemption | 8192 | Direct3D driver |
| 16 | GPU page tables | 16384 | Deep colour, HDR |
| 32 | Page tables written by the CPU | 32768 | Hardware scheduling |
| 64 | Fixed source for each output | 65536 | Hardware flip queue |
| 128 | Clones | 131072 | Native fences offered |
| 256 | Monitor data from the test | 262144 | Built-in panel |
| 512 | Turned monitors | 1048576 | Power components |
| 2097152 | D3 when idle | 4194304 | Remapped addresses (IOMMU) |
| 8388608 | Aperture segment | | |

`LinkInfo=0` leaves out `DxgkDdiUpdateMonitorLinkInfo`, which Windows 11 requires from drivers of version 3.2.

Some combinations only make sense on one system; [Windows behaviour](windows-behaviour.md) names the option used for each test.

## PCI Express

`PCIE=1024` puts the card behind a real root port with a Resizable BAR of up to 1024 MB, MSI-X and power management (`device/pciecard.c`). `TESTGPU_LOSE_SETTINGS=1` makes it forget its BARs and controls in D3, as many real cards do. With an emulated VT-d unit in QEMU, the remapping tests show whether the card really gets logical addresses.

## Pretending to be a vendor's card

`TESTGPU_IDS=vendor:device:subvendor:subsystem:revision` changes only the PCI identity. That is enough for vendor installers to offer their driver, so the installers could be tested without the card. The vendor's driver itself cannot start on it. The numbers used were `10de:1401:1462:3201:a1` (GTX 960), `8086:e20b:8086:1100:00` (Arc B580) and `1002:7550:1025:1878:c0` (RX 9070 XT).
