#!/bin/bash
# PROJECT:     LoonieWDDM
# LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:     Run 32-bit test programs on a LiberNT ISO with the standard display
# COPYRIGHT:   Copyright 2026 LoonieWDDM contributors
#
# Usage: run-api-tests.sh <run name> <iso> <seconds> "<exe path> <test>"...    results: $LDX_WORK/vm.<run name>
VMDIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)
. "$VMDIR/env.sh"
r=$1 i=$(realpath "$2") s=$3; shift 3
W=$(mktemp -d "$LDX_WORK/api.XXXXXX"); trap 'rm -rf "$W"' EXIT
F=(); for c in "$@"; do e=${c%% *}; [[ " ${F[*]} " == *" $e "* ]] || F+=("$e"); a=${c#* }; echo "$(basename $e) $a"; done > "$W/list.txt"
for c in "$@"; do e=${c%% *}; [[ " ${F[*]} " == *" $e "* ]] || F+=("$e"); done
sed "s/%LIMIT%/${LIMIT:-120}/" "$VMDIR/guest/tests.cmd" > "$W/go.cmd"
LDX_ISO=$i IMG=${IMG:-128} "$VMDIR/run-tests.sh" "$r" "$W/go.cmd" "$s" "${F[@]}" "$LDX_TRUN32" "$W/list.txt" > /dev/null 2>&1
d=$LDX_WORK/vm.$r; echo "== $r"; for f in $d/fat/out/*.txt; do printf '%-40s %s\n' "$(basename "$f" .txt)" "$(tr -d '\r' < "$f" | grep -aE "tests executed|TRUN" | tr '\n' ' ' | cut -c1-150)"; done
