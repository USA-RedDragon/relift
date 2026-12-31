# Packaging

What `relift build` makes for each host, and where the game's title and icon
come from. The settings named here (`package.*`, `toolchain.*`) are listed in
[Settings](../reference/configuration.md).

Every output is named after the project: the `name` in the `[game]` table of
`relift.toml`, else the name of the project folder, cut down to lowercase ASCII
letters, digits and dashes (`Example Project 2` becomes `example-project-2`).
The same file name is used on every host: the program (`example-project-2`, or
`example-project-2.exe` on Windows), the dev build in `dev/`, the app bundle,
the AppImage, the APK and its library, and the iOS app. A title that a host
shows to people (an app label, the desktop entry name) is the program's own
title, kept apart from the file name.

| Host | `relift build` output for eligible release builds |
|---|---|
| Linux | the program, plus `<project>.AppImage` beside it when AppImage packaging is enabled and `appimagetool` is available |
| macOS | the program, plus a signed `<project>.app` when desktop packaging is enabled; notarization is optional |
| Windows | the release executable and any runtime DLLs |
| WebAssembly (`--target wasm32-wasip1`) | a local `.wasm` module for a browser or standalone runtime; [supported inputs](#webassembly-output) |
| Android (`--target android-arm64` or `android-x64`) | a signed APK |
| iOS (`--target ios-arm64` or `ios-sim-arm64`) | an app signed for a device, or ad hoc for the simulator |
| [PlayStation 4](#playstation-4-gamecube-host) | No `relift build` target. The separate cross-build produces a GameCube host library. |

`relift run` and the dev build are not packaged.

Every release carries the same common runtime, font and shader notices. Find
these in `usr/share/licenses/<project>/` inside an AppImage, `assets/licenses/`
inside an APK, `Contents/Resources/licenses/` inside a macOS app, or
`Relift.Licenses/` inside an iOS app. Keep `licenses/` alongside standalone
Windows and WASM outputs and the PS4 host build's output. AppImage and APK also include notices
specific to the components their packagers add. `runtime-NOTICES` includes the
screen-shader dependencies' MPL terms and source links; keep the source archive
for the exact build available with its distribution or release.

In a game with the runtime menu, open **Settings → Licenses** to read the
bundled notices. The menu lists sections from `runtime-NOTICES`; it does not
embed copies in the game. To add a section, update
`relift/licenses/runtime-notices.json` and run
`python3 -I scripts/ci/package_notices.py --write`. `name` and `notice` are
required. Optional `license`, `group`, `links` (label and HTTPS URL pairs) and
`also` (additional source files for one notice) control the listing and reader.
Without a group the section appears under **Game components**. Keep the original
license files verbatim; the generator copies them into the package notice.

## PlayStation 4: GameCube host

The experimental x86-64 host draws GameCube GX commands on the PS4 GPU
through opengnm. It reads one controller, presents video through VideoOut
and runs silently. It does not build other guests or produce an installable
application. The generic TEV shader does not implement indirect texturing,
multisample passes, pixel engine counters or bounding-box feedback.

A hardware prototype (paired arithmetic at `af7443d28`) measured **3.90
fields/s** and **10.92 fields/s** in two scenes of a GameCube program. All 21
and all 51 sampled frames matched their references pixel for pixel, with no
fields skipped. Those are video
fields per second, not frames per second or real-time playback. The prototype
used game-specific shaders. The public build includes only the generic
shaders and has not been measured on hardware.

On x86-64 Linux, install rustup, Clang, LLVM, LLD, make, Python 3 with Mako
and PyYAML, glslang and SPIR-V Tools. From the repository root, run:

```sh
rustup toolchain install
rustup target add x86_64-unknown-freebsd
scripts/ci/ps4.sh
```

The script verifies download checksums, builds the shader compiler and runs
native tests with stand-ins for console calls. It then links a synthetic
GameCube program into `gamecube.elf`, using relift's startup object, linker
script and five generated import stubs. These stubs describe platform imports;
their code is not part of the ELF. The build still uses headers from the
pinned OpenOrbis SDK, source-built OpenOrbis musl and libunwind, and LLVM
compiler-rt builtins.
Flipper uses Rust's FreeBSD target for the x86-64 calling convention, without
the Rust standard library. Rust panics abort. The prebuilt `alloc` library still
references exception handling routines, so the host links the source-built
libunwind and aborts if a foreign exception reaches its Rust personality
callback. The check relinks the same objects against the pinned SDK runtime
archives and compares link inputs, retained members, imports and external
symbols. It does not run the ELF or require a console.

The script prints the paths to `librelift-ps4.a`, `libopengnm.a` and
`librelift_gpu_flipperc.a`. To link your own program, replace the synthetic
unit and DOL in `runtime/hosts/ps4/tests/link.c` with your lifted units and
DOL. Build the units with `RL_CODE_WINDOWS` and `RL_CODE_WIN_BITS=32` and
pass the program to `rl_gc_main`. The build stages common notices and the exact
source-runtime notice in `$BUILD/licenses/`. `$BUILD/ps4-runtime/dist/` contains
the verified runtime files, the same notice and a checksummed source kit. See
`scripts/toolchain/ps4-runtime/README.md` for a rebuild without the SDK.
There is no PS4 launcher, installable package or deployment step at this stage.

The external tools are [OpenOrbis](https://github.com/OpenOrbis/OpenOrbis-PS4-Toolchain)
(GPL-3.0 toolchain), [opengnm](https://github.com/PS4-OpenGNM/opengnm) and
[opengnm-psbc](https://github.com/PS4-OpenGNM/opengnm-psbc) (MIT projects;
the compiler also contains Mesa and other separately licensed sources).
The build uses the Orbis driver, not the generic driver's captured hardware
initialization tables. These are the pinned versions:

<!-- docgen:code file=scripts/ci/ps4.sh region=ps4-deps -->
```sh
openorbis=v0.5.4
opengnm=4b295ca54c82c83acf308d1c646a2dfa9ae57350
psbc=28697f007862427ebec54388ec972ce6e3545912
```
<!-- /docgen:code -->

## Game title and icon

Where the game carries them, they become the game's own on every host. A
Switch title's control data gives the title in each language and the icon
(a JPEG, converted to PNG once at build time); the identity section stores
both (`identity.names`, `identity.default_language`, `identity.icon` with its
format, width and height), so a launcher reads them without running the
game, and the program registers the same bytes with the runtime at start-up.
The SDL3 window then takes the title in the language of the `language`
setting (`RELIFT_LANGUAGE`), else of the host's language settings, falling
back to the default language, and the game's icon as its window icon (Linux
under X11 and Wayland, macOS, where it is also the Dock icon, and Windows).
On Windows the program also links the icon and the title as its icon and
version resources. The AppImage's desktop entry and icon, the Android
launcher label and icon (`relift::icon::launcher_pngs`), the iOS home screen
icons and the name and `.icns` icon of the macOS `.app` come from the same
data.

A cartridge header holds neither a readable title nor an image, so a Game
Boy, Game Boy Color or Game Boy Advance program is titled with the project
name, its window has no icon, and a Windows executable keeps the system's
default one. Only the packages that need some icon (the AppImage desktop
entry, the Android launcher, the iOS home screen and the macOS `.app`) get a
generated one.

## Linux: AppImage

An eligible Linux release build can write `<project>.AppImage` beside the
program: one executable that runs on a mainstream distribution with nothing
installed but glibc and the system's graphics stack. It holds the program, the shared
libraries it needs that a distribution cannot be relied on to have (SDL3), a
desktop file and icon, the self-description (`relift info <game>.AppImage`
reads it without running the game) and the license of everything bundled
(`usr/share/licenses/<game>/BUNDLED.txt`). The Vulkan loader, GPU drivers,
the C library and the display and audio servers are always the system's. A
Switch game's romfs and DLC go inside as plain images (`romfs.img`); saves,
settings and the SD card go to `$XDG_DATA_HOME/<game>` (default
`~/.local/share/<game>`), never into the AppImage.

Packaging uses an explicitly configured `toolchain.appimagetool`, the
launcher-provided tool, `appimagetool` on `PATH`, or a verified cache entry, in
that order. The Builder asks before downloading this optional tool. On Linux
x86-64 or ARM64, set `RELIFT_APPIMAGETOOL_DOWNLOAD=1` for a CLI build to allow
a download of the pinned tool if none is available locally. The CLI tries
the configured release mirror, then upstream. Only the pinned SHA-256 is
accepted, and it is checked again on reuse. On an offline machine, place the
matching upstream asset at `<cache>/sdk/appimagetool/<version>/appimagetool-linux-<host>.AppImage`
(`x64` or `arm64`) and make it executable. `RELIFT_APPIMAGE_CACHE_ONLY=1`
blocks both AppImage tool and runtime downloads. Resource preflight never
fetches either, even when the build may download it later.

Without the tool, `package.appimage = "auto"` prints a hint and skips the
AppImage, while `"always"` fails the build. `"never"` skips packaging. Relift
builds the AppImage runtime (the executable at the start of the file) from AppImage/type2-runtime
20251108. The first packaging build fetches the architecture's stub from
relift's release mirror, if configured, or GitHub Releases. It checks the
stub against `scripts/toolchain/appimage-runtime/SHA256SUMS` before placing it
in `<cache>/sdk/appimage-runtime/<tag>/<arch>`. Later builds use the same
verified cached file without network access. For an offline machine, copy
the matching `runtime-<arch>` asset to that cache path as `<arch>`.

`RELIFT_APPIMAGE_RUNTIME` names a local copy instead: a `runtime-<arch>` file,
or a folder holding it (the output of `scripts/toolchain/appimage-runtime`,
or the release assets). It is the way to package before the release is
published, or on a machine with no network. The file must have the same
pinned SHA-256 as a download, or the build fails and nothing is cached; one
that matches is copied into the cache path above like a download, and no
download is tried. It takes effect even with `RELIFT_APPIMAGE_CACHE_ONLY=1`.

The stub is separate from the application and statically links libraries,
including LGPL-2.1 libfuse. `usr/share/licenses/<game>/appimage-runtime-NOTICES.txt`
carries their full license texts and the source offer. The
[AppImage runtime toolchain release](https://github.com/USA-RedDragon/relift/releases/tag/toolchain-appimage-runtime-v0.0.0)
provides both stubs, the upstream source archive, checksums and the corresponding
source and link inputs. Start with `RELINK.md` in the relinking archive to
relink the stub or replace it without changing the appended SquashFS. Test and
corpus runs that exercise the program, not the package, set
`RELIFT_PACKAGE_APPIMAGE=never`. `package.appimage` is `auto` (the default),
`always` (a missing tool fails the build) or `never`.

To make the AppImage run on distributions older than the build machine, run
`runtime/tools/linux-sdk.sh` once. It builds SDL3 for glibc 2.28 into the
cache; `relift build` then compiles with `zig cc` for that glibc and links
that SDL3, and the AppImage asks for glibc 2.28 or newer. Without it the
program is built with the host compiler and asks for the host's glibc (the
build summary prints it).

## Supplying an Apple SDK on the command line

On a Mac the default build still uses the selected developer tools. For
an explicit Apple target on another host, point `relift build` at your own
SDK. relift does not download Xcode or distribute Apple files.

```sh
relift build --target macos-arm64 --apple-sdk /path/to/MacOSX.sdk
relift build --target macos-x64
relift build --target ios-arm64 --apple-sdk /path/to/iPhoneOS.sdk
relift build --target ios-sim-arm64 --apple-sdk /path/to/Xcode.xip
```

Use a macOS 13+ or iOS 15+ SDK with the target architecture, headers and
link stubs intact. Each platform's validated path is remembered under
`<cache>/apple/`. Repeat `--apple-sdk` to replace it. An Xcode `.xip` or
`.dmg` you already have also works: Python 3 extracts just the selected
SDK into that cache. DMGs additionally need `7zz` or `7z` and a supported,
unencrypted filesystem. Use only trusted archives: extraction checks the
XIP payload digest, not Apple's signature. If the format is unsupported,
provide the extracted `.sdk` folder instead.

Cross builds use Clang (`toolchain.clang` or `PATH`), LLVM's `ld64.lld`
and, off Mac, `rcodesign` from apple-codesign (MPL-2.0) on `PATH`.
Off-Mac bundles are signed ad hoc. This is not Developer ID signing or
notarization. A physical iPhone still needs a development signature and
provisioning profile; use the Mac workflow below for installation.

The Apple SDK does not include SDL3, Opus or MoltenVK. Provide static
libraries built for the target under `<cache>/sdk/{sdl3,opus,moltenvk}/`
using `arm64-ios`, `arm64-ios-sim`, `arm64-macos` or `x86_64-macos` as the
next directory, with `include/` and `lib/libSDL3.a`, `lib/libopus.a` or
`lib/libMoltenVK.a` respectively. iOS requires SDL3 and Opus. macOS can
also build headless without them. Switch rendering requires MoltenVK.

For iOS, run the helper once per target on a Mac with Xcode, Python 3,
CMake and Ninja. A missing library error prints the command for the
selected runtime and cache, including the runtime unpacked by a release
build. From a source checkout, for example:

```sh
python3 -I runtime/tools/cross/ios_deps.py --cache "$HOME/relift-cache" --target ios-arm64
relift --cache-dir "$HOME/relift-cache" build --target ios-arm64
```

Use `ios-sim-arm64` instead for the simulator. The helper downloads and
checks the pinned sources and MoltenVK archive, builds SDL3 and Opus and
replaces the target's library directories. `relift build` does not run it.
To cross-build elsewhere, copy the resulting target directories to the
same locations under that host's cache.

## macOS: app bundle

The program goes into `Contents/MacOS` behind a launcher script that sets
the per-user folders; the libraries it links (SDL3, MoltenVK and what they
link, from outside `/usr/lib` and `/System`) go into `Contents/Frameworks`
with their install names rewritten to `@rpath`, and a Switch game's `romfs/`
and `dlc/` go into `Contents/Resources`. Everything is signed inside out:
with `toolchain.codesign-identity` under the hardened runtime and a secure
timestamp, or ad hoc when there is none. The program needs no entitlement.
`package.notarize` submits a zip of the bundle with the `package.notarize-*`
API key and staples the ticket to the bundle, so it opens offline.

## WebAssembly output

`relift build --target wasm32-wasip1` builds a local module, not a web
service. Use Zig with wasm tail calls and, for Game Boy, the pinned Rust
compiler with `rustup target add wasm32-wasip1`. From an imported Game Boy
project, build without `--dev` or mods. The resulting `program.wasm`
contains the input cartridge: keep it private. In a separate directory
without a project, a WASI command named `input.wasm` can also be lifted
through C and linked as `command.wasm`. A static x86-64 Linux project also
produces `command.wasm` for a narrow subset: a single fixed-address image
below 64 MiB, with `write` to stdout or stderr, `exit` and `exit_group`.
The freestanding `x86_64_syscall` corpus variant exercises this path;
there is no Linux loader, libc startup, argument stack or `mmap` support.

Open `runtime/host/wasm/index.html` directly for non-streaming WASI commands.
Select the trusted **compiled module**; commands take space-separated arguments
and print output and exit status.

Game Boy, Game Boy Advance and Nintendo 64 builds ship `index.html` and
`licenses/` beside `program.wasm`. These games stream RGB frames and wait
for input over a shared-memory host channel (`runtime/host/wasm/channel.h`),
so they need an HTTP server that sets the cross-origin isolation headers. Run
this command from the packaged folder:

```sh
relift serve-web
```

Open the printed address (normally `http://127.0.0.1:8000/`) in Firefox or
Chromium and choose `program.wasm`. Also choose `licenses/runtime-NOTICES`
to read the bundled licenses: the file picker cannot read a selected file's
neighbors. Or open `http://127.0.0.1:8000/index.html?module=program.wasm` to
load the game and its sibling notices automatically. If you open the packaged
HTML directly (`file://`), Settings and Licenses still work, but streaming
playback does not start. The viewer shows the active keyboard bindings. Game Boy defaults to
arrows, X and Z for A and B, Backspace for Select and Enter for Start.

The viewer embeds WebAssembly compiled from the native C notice parser, so it can
read notices even when opened directly as a local HTML file. When changing the C
parser or its browser interface, regenerate the embedded module with
`python3 runtime/host/wasm/build-notice-parser.py` (use the pinned Zig version
from `scripts/ci/lib.sh`). CI checks the embedded Wasm bytes against a rebuild.

For standalone execution, use `wasmtime command.wasm a b`. For Game Boy,
give it a directory with `--dir DIR::/relift` holding the key messages in `in`
and read the video messages from `out` (see `scripts/ci/wasm-frames.py`). Send physical
key edges as `E` events before the `K` frame word (zero except for the DS pen).
The end of `in` stops the program. Rebuild older modules that expected button bits.

A WASI module with no `_start` is a library: `relift build --target wasm32-wasip1`
writes `library.wasm`, a reactor whose scalar exports (i32, i64, f32, f64) have
the original names and types, and `library.txt` listing them. Other code links
against it like against the original; pass buffers through the library's own
allocator and check pointer and length pairs with `relift_memory_check`.

`relift` itself builds for `wasm32-wasip1` (see `scripts/ci/zig-cc-wasi.sh`) and
runs in Wasmtime: it imports and lifts a ROM and writes the C, then stops,
because WebAssembly cannot start the C compiler.

This experimental target covers the synthetic cartridges and simple
single-threaded commands and libraries, not general desktop or graphics APIs.
The lifted WASI command supports arguments, writing, descriptor status/seek/close
and exit, with a 64 MiB guest memory limit. No filesystem grants, audio,
persistent saves, hot loading or GPU support yet.

## Android: APK

The program is a shared library, `lib<project>.so`, that SDL's Java activity
loads and enters through `SDL_main`. relift drives the Android SDK's own
tools (`aapt2`, `d8`, `zipalign`, `apksigner`) and `javac`, with no Gradle;
`toolchain.android-sdk` and `toolchain.android-ndk` find them. The APK
needs Android 11 (API 30) or newer. It is signed with
`package.android-keystore`, else a debug key in the cache, under the
application id `package.android-id`. The app has settings pages, including
the choice of a custom Vulkan driver package. Game Boy and GBA apps keep the
battery save in the app's own folder and show the on-screen controller on
the touch screen. A Nintendo DS app holds the whole cartridge image in
`lib<project>.so` (stored uncompressed and page aligned in the APK, so one file is
the game), keeps its save in the app's own folder (`battery.sav`, also written
when the app goes to the background), turns with the device (portrait and
landscape, live), draws the two screens by the `video.nds_layout` setting and
takes touches on the bottom screen's picture as the pen, wherever it is drawn
and scaled. A device with a second display (a dual-screen handheld, a
foldable, a phone with a connected display) shows the top screen on the first
display and the bottom screen on the second through an Android Presentation,
by the `video.nds_displays` setting, with touches on the second display as the
pen ([input reference](../reference/input.md#nintendo-ds)). Every display is
drawn by the GPU: the second one gets a Vulkan swapchain of its own on the
same device, with the same picture options and scaling (`picture.aa`,
`picture.filter`) as the first, presented from a thread of its own so the
game never waits on it. When that display is unplugged the game falls back
to the one-display layout, and it takes the display again when it comes back. A Switch game's data is not in the APK: `relift push
--target android-arm64` copies it to the device.

## iOS: app

The program is one statically linked executable (iOS loads no code besides
the system's), handed to SDL's UIKit glue. A device build is signed with
`package.ios-identity` (else the first Apple Development identity) and
`package.ios-profile` (else a profile from Xcode's folders that covers
`package.ios-id`); a simulator build is signed ad hoc. A Switch game's data
goes into the bundle (`package.ios-data = "bundle"`, the default) or into
the app's Documents (`documents`), copied there with `relift push --target
ios-arm64`.

## Data on phones

Android and iOS apps of a Switch game check the game data against the app's
`data-manifest.txt` at start (sizes, and SHA-256 with
`RELIFT_DATA_VERIFY=hash`; [the C runtime](../../runtime/README.md)); a missing or short file
stops the app with a message naming it. `relift push` copies the data and
checks it the same way.
