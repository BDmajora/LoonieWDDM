# Architecture

## From a program to the monitor

```mermaid
flowchart TD
    Game[Game or program] --> RT["Direct3D, DXGI, DirectDraw"]
    RT --> UMD[User-mode driver of the card]
    RT -->|D3DKMT calls| W32K["win32k: bridge and desktop"]
    UMD -->|D3DKMT calls| W32K
    DWM[dwm.exe compositor] --> RT
    GDI[GDI programs] --> W32K
    W32K --> DXG["dxgkrnl.sys: modes, presents, memory, fences"]
    DXG <--> MMS["dxgmms2.sys: scheduling, eviction"]
    DXG -->|DDI calls| KMD[Kernel driver of the card]
    KMD --> HW[Graphics card]
    HW --> MON[Monitors]
```

`win32k` stands between programs and the graphics kernel because Windows places the D3DKMT system calls there. It checks and forwards them, and it owns the desktop: which monitor lies where, and which picture GDI draws into.

| Module | Files to start with |
|---|---|
| Adapter start and versions | `dxgkrnl/pnp.c`, `adapter.c`, `adapter_start_core.c` |
| Modes and monitors | `dxgkrnl/vidpn.c`, `display.c` |
| Presents and flips | `dxgkrnl/present.c` |
| Scheduling | `dxgkrnl/vidsch.c`, `context_order.c`, `dxgmms2/` |
| Memory | `dxgkrnl/vidmm.c`, `gpuva.c`, `paging.c` |
| Resizable BAR | `dxgkrnl/rebar_core.c`, `pci/rebar.c` |
| Power of engines and memory | `dxgkrnl/nodepower.c`, `nodepower_core.c` |
| Remapped addresses (IOMMU) | `dxgkrnl/remap.c`, `remap_core.c`, `iommu.c` |
| Program interface | `dxgkrnl/d3dkmt.c`, `win32k/gdi/ntgdi/d3dkmt.c`, `wow64win/d3dkmt.c` for 32-bit programs |
| Desktop connection | `win32k/drivers/wddm/`, `win32k/drivers/displays/cdd` |

## How a picture is shown

```mermaid
flowchart TD
    P[Finished picture] --> Q{Who owns the monitor?}
    Q -->|Exclusive game| F[Flip to the game's own buffer]
    Q -->|Desktop| B{Borderless Direct3D 11 window, nothing above it?}
    B -->|Yes| L[Monitor is lent to the game: flip, may tear]
    B -->|No| C[Compositor draws the desktop, then flips]
    F --> V[Vertical blank or immediate]
    L --> V
    C --> V
```

Immediate flips in exclusive and lent mode are what a variable refresh rate monitor needs: the driver decides when the picture appears. Whether G-Sync, FreeSync or Adaptive-Sync then works is up to the vendor's driver and has not been tested on hardware.

## From the card to memory

```mermaid
flowchart LR
    CARD[Graphics card] -->|logical addresses| IOMMU[IOMMU, if the driver asks for remapping]
    IOMMU --> MEM[System memory]
    CPU[Processor] -->|BAR, resized to the whole card memory if possible| CARD
    CARD -->|MSI-X| CPU
```

Without remapping the card uses physical addresses directly.

## Two monitors, one picture

```mermaid
flowchart LR
    S["One source, 1920x1080"] --> A["Monitor A, 144 Hz"]
    S --> B["Capture card, 60 Hz"]
    A -->|sets the pace| G[Game runs at 144 Hz]
    B -->|shows the newest picture| R[Recording at 60 Hz]
```

## Rules for locks

Take locks in this order and release the inner one first:

1. Presents: present queue call, `MmioPresentMutex`, source programming, source owner or driver transaction, driver call.
2. Mode changes: `SharedPrimaryMutex`, shared surface change, driver transaction, `VidPnMutex`.
3. Memory: `MemorySwapMutex` before residency and driver transactions; `MemorySwapLock` before the memory gate.
4. Scheduling: engine queue lock before the submission lock and the scheduler lock.

Never call the window manager while a mode-change lock is held.
