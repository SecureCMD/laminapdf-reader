#!/bin/sh
# SPDX-License-Identifier: MPL-2.0
# Copyright SECURE CODE METADYNAMICS SL
#
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# Apply the local engine patches to the external/laminapdf submodule, in order:
#  1. font-fallback.patch: Android system font fallbacks for non-embedded fonts.
#  2. segments-progress.patch: 2-point segment stroke fast path and page load progress callback.
#  3. ps-nested-ifelse.patch: nested PostScript if/ifelse procedures terminate (upstream issue #15).
#  4. armv7-neon.patch: rasterizer SIMD kernels (blend4, opaque blends, prefix16) on ARMv7 NEON.
#  5. jpx-android-threads.patch: two OpenJPEG workers per image on 4+ core Android devices.
# Idempotent: exits 0 if every patch is already applied.
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
sub="$root/external/laminapdf"

for patch in "$root/patches/laminapdf-engine-font-fallback.patch" \
             "$root/patches/laminapdf-engine-segments-progress.patch" \
             "$root/patches/laminapdf-engine-ps-nested-ifelse.patch" \
             "$root/patches/laminapdf-engine-armv7-neon.patch" \
             "$root/patches/laminapdf-engine-jpx-android-threads.patch"; do
    name=$(basename "$patch")
    if git -C "$sub" apply --reverse --check "$patch" 2>/dev/null; then
        echo "$name: already applied"
    elif git -C "$sub" apply --check "$patch" 2>/dev/null; then
        git -C "$sub" apply "$patch"
        echo "$name: applied"
    else
        echo "$name: does not apply cleanly (external/laminapdf changed?); refresh patches/$name" >&2
        exit 1
    fi
done
