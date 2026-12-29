#!/bin/bash
# PROJECT:     LoonieWDDM
# LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:     Build and run the C host tests of a configured LiberNT tree with the system's own GCC
# COPYRIGHT:   Copyright 2026 LoonieWDDM contributors
#
# Usage: scripts/run-c-host-tests.sh <LiberNT output folder> <work folder> [regex]
# The tests include the real kernel files, so they need the whole tree. Ninja's host_tests target leaves the C tests
# out when the cross compiler differs from the host's; a folder of its own avoids that.
set -euo pipefail
OUT=$(cd "${1:?usage: run-c-host-tests.sh <LiberNT output folder> <work folder> [regex]}" && pwd -P)
mkdir -p "${2:?missing work folder}"; WORK=$(cd "$2" && pwd -P)
SCRIPT=$(ls -t "$OUT"/submodules/CMakeFiles/host_tests_build-*.sh 2>/dev/null | head -1)
[ -n "$SCRIPT" ] || { echo "$OUT has no host tests: configure and build it first" >&2; exit 1; }
# The build's own configure command, with another folder and compiler
grep -a -m1 "HOSTWDK_TARGET_NTDDI" "$SCRIPT" | sed -E "s# -B [^ ]+# -B \"$WORK\"#; s# -DCMAKE_C_COMPILER(:[A-Z]+)?=[^ ]+# -DCMAKE_C_COMPILER=$(command -v gcc)#; s# -DCMAKE_CXX_COMPILER(:[A-Z]+)?=[^ ]+# -DCMAKE_CXX_COMPILER=$(command -v g++)#" > "$WORK/configure.sh"
bash "$WORK/configure.sh" > "$WORK/configure.log" 2>&1 || { tail -20 "$WORK/configure.log" >&2; exit 1; }
cmake --build "$WORK" -- -k 0 > "$WORK/build.log" 2>&1 || grep -E " error: |undefined reference" "$WORK/build.log" | sort -u | head -20
cd "$WORK" && ctest -j"$(nproc)" -R "${3:-dxgkrnl|dxgmms2|cdd}" --output-on-failure
