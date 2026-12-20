#!/bin/sh
# Apply the local engine font-fallback patch to the external/laminapdf submodule.
# Idempotent: exits 0 if the patch is already applied.
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
sub="$root/external/laminapdf"
patch="$root/patches/laminapdf-engine-font-fallback.patch"

if git -C "$sub" apply --reverse --check "$patch" 2>/dev/null; then
    echo "engine patch already applied"
elif git -C "$sub" apply --check "$patch" 2>/dev/null; then
    git -C "$sub" apply "$patch"
    echo "engine patch applied"
else
    echo "engine patch does not apply cleanly (external/laminapdf changed?); refresh patches/laminapdf-engine-font-fallback.patch" >&2
    exit 1
fi
