#!/bin/bash
# PROJECT:     LoonieDX
# LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:     Boot the reference image itself, only to prepare it
# COPYRIGHT:   Copyright 2026 LoonieDX contributors
. "$(dirname "$0")/../env.sh"; cd "$LDX_WIN11" || exit 1
qemu-system-x86_64 -machine q35,accel=kvm -cpu host -smp 4 -m 4096 \
  -drive if=pflash,format=raw,readonly=on,file=/usr/share/OVMF/OVMF_CODE_4M.fd \
  -drive if=pflash,format=raw,file=ovmf_vars.fd \
  -device ahci,id=ahci -drive id=disk,file=win11-base.qcow2,if=none,format=qcow2 -device ide-hd,drive=disk,bus=ahci.0 \
  -netdev user,id=n0 -device e1000e,netdev=n0 \
  -display none -vnc 127.0.0.1:47 -monitor unix:monitor.sock,server,nowait -serial none
