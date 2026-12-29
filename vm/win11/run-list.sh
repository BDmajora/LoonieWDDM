#!/bin/bash
# PROJECT:     LoonieDX
# LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:     Run a folder from make-test-list.py on Windows 11; compare with results.py
# COPYRIGHT:   Copyright 2026 LoonieDX contributors
#
# Usage: run-list.sh <folder>     results go to <folder>.win11/     QT=<seconds, 900>  LIMIT=<seconds per test, 60>
. "$(dirname "$0")/../env.sh"
D=$(cd "${1:?folder}" && pwd) || exit 1
{ echo '@echo off'; echo 'mkdir C:\p'; echo 'cd /d C:\p'
for f in "$D"/*.exe "$D/list.txt"; do f=$(basename "$f"); echo "curl -s -o $f http://10.0.2.2:8471/$f"; done
echo "trun.exe list.txt out ${LIMIT:-60} http://10.0.2.2:8471"; echo 'shutdown /s /t 0'; } | sed 's/$/\r/' > "$D/run.cmd"
QT=${QT:-900} "$VM/win11/run-win11.sh" "$D" "$D.win11"
