#!/bin/bash
# PROJECT:     LoonieDX
# LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:     Run test programs on Windows 11 and keep the output of each
# COPYRIGHT:   Copyright 2026 LoonieDX contributors
#
# Usage: run-commands.sh <folder with the programs> "<exe> [arguments]"...     results go to <folder>.win11/
#   T=<seconds, 170>. Below 80 the VM stops before Windows has booted, which looks like empty results.
. "$(dirname "$0")/../env.sh"
D=$(cd "${1:?folder}" && pwd) || exit 1; shift
{ printf '@echo off\r\nmkdir C:\\p 2>nul\r\ncd /d C:\\p\r\n'
for c in "$@"; do
    e=${c%% *}; o=$(echo "${c// /_}" | sed 's/\.exe//')
    printf 'if not exist %s curl -s -o %s http://10.0.2.2:8471/%s\r\n%s > %s.txt 2>&1\r\ncurl -s -T %s.txt http://10.0.2.2:8471/%s.txt\r\n' "$e" "$e" "$e" "$c" "$o" "$o" "$o"
done; printf 'shutdown /s /t 0\r\n'; } > "$D/run.cmd"
QT=$(( ${T:-170} - 8 )) timeout "${T:-170}" "$VM/win11/run-win11.sh" "$D" "$D.win11"
