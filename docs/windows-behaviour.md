# Windows behaviour

Rules seen from outside on Windows 11 build 26300.9457, with the emulated card. This page is the short form; the complete list with statuses, exceptions and results is in [`WDDM.md`](../src/media/doc/WDDM.md).

## Starting a driver

- WDDM 2.0 drivers without GPU page tables or IOMMU support are refused. LiberNT accepts them, because its own software drivers are like that.
- From 2.5 on, a driver that offers both FP16 and 10-bit HDR scan-out is refused.
- At 3.1 no mode is set when the driver lacks `UpdateMonitorLinkInfo`. At 3.2 such a driver is refused.

## Modes and monitors

- Each changed source gets a commit of its own: hide, commit, address, show. The same mode again does nothing.
- A new monitor starts at the highest rate that its base EDID block lists for its native size. A clone keeps each monitor's own rate.
- A turned monitor keeps its shape in the driver's modes; only the path carries the turn, and every copy is turned.
- HDR belongs to the monitor, not to the output, and survives restarts.

## Presents and flips

- A flip at interval N stays for N refreshes. The interval holds back the next flip, not the flip itself.
- From 2.4 on, exclusive full screen is only a name: the compositor keeps the monitor.
- When an owner gives its monitor back, the flip the driver already has is waited for and the others are dropped.
- While the monitors are off, presents return "occluded" and input always turns them on again.

## Scheduling

- An engine gets at most two buffers at once. Work of higher priority waits about 14 ms before it interrupts.
- A fault ends only the device that caused it. A hang resets the engine if the driver can do that, otherwise the card.
- With hardware scheduling, every queue has its own fence; after a hang it jumps to its maximum so nobody waits forever.
- The reference build keeps native fences off even for a driver that has them.

## PCI Express, power and remapping

- The card's BAR grows to the largest size that card, port and driver accept.
- An engine without work and memory without contents lose power. Work waits until the driver has power back.
- An idle card without a monitor goes to D3 as a whole. LiberNT does not do this yet.
- After D3, Windows restores the BARs and only the payload size of the PCI Express controls. LiberNT restores all controls.
- A driver that cannot reach all memory must accept remapped addresses, or it does not start (code 43).
- The display device is closed before the driver stops, and stays closed.

## Rules used for measuring

- A check that fails on Windows is a wrong check.
- One run is not a rule: values that differ between runs are written down as differing.
- When Windows does not answer, the gap is marked `INFO_NEEDED` instead of guessed.
