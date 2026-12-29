#!/bin/bash
# PROJECT:     LoonieDX
# LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:     Install the Windows 11 reference image, once
# COPYRIGHT:   Copyright 2026 LoonieDX contributors
. "$(dirname "$0")/../env.sh"; cd "$LDX_WIN11" || exit 1
qemu-system-x86_64 -machine q35,accel=kvm -cpu host -smp 4 -m 4096 \
  -drive if=pflash,format=raw,readonly=on,file=/usr/share/OVMF/OVMF_CODE_4M.fd \
  -drive if=pflash,format=raw,file=ovmf_vars.fd \
  -device ahci,id=ahci \
  -drive id=disk,file=win11-base.qcow2,if=none,format=qcow2 -device ide-hd,drive=disk,bus=ahci.0,bootindex=1 \
  -drive id=cd,file=Win11_x64_en-us.iso,if=none,media=cdrom,readonly=on -device ide-cd,drive=cd,bus=ahci.1,bootindex=0 \
  -drive id=ua,file=unattend.iso,if=none,media=cdrom,readonly=on -device ide-cd,drive=ua,bus=ahci.2 \
  -netdev user,id=n0 -device e1000e,netdev=n0 \
  -display none -vnc 127.0.0.1:47 -monitor unix:monitor.sock,server,nowait -serial none &
QEMU=$!
for i in $(seq 1 25); do sleep 1; echo "sendkey ret" | socat - UNIX-CONNECT:monitor.sock >/dev/null 2>&1; done
wait $QEMU
