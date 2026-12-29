#!/bin/bash
# PROJECT:     LoonieDX
# LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:     Run a payload folder (with run.cmd) on a throwaway overlay of the Windows 11 reference image
# COPYRIGHT:   Copyright 2026 LoonieDX contributors
#
# Usage: run-win11.sh <payload folder> <results folder>
# Environment: QT=<seconds, 150>  FATIMG=<image to attach as a second disk>  AUDIO=<QEMU -audiodev option with id=a>
set -e
. "$(dirname "$0")/../env.sh"
PAYLOAD="$(cd "$1" && pwd)"; mkdir -p "$2"; RESULTS="$(cd "$2" && pwd)"
WORK=$(mktemp -d "$LDX_WORK/win11.XXXXXX")
trap 'kill $SERVER 2>/dev/null; rm -rf "$WORK"' EXIT
qemu-img create -q -f qcow2 -F qcow2 -b "$LDX_WIN11/win11-base.qcow2" "$WORK/overlay.qcow2"
cp "$LDX_WIN11/ovmf_vars.fd" "$WORK/vars.fd"
python3 -I "$VM/win11/harness/server.py" "$PAYLOAD" "$RESULTS" 8471 &
SERVER=$!
FAT=(); [ -z "${FATIMG:-}" ] || FAT=(-drive "id=fat,file=$FATIMG,if=none,format=raw" -device ide-hd,drive=fat,bus=ahci.1)
timeout "${QT:-150}" qemu-system-x86_64 -machine q35,accel=kvm -cpu host -smp 4 -m 4096 \
  -drive if=pflash,format=raw,readonly=on,file=/usr/share/OVMF/OVMF_CODE_4M.fd \
  -drive if=pflash,format=raw,file="$WORK/vars.fd" \
  -device ahci,id=ahci "${FAT[@]}" -drive id=disk,file="$WORK/overlay.qcow2",if=none,format=qcow2 -device ide-hd,drive=disk,bus=ahci.0 \
  -netdev user,id=n0 -device e1000e,netdev=n0 \
  -display none -vnc 127.0.0.1:49 -monitor unix:"$WORK/mon.sock",server,nowait -serial none \
  ${AUDIO:--audiodev none,id=a} -device intel-hda -device hda-duplex,audiodev=a || echo "qemu exit $?"
ls -la "$RESULTS"
