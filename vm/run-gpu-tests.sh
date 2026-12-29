#!/bin/bash
# PROJECT:     LiberNT WDDM tests
# LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
# PURPOSE:     Run wddmgpu_test on a LiberNT ISO with the emulated GPU attached
# COPYRIGHT:   Copyright 2026 LiberNT
#
# Usage: run-gpu-tests.sh <run name> <iso> <seconds> <test>...    results: $LDX_WORK/vm.<run name>
set -u
VMDIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)
. "$VMDIR/env.sh"
T="$LDX_TREE/modules/rostests/wddm"; B=$LDX_OUT64/modules/rostests/wddm
n=$1; iso=$2; secs=$3; shift 3
W=$(mktemp -d "$LDX_WORK/wddm.XXXXXX")
trap 'kill $GPU 2>/dev/null; rm -rf "$W"' EXIT
gcc -std=gnu11 -O2 -Wall -Wextra -Werror -I"$T" -I"$T/device" -o "$W/testgpu" "${DEVICE:-$T/device/testgpu.c}" || exit 1
"$W/testgpu" "$W/gpu" "$W/gpu.trace" & GPU=$!
printf 'wddmgpu_test.exe %s\n' "$@" > "$W/list.txt"
sed "s/%LIMIT%/${LIMIT:-60}/" "$VMDIR/guest/tests.cmd" > "$W/go.cmd"
# REGOPTS="Value=1 ..." as in win-gpu-tests.sh, set before the first test installs the driver
for v in ${REGOPTS:-}; do echo "reg add HKLM\\SYSTEM\\CurrentControlSet\\Services\\wddmgpu /v ${v%=*} /t REG_DWORD /d ${v#*=} /f > nul"; done > "$W/pre"
# GFXSET="Value=1 ..." goes to the graphics key, as in win-gpu-tests.sh
for v in ${GFXSET:-}; do echo "reg add HKLM\\SYSTEM\\CurrentControlSet\\Control\\GraphicsDrivers /v ${v%=*} /t REG_DWORD /d ${v#*=} /f > nul"; done >> "$W/pre"
cat "$W/pre" "$W/go.cmd" > "$W/go2"; mv "$W/go2" "$W/go.cmd"
LDX_ISO=$iso IMG=${IMG:-64} XTRA="-machine memory-backend=ram -object memory-backend-memfd,id=ram,size=3072M,share=on -device '{\"driver\":\"vfio-user-pci\",\"socket\":{\"type\":\"unix\",\"path\":\"$W/gpu\"}}' ${XTRA:-}" \
    "$VMDIR/run-tests.sh" "$n" "$W/go.cmd" "$secs" "$B/user/wddmgpu_test.exe" "$B/driver/wddmgpu.sys" "$B/umd/wddmgpu_um.dll" "$T/driver/wddmgpu.inf" "$LDX_TRUN" "$W/list.txt"
r=$?
cp "$W/gpu.trace" "$LDX_WORK/vm.$n/gpu.trace"
exit $r
