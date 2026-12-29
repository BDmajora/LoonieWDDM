#!/bin/bash
# PROJECT:     LoonieDX
# LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:     Boot an ISO, run a command file in the guest and bring its output back
# COPYRIGHT:   Copyright 2026 LoonieDX contributors
#
# Usage: run-tests.sh <name> <guest command file> <max seconds> <files to copy>...
#   In the command file %R% is the shared drive; anything written there comes back in $LDX_WORK/vm.<name>/fat.
# Environment: LDX_ISO  the ISO to boot            IMG=<MB>  use a disk image of that size instead of QEMU's vvfat,
#              VGA      QEMU display options                 which crashes on many writes and can cut files short
#              XTRA     more QEMU options          KEEP=1    leave the VM running (its PID is in vm.<name>/state/pid)
set -u
. "$(dirname "$0")/env.sh"
[ $# -ge 3 ] || { sed -n 's/^# Usage: //p' "$0"; exit 2; }
n=$1; go=$2; max=$3; shift 3; D=$LDX_WORK/vm.$n; ST=$D/state
if [ -f "$ST/pid" ]; then
    P=$(cat "$ST/pid"); tr '\0' ' ' < "/proc/$P/cmdline" 2>/dev/null | grep -qF "$ST" && kill "$P" && sleep 1
fi
rm -rf "$D"; mkdir -p "$D/fat"
for f in "$@"; do cp "$f" "$D/fat/" || exit 1; done
{ echo '@echo off'; echo 'set R=%~d0'; echo 'echo started > %~d0\started.txt'; cat "$go"; echo 'echo done > %R%\done.txt'; } | sed 's/$/\r/' > "$D/fat/go.cmd"
SHARE=$D/fat; has() { [ -f "$D/fat/$1" ]; }
if [ -n "${IMG:-}" ]; then
    SHARE=$D/share.img; python3 "$VM/fatimg.py" put "$SHARE" "$IMG" "$D"/fat/* || exit 1
    has() { python3 "$VM/fatimg.py" has "$SHARE" "$1" 2>/dev/null; }
fi
python3 "$VM/run-vm.py" "$ST" "$LDX_ISO" "$SHARE" --vga="${VGA:--vga std}" --extra="${XTRA:-}" > "$D/run-vm.out" 2>&1 &
RUNNER=$!
for i in $(seq 60); do
    sleep 1; tr -d '\000' < "$ST/serial.log" 2>/dev/null | grep -qF "$LDX_READY" && break
    kill -0 $RUNNER 2>/dev/null || { cat "$D/run-vm.out"; exit 1; }
done
sleep 5
# The live system gives the share any letter; a slow desktop can swallow the first attempt
for try in 1 2 3 4 5 6; do
    python3 "$VM/qmp.py" "$ST" key:meta_l+r sleep:2 text:cmd key:ret sleep:3 'text:for %i in (c d e f g) do %i:\go' key:ret > /dev/null
    for i in $(seq 25); do sleep 1; has started.txt && break 2; done
    python3 "$VM/qmp.py" "$ST" key:esc > /dev/null
done
for i in $(seq "$max"); do sleep 1; has done.txt && break; done
python3 "$VM/qmp.py" "$ST" "shot:$D/screen.png" > /dev/null
if has done.txt; then echo "$n finished in ${i}s"; r=0; else echo "$n not finished after ${max}s"; r=1; fi
[ -n "${KEEP:-}" ] || { kill "$(cat "$ST/pid")"; wait $RUNNER 2>/dev/null; }
if [ -n "${IMG:-}" ]; then python3 "$VM/fatimg.py" get "$SHARE" "$D/fat"; [ -n "${KEEP:-}" ] || rm -f "$SHARE"; fi
exit $r
