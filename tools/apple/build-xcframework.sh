#!/bin/sh
# SPDX-License-Identifier: MPL-2.0
# Copyright SECURE CODE METADYNAMICS SL
#
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.

# Builds the engine, the core and the canvas for iOS devices and the iOS simulator and packs them as
# build/apple/LaminaReaderKit.xcframework: one static library per platform with the C headers and a
# module map, so that Swift imports them as the module LaminaReaderKit; and build/apple/fonts, the substitute
# fonts the app bundles.
# Usage: tools/apple/build-xcframework.sh [Release|Debug]
set -eu
CONFIG="${1:-Release}"
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
OUT="$ROOT/build/apple"
HEADERS="$OUT/headers"
mkdir -p "$OUT"

build() {  # sysroot, folder
    dir="$OUT/$2"
    cmake -S "$ROOT" -B "$dir" -G Ninja \
        -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_SYSROOT="$1" -DCMAKE_OSX_ARCHITECTURES=arm64 \
        -DCMAKE_OSX_DEPLOYMENT_TARGET=16.0 -DCMAKE_BUILD_TYPE="$CONFIG" -DLPR_TESTS=OFF >/dev/null
    cmake --build "$dir" --target lpr_canvas
    # Every static library the canvas needs, merged into one.
    # libjpeg-turbo: only the installed libturbojpeg.a, which holds the whole library (libjpeg.a and the
    # external project's build tree are copies of the same objects).
    libs="$(find "$dir" -name '*.a' ! -name 'libLaminaReaderKit.a' ! -name 'libjpeg.a' ! -path '*-prefix/*' | sort)"
    # shellcheck disable=SC2086
    libtool -static -no_warning_for_no_symbols -o "$dir/libLaminaReaderKit.a" $libs
}

build iphoneos ios
build iphonesimulator ios-simulator

rm -rf "$HEADERS"
mkdir -p "$HEADERS/laminapdf_reader"
cp "$ROOT"/core/include/laminapdf_reader/*.h "$ROOT"/canvas/include/laminapdf_reader/*.h "$HEADERS/laminapdf_reader/"
cat > "$HEADERS/module.modulemap" <<'EOF'
module LaminaReaderKit {
    header "laminapdf_reader/reader.h"
    header "laminapdf_reader/canvas.h"
    link "c++"
    export *
}
EOF

# Substitute fonts for text whose font a PDF does not carry (Liberation, SIL Open Font License 1.1): the
# release the engine's build fetched, shipped as the app's fonts folder.
rm -rf "$OUT/fonts"
mkdir -p "$OUT/fonts"
cp "$OUT"/ios/_deps/liberation_fonts-src/*.ttf "$OUT/fonts/"
cp "$OUT/ios/_deps/liberation_fonts-src/LICENSE" "$OUT/fonts/LICENSE-Liberation.txt"

rm -rf "$OUT/LaminaReaderKit.xcframework"
xcodebuild -create-xcframework \
    -library "$OUT/ios/libLaminaReaderKit.a" -headers "$HEADERS" \
    -library "$OUT/ios-simulator/libLaminaReaderKit.a" -headers "$HEADERS" \
    -output "$OUT/LaminaReaderKit.xcframework" >/dev/null
echo "$OUT/LaminaReaderKit.xcframework"
