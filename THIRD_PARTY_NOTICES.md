# Third-party notices

The root Apache License 2.0 applies to original OpsGlyph code and documentation.
It does not replace the licenses of dependencies, SDKs, operating-system
packages, or hardware documentation.

The project pins direct dependencies in `Cargo.lock`, `firmware/uv.lock`,
`firmware/platformio.ini`, and `simulator/CMakeLists.txt`. A binary distributor
must inventory the exact resolved build and include every applicable copyright
notice and license text. The release process copies those materials beside the
artifacts instead of relying on this summary alone.

## Firmware and simulator

| Component | Pinned version | License relevant to redistribution |
|---|---:|---|
| PlatformIO Core | 6.2.0 | Apache-2.0 |
| PlatformIO Espressif 32 platform | 8.0.0 | Apache-2.0 platform scripts; the selected framework and tool packages retain their own terms |
| Arduino-ESP32 | 3.3.12 through the platform | LGPL-2.1, with separately licensed bundled components |
| LovyanGFX | 1.3.1 | FreeBSD/BSD and inherited MIT notices in its `license.txt` |
| LVGL | 9.6.0 | MIT |
| ArduinoJson | 7.4.3 | MIT |
| SDL | system dependency of the desktop simulator | zlib |
| libcurl | system dependency of the desktop simulator | curl license |

Arduino-ESP32 is linked into the ESP32 image. Publishing that binary requires
the corresponding LGPL notice and sufficient machine-readable source, build
scripts, and relink materials for the exact distributed image. OpsGlyph release
automation must default to source-only firmware when it cannot demonstrate that
the relink bundle matches the binary.

## Rust server and Home Assistant package

The server statically links the target-specific Cargo dependency graph, including
bundled SQLite 3.54.1 through `libsqlite3-sys` 0.40.0. SQLite's deliverable code
is dedicated to the public domain; the release bundle preserves its source
blessing and links to the official copyright statement. The lockfile contains
packages under permissive licenses such as
Apache-2.0, MIT, ISC, BSD, Unicode-3.0, Zlib, and the Unlicense. The release
directory must contain a generated package manifest and the corresponding license
files for the actual `aarch64-unknown-linux-musl` graph. Run
`scripts/generate-rust-notices` on the locked release revision to create it.

The static ARM64 executable also incorporates code from the target toolchain.
The 0.4.3 release notices contain Rust's standard-library attributions, the
notice for the target sysroot's musl 1.2.5, the LLVM libunwind license, and the
GCC license and runtime exception for startup and runtime objects.

The Home Assistant app builds a container from Alpine Linux and installs runtime
packages during image assembly. Alpine packages and the base image retain their
own licenses. Preserve the package database or SBOM from the tested image with
the release evidence. The app archive contains build instructions and a server
binary; it does not relicense the base image.

## Sources

- [Apache License 2.0](https://www.apache.org/licenses/LICENSE-2.0)
- [Arduino-ESP32 3.3.12 license](https://github.com/espressif/arduino-esp32/blob/3.3.12/LICENSE.md)
- [LovyanGFX 1.3.1 notices](https://github.com/lovyan03/LovyanGFX/blob/1.3.1/license.txt)
- [LVGL 9.6.0 license](https://github.com/lvgl/lvgl/blob/v9.6.0/LICENCE.txt)
- [ArduinoJson 7.4.3 license](https://github.com/bblanchon/ArduinoJson/blob/v7.4.3/LICENSE.txt)
- [SQLite copyright and public-domain dedication](https://www.sqlite.org/copyright.html)

This inventory documents engineering release requirements. It is not legal
advice and does not establish ownership of third-party names or assets.
