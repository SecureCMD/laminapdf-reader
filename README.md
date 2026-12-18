# LaminaPDF Reader

A fast PDF reader for Android, iOS, iPadOS, macOS, Windows and Linux, built on the
[LaminaPDF](https://github.com/SecureCMD/laminapdf) engine.

**Status:** early development. Nothing is ready to use yet.

## Repository layout

| Directory | Contents |
|---|---|
| `core/` | Shared C++ application core: documents, view state, settings, search and annotation models, AI assistant, MCP server |
| `canvas/` | Shared document canvas: layout, gestures and drawing |
| `hal/` | Hardware detection and per-device tuning profiles |
| `modules/` | Optional integrations loaded at run time when the device supports them |
| `apple/` | iOS, iPadOS and macOS app (SwiftUI) |
| `android/` | Android app (Kotlin, Jetpack Compose) |
| `windows/` | Windows app (WinUI 3) |
| `linux/` | Linux app (GTK 4, libadwaita) |
| `design/` | Theme resources for each platform |
| `l10n/` | Source strings and their generators for each platform |
| `external/laminapdf/` | The LaminaPDF engine (git submodule) |
| `tests/`, `tools/` | Tests and development tools |

Directories appear as their first code lands.

## Getting the source

```sh
git clone --recurse-submodules https://github.com/SecureCMD/laminapdf-reader.git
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

Requires JDK 17 and the Android SDK (the build installs the NDK and CMake versions it needs).

```sh
cd android
./gradlew assembleDebug
```

Debug builds compile the native code optimised, so that performance can be measured on them.

## Building the iOS and iPadOS app

Requires Xcode, CMake, Ninja and [XcodeGen](https://github.com/yonaskolb/XcodeGen).

```sh
tools/apple/build-xcframework.sh          # engine, core and canvas for devices and the simulator
cd apple
xcodegen generate
xcodebuild -project LaminaReader.xcodeproj -scheme LaminaReader \
  -destination 'generic/platform=iOS Simulator' build
```

The project does not sign: set your own team and profile to run on a device. Other platform apps are added
as they land.

## Licence

Copyright © SECURE CODE METADYNAMICS SL.

LaminaPDF Reader is distributed under the Mozilla Public License 2.0. See [`LICENSE`](LICENSE).
The LaminaPDF engine is distributed under the MIT licence.

"LaminaPDF" and the LaminaPDF logo identify the official apps. Modified versions must use a different
name and icon.
