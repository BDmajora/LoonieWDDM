#!/bin/bash
# PROJECT:     LoonieWDDM
# LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:     Refresh src/ and patches/ from a LiberNT tree, uncommitted work included
# COPYRIGHT:   Copyright 2026 LoonieWDDM contributors
#
# Usage: scripts/sync-from-libernt.sh <LiberNT tree>
# Reads the LiberNT tree and never writes to it. src/ and patches/ are replaced.
set -euo pipefail
TREE=$(cd "${1:?usage: sync-from-libernt.sh <LiberNT tree>}" && pwd -P)
HERE=$(cd "$(dirname "$0")/.." && pwd -P)
[ -f "$TREE/ntos/CMakeLists.txt" ] || { echo "$TREE is not a LiberNT tree" >&2; exit 1; }
mapfile -t WANT < <(grep -vE '^(#|!|$)' "$HERE/scripts/manifest.txt")
mapfile -t SKIP < <(sed -n 's/^!//p' "$HERE/scripts/manifest.txt")
OUT=(); for s in "${WANT[@]}"; do OUT+=(":(exclude)$s"); done
EXCLUDE=(); for s in "${SKIP[@]}"; do EXCLUDE+=(":(exclude)$s"); done

NEW=$(mktemp -d "$HERE/.src-new.XXXXXX")
trap 'rm -rf "$NEW"' EXIT
cd "$TREE"
export GIT_OPTIONAL_LOCKS=0
# Tracked and new files; ignored files and files deleted in the working tree stay behind
git ls-files -z -c -o --exclude-standard -- "${WANT[@]}" "${EXCLUDE[@]}" |
    while IFS= read -r -d '' f; do [ -f "$f" ] && printf '%s\0' "$f"; done |
    sort -zu | rsync -a --from0 --files-from=- ./ "$NEW/"
chmod 755 "$NEW"
rm -rf "$HERE/src"; mv "$NEW" "$HERE/src"; trap - EXIT

# The work that is not in src/, against the index: the index holds the last merge with LiberNT
changes() # <patch> <paths>: changed files, then new ones
{
    local patch=$1; shift
    git diff --no-ext-diff --no-textconv --binary -- "$@" > "$patch"
    git ls-files -z -o --exclude-standard -- "$@" | while IFS= read -r -d '' f; do
        git diff --no-ext-diff --no-textconv --binary --no-index -- /dev/null "$f" >> "$patch" || true
    done
}
GRAPHICS=(subsystems/win/win32k sdk dll/directx drivers/directx drivers/video modules submodules)
changes "$HERE/patches/graphics.patch" "${GRAPHICS[@]}" "${OUT[@]}"
REST=(); for s in "${GRAPHICS[@]}"; do REST+=(":(exclude)$s"); done
changes "$HERE/patches/windows-subsystems.patch" . "${REST[@]}" "${OUT[@]}"
{ echo "base $(git rev-parse HEAD)"; if m=$(git rev-parse -q --verify MERGE_HEAD); then echo "merged $m"; fi; } > "$HERE/patches/libernt-base.txt"
echo "src: $(find "$HERE/src" -type f | wc -l) files; $(tr '\n' ' ' < "$HERE/patches/libernt-base.txt")"
