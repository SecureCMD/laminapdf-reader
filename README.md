# LaminaPDF Reader

A fast PDF reader for Android, iOS, iPadOS, macOS, Windows and Linux, built on the
[LaminaPDF](https://github.com/SecureCMD/laminapdf) engine.

**Status:** early development, no stable release yet. The Android app is functional and under active
testing (API 27+, `arm64-v8a` and `armeabi-v7a`), currently verified on a SHIELD Tablet K1 (Android 8.1,
Tegra K1, 2 GB RAM). Other platform shells are not in the tree yet.

Current Android reader capabilities:

- Tiled CPU rendering through the GLES 3 backend, with adaptive tile upload, a provisional layer while
  zooming, one-pixel tile bleed and directional page prefetch.
- Large documents open without blocking: the page tree is indexed in the background, with a non-blocking
  progress indicator, and page loads and tile renders are cancellable.
- Rendering placeholder with page-load progress while the first tiles arrive.
- Disk tile cache for near-instant reopen of already rendered views.
- Search across the document with incremental results, snippets, on-page highlighting and next/previous
  navigation.
- Contents sheet with page thumbnails, go-to-page dialog with page labels, and remembered reading
  position/zoom per document.
- E-paper mode, debug performance overlay (debug builds), and Android system font fallback for
  non-embedded PDF fonts.

## Repository layout

| Directory | Contents |
|---|---|
| `core/` | Shared C++ application core: documents, view state, settings, search and annotation models, AI assistant, MCP server |
| `canvas/` | Shared document canvas: layout, scheduler, tile pipeline, gestures and drawing |
| `android/` | Android app (Kotlin, Jetpack Compose) and JNI bridge |
| `external/laminapdf/` | The LaminaPDF engine (git submodule, 0.5.0) |
| `patches/` | Local engine patches applied to the submodule until they land upstream |
| `scripts/` | Maintenance scripts (engine patch application) |
| `testdata/`, `tests/`, `tools/` | Test PDFs and screenshots, tests and development tools |

Directories appear as their first code lands.

## Getting the source

```sh
git clone --recurse-submodules https://github.com/SecureCMD/laminapdf-reader.git
```

## Applying the local engine patches

The reader carries two local patches against the LaminaPDF 0.5.0 submodule:

- `patches/laminapdf-engine-font-fallback.patch`: Android system font fallback for non-embedded fonts.
- `patches/laminapdf-engine-segments-progress.patch`: 2-point stroke fast path and page-load progress
  callback.

Apply them once after cloning or updating the submodule (the script is idempotent):

```sh
sh scripts/apply-engine-patch.sh
```

## Building the core

Requires CMake 3.24 or later and a C++20 compiler.

```sh
cmake --preset release
cmake --build --preset release
ctest --preset release
```

The `debug` and `asan` (AddressSanitizer and UndefinedBehaviorSanitizer) presets work the same way.

## Building the Android app

Requires JDK 17 and the Android SDK (the build installs the NDK and CMake versions it needs), after
applying the engine patches above.

```sh
cd android
./gradlew assembleDebug
```

The debug APK supports API 27+ on `arm64-v8a` and `armeabi-v7a`. Debug builds compile the native code
optimised, so that performance can be measured on them. Install it with:

```sh
adb install -r android/app/build/outputs/apk/debug/app-debug.apk
```

Other platform apps are added as they land.

## Licence

Copyright © SECURE CODE METADYNAMICS SL.

LaminaPDF Reader is distributed under the Mozilla Public License 2.0. See [`LICENSE`](LICENSE).
The LaminaPDF engine is distributed under the MIT licence.

"LaminaPDF" and the LaminaPDF logo identify the official apps. Modified versions must use a different
name and icon.
