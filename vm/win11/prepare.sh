#!/bin/bash
# PROJECT:     LoonieDX
# LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:     Make the empty disk, firmware variables and answer file install.sh needs
# COPYRIGHT:   Copyright 2026 LoonieDX contributors
#
# Usage: LDX_PASSWORD=<guest password> LDX_PRODUCT_KEY=<your key> prepare.sh <Windows 11 ISO>
set -euo pipefail
. "$(dirname "$0")/../env.sh"
ISO=$(realpath "${1:?Windows 11 ISO}"); : "${LDX_PASSWORD:?}" "${LDX_PRODUCT_KEY:?}"
mkdir -p "$LDX_WIN11/unattend"; cd "$LDX_WIN11"
[ ! -e win11-base.qcow2 ] || { echo "$LDX_WIN11/win11-base.qcow2 exists, not touching it" >&2; exit 1; }
python3 - "$VM/win11/autounattend.xml.in" unattend/autounattend.xml <<'P'
import os, sys
from xml.sax.saxutils import escape
s = open(sys.argv[1]).read()
for k in ('PASSWORD', 'PRODUCT_KEY'): s = s.replace('@' + k + '@', escape(os.environ['LDX_' + k]))
open(sys.argv[2], 'w').write(s)
P
genisoimage -quiet -J -r -o unattend.iso unattend
cp /usr/share/OVMF/OVMF_VARS_4M.fd ovmf_vars.fd
qemu-img create -q -f qcow2 win11-base.qcow2 64G
[ -e Win11_x64_en-us.iso ] || ln -s "$ISO" Win11_x64_en-us.iso
echo "ready: run install.sh, then set up the guest agent described in docs/vm-lab.md"
