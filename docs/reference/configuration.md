# Configuration

relift reads its own settings from `relift.toml` in the working directory (or
the file given with `-c`), then `RELIFT_*` environment variables, then flags.
The project folder has one `relift.toml` for both: the keys below go at the top
level and in the `[toolchain]`, `[emit]` and `[package]` tables, and the
project's own data goes in the tables `[game]`, `[hints]`, `[settings.<key>]`,
`[input]`, `[mods]`, `[n64]` and `[nds]`, which `relift import` and `relift run` write and
which this page does not list. The settings loader skips those tables, so a
mistyped setting is still an error. A project folder from an earlier relift has
a `game.toml`; relift stops and says to move its tables into `relift.toml`.
`relift.example.toml` lists every key. The table below is generated from the
settings struct (`relift/src/settings.rs`) by docgen; CI fails when it is
stale. The built program's own run-time settings and environment
switches are in [the C runtime](../../runtime/README.md).

Desktop builds use Zig by default: an explicit `toolchain.zig` path, then
launcher-managed Zig, then `zig` on `PATH`. For ordinary native builds
without Zig, relift can still use `clang` on `PATH`. To select a particular
clang instead, pass `relift --toolchain.clang /path/to/clang build`, set
`RELIFT_TOOLCHAIN_CLANG`, or set this in `relift.toml`:

```toml
[toolchain]
clang = "/path/to/clang"
```

On Linux x86-64 GNU, profile-guided builds with Zig 0.17.1 use the managed
LLVM 21.1.8 pair: `llvm-profdata` and its adjacent `libclang_rt.profile.a`.
For a command-line installation, point `RELIFT_LLVM_PROFDATA` at the absolute
path of the profiler in the unpacked pair. A configured clang remains an
option; use its matching profile runtime and `llvm-profdata`. Targets that
specifically use Zig still require it. Apple and Android SDK builds have
separate prerequisites, and the browser launcher uses its own WebAssembly
toolchain.

In the runtime **Graphics → Upscaling** menu, **Arm ASR** is opt-in (`picture.upscaler=asr`).
It uses motion and depth from an in-frame Vulkan upscaler. If the device lacks the required
16-bit shader and storage image features, it falls back to FSR 2. For spatial-only scaling it
uses FSR 1. Auto does not select Arm ASR.

<!-- docgen:output crate=relift bin=relift args="settings --markdown" code=false -->
| Key                             | Type    | Default         | Environment                            | Flag                              | Description                                                                                                                                                                                                                                                                                                                                                                                                                                                                                          |
|---------------------------------|---------|-----------------|----------------------------------------|-----------------------------------|------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------|
| `cache-dir`                     | string  |                 | `RELIFT_CACHE_DIR`                     | `--cache-dir`                     | where lifted, emitted and built artifacts are cached (empty: the user cache dir)                                                                                                                                                                                                                                                                                                                                                                                                                     |
| `jobs`                          | integer | `0`             | `RELIFT_JOBS`                          | `-j`, `--jobs`                    | worker threads for every parallel stage of a build: analysis, emit and compile (0: one per CPU)                                                                                                                                                                                                                                                                                                                                                                                                      |
| `runtime-dir`                   | string  |                 | `RELIFT_RUNTIME_DIR`                   | `--runtime-dir`                   | the C runtime sources to build against (empty: the ones beside this relift's source)                                                                                                                                                                                                                                                                                                                                                                                                                 |
| `color`                         | string  | `auto`          | `RELIFT_COLOR`                         | `--color`                         | color in output: auto (a terminal that shows it, and NO_COLOR unset), always or never                                                                                                                                                                                                                                                                                                                                                                                                                |
| `shader-math`                   | string  | `exact`         | `RELIFT_SHADER_MATH`                   | `--shader-math`                   | the GPU float math of the shader tables a build makes for this machine: exact (the console's results), or native or both (also the table of the host GPU's own math, which a run uses with gpu.math=native). Packages and phone targets always carry both                                                                                                                                                                                                                                            |
| `cpu`                           | string  | `this-computer` | `RELIFT_CPU`                           | `--cpu`                           | the CPU a desktop build is compiled for: this-computer (the computer that builds), or for a game played on another computer modern-pc (AMD Ryzen 3000 / Intel Core 10th gen or newer), ryzen-3000 (AMD Ryzen 3000 or newer), intel-core-10 (Intel Core 10th gen or newer), steam-deck, any-pc (any 64-bit PC), apple-silicon (Apple silicon Mac), any-arm64; a compiler CPU name such as znver3 also works. The game stops at start, saying why, on a computer whose CPU lacks what it was built for |
| `toolchain.clang`               | string  |                 | `RELIFT_TOOLCHAIN_CLANG`               | `--toolchain.clang`               | the clang driver                                                                                                                                                                                                                                                                                                                                                                                                                                                                                     |
| `toolchain.zig`                 | string  |                 | `RELIFT_TOOLCHAIN_ZIG`                 | `--toolchain.zig`                 | zig, for `zig cc` player builds                                                                                                                                                                                                                                                                                                                                                                                                                                                                      |
| `toolchain.ninja`               | string  |                 | `RELIFT_TOOLCHAIN_NINJA`               | `--toolchain.ninja`               | the ninja build tool                                                                                                                                                                                                                                                                                                                                                                                                                                                                                 |
| `toolchain.appimagetool`        | string  |                 | `RELIFT_TOOLCHAIN_APPIMAGETOOL`        | `--toolchain.appimagetool`        | appimagetool, which packs the Linux release output                                                                                                                                                                                                                                                                                                                                                                                                                                                   |
| `toolchain.android-sdk`         | string  |                 | `RELIFT_TOOLCHAIN_ANDROID_SDK`         | `--toolchain.android-sdk`         | the Android SDK with build-tools and platforms (empty: ANDROID_HOME, then common places)                                                                                                                                                                                                                                                                                                                                                                                                             |
| `toolchain.android-ndk`         | string  |                 | `RELIFT_TOOLCHAIN_ANDROID_NDK`         | `--toolchain.android-ndk`         | the Android NDK (empty: ANDROID_NDK_HOME, then the SDK's newest)                                                                                                                                                                                                                                                                                                                                                                                                                                     |
| `toolchain.codesign-identity`   | string  |                 | `RELIFT_TOOLCHAIN_CODESIGN_IDENTITY`   | `--toolchain.codesign-identity`   | the identity that signs macOS game builds, such as a Developer ID Application certificate name or its SHA-1 (empty: an ad-hoc signature)                                                                                                                                                                                                                                                                                                                                                             |
| `toolchain.codesign-keychain`   | string  |                 | `RELIFT_TOOLCHAIN_CODESIGN_KEYCHAIN`   | `--toolchain.codesign-keychain`   | the keychain that holds the signing identity (empty: the default keychain search list)                                                                                                                                                                                                                                                                                                                                                                                                               |
| `toolchain.llvm-profdata`       | string  |                 | `RELIFT_TOOLCHAIN_LLVM_PROFDATA`       | `--toolchain.llvm-profdata`       | llvm-profdata, which merges raw profiles (empty: beside configured clang, then managed tool, then PATH)                                                                                                                                                                                                                                                                                                                                                                                              |
| `emit.shard-kib`                | integer | `4096`          | `RELIFT_EMIT_SHARD_KIB`                | `--emit.shard-kib`                | the most KiB of C per emitted file; clang needs about 120 bytes of memory per byte of C                                                                                                                                                                                                                                                                                                                                                                                                              |
| `emit.piece-kib`                | integer | `1024`          | `RELIFT_EMIT_PIECE_KIB`                | `--emit.piece-kib`                | the most KiB of C per C function; a larger guest function is split into several                                                                                                                                                                                                                                                                                                                                                                                                                      |
| `emit.cold`                     | boolean | `true`          | `RELIFT_EMIT_COLD`                     | `--emit.cold`                     | also emit a cold copy of every function that dispatch enters at any instruction, so no guest code is missed                                                                                                                                                                                                                                                                                                                                                                                          |
| `emit.cold-piece-kib`           | integer | `4`             | `RELIFT_EMIT_COLD_PIECE_KIB`           | `--emit.cold-piece-kib`           | the most KiB of C per C function of the cold copy                                                                                                                                                                                                                                                                                                                                                                                                                                                    |
| `emit.cold-first`               | boolean | `false`         | `RELIFT_EMIT_COLD_FIRST`               | `--emit.cold-first`               | for tests: run every function from the cold copy, which then calls only itself                                                                                                                                                                                                                                                                                                                                                                                                                       |
| `emit.fpcr-guards`              | boolean | `false`         | `RELIFT_EMIT_FPCR_GUARDS`              | `--emit.fpcr-guards`              | for debugging: keep the FPCR guards of lifted code even when the build proves the FP mode constant (RELIFT_FP_EXACT=1 needs them)                                                                                                                                                                                                                                                                                                                                                                    |
| `emit.fenv-windows`             | boolean | `false`         | `RELIFT_EMIT_FENV_WINDOWS`             | `--emit.fenv-windows`             | for measuring: let a saved and restored FP environment (fegetenv then fesetenv on a stack slot) hide the FPSR flags in between, which holds only under assumptions about code the build cannot see (no reads past an object's bounds, no pointer arguments kept past a call, no reads of unwritten stack memory)                                                                                                                                                                                     |
| `emit.fp-mxcsr-entry`           | boolean | `false`         | `RELIFT_EMIT_FP_MXCSR_ENTRY`           | `--emit.fp-mxcsr-entry`           | on x86-64 hosts: keep the guest's flush-to-zero mode in MXCSR while lifted code runs, set at every entry into lifted code and every FPCR write, with the host's own mode around runtime calls, so FPCR.FZ operations write no MXCSR                                                                                                                                                                                                                                                                  |
| `emit.exec`                     | string  | `lifted`        | `RELIFT_EMIT_EXEC`                     | `--emit.exec`                     | what a Switch build carries to run the program's own A64 code: lifted (C lifted from it), or both (also its native patch table, program_native.c, for an arm64 host that runs the code as it is). native, without the lifted C, is not built yet and stops the build                                                                                                                                                                                                                                 |
| `emit.trampoline`               | boolean | `false`         | `RELIFT_EMIT_TRAMPOLINE`               | `--emit.trampoline`               | make every guest return and indirect branch go through dispatch, so the host stack never mirrors the guest stack (a Linux program that the build proves safe otherwise returns directly)                                                                                                                                                                                                                                                                                                             |
| `emit.line-tables`              | boolean | `true`          | `RELIFT_EMIT_LINE_TABLES`              | `--emit.line-tables`              | give the lifted C of a host build line tables, so a crash names the guest function; false compiles it about 40% faster                                                                                                                                                                                                                                                                                                                                                                               |
| `package.appimage`              | string  | `auto`          | `RELIFT_PACKAGE_APPIMAGE`              | `--package.appimage`              | packaging for eligible release builds: auto makes an AppImage on Linux if appimagetool is available; always requires that tool on Linux. Both allow a signed .app for eligible macOS builds. never skips these desktop packages; Android and iOS packaging is separate                                                                                                                                                                                                                               |
| `package.android-id`            | string  |                 | `RELIFT_PACKAGE_ANDROID_ID`            | `--package.android-id`            | the application id of the Android APK (empty: dev.relift.game.<project folder>)                                                                                                                                                                                                                                                                                                                                                                                                                      |
| `package.android-keystore`      | string  |                 | `RELIFT_PACKAGE_ANDROID_KEYSTORE`      | `--package.android-keystore`      | the keystore that signs the APK, with the key alias relift (empty: a debug key in the cache)                                                                                                                                                                                                                                                                                                                                                                                                         |
| `package.android-keystore-pass` | string  |                 | `RELIFT_PACKAGE_ANDROID_KEYSTORE_PASS` | `--package.android-keystore-pass` | the password of the keystore and its key                                                                                                                                                                                                                                                                                                                                                                                                                                                             |
| `package.notarize`              | boolean | `false`         | `RELIFT_PACKAGE_NOTARIZE`              | `--package.notarize`              | notarize a macOS game build with Apple (needs toolchain.codesign-identity and the notarize-* keys)                                                                                                                                                                                                                                                                                                                                                                                                   |
| `package.notarize-key`          | string  |                 | `RELIFT_PACKAGE_NOTARIZE_KEY`          | `--package.notarize-key`          | the App Store Connect API key file (.p8) that notarization signs in with                                                                                                                                                                                                                                                                                                                                                                                                                             |
| `package.notarize-key-id`       | string  |                 | `RELIFT_PACKAGE_NOTARIZE_KEY_ID`       | `--package.notarize-key-id`       | the key ID of the notarization API key                                                                                                                                                                                                                                                                                                                                                                                                                                                               |
| `package.notarize-issuer`       | string  |                 | `RELIFT_PACKAGE_NOTARIZE_ISSUER`       | `--package.notarize-issuer`       | the issuer ID of the notarization API key                                                                                                                                                                                                                                                                                                                                                                                                                                                            |
| `package.ios-id`                | string  |                 | `RELIFT_PACKAGE_IOS_ID`                | `--package.ios-id`                | the bundle identifier of the iOS app (empty: dev.relift.game.<project folder>)                                                                                                                                                                                                                                                                                                                                                                                                                       |
| `package.ios-identity`          | string  |                 | `RELIFT_PACKAGE_IOS_IDENTITY`          | `--package.ios-identity`          | the keychain identity that signs the iOS app for a device (empty: the first Apple Development identity)                                                                                                                                                                                                                                                                                                                                                                                              |
| `package.ios-data`              | string  | `bundle`        | `RELIFT_PACKAGE_IOS_DATA`              | `--package.ios-data`              | where an iOS app finds the game data: bundle (copied into the app, sealed by its signature) or documents (added later to the app's Documents, for example with relift push)                                                                                                                                                                                                                                                                                                                          |
| `package.ios-profile`           | string  |                 | `RELIFT_PACKAGE_IOS_PROFILE`           | `--package.ios-profile`           | the provisioning profile of the iOS app (empty: one from Xcode's profile folders that covers the bundle identifier)                                                                                                                                                                                                                                                                                                                                                                                  |
| `build.profile`                 | string  |                 | `RELIFT_BUILD_PROFILE`                 | `--build.profile`                 | a profile to compile the lifted code and the runtime with (profile-guided optimization): a merged .profdata, a raw .profraw, or a folder of them, which relift merges; relative to the project folder (empty: none)                                                                                                                                                                                                                                                                                  |
| `build.profile-generate`        | boolean | `false`         | `RELIFT_BUILD_PROFILE_GENERATE`        | `--build.profile-generate`        | make a release build that writes a raw profile on exit for build.profile. Needs the managed llvm-profdata pair with Zig on Linux x64 GNU, or clang with its profile runtime                                                                                                                                                                                                                                                                                                                          |
| `build.hot`                     | string  |                 | `RELIFT_BUILD_HOT`                     | `--build.hot`                     | the hot list: a file of the guest functions that take most of the time (lifted C names or module+0xoffset, one per line, an optional weight after), or a merged .profdata whose heaviest functions are taken (see hot-cover); they are emitted together in hot shards so hot callees inline into hot callers. Relative to the project folder (empty: none)                                                                                                                                           |
| `build.hot-cover`               | number  | `0.95`          | `RELIFT_BUILD_HOT_COVER`               | `--build.hot-cover`               | with a .profdata as build.hot: the share of each module's counted work the hot functions make, heaviest first                                                                                                                                                                                                                                                                                                                                                                                        |
| `build.profile-scope`           | string  | `all`           | `RELIFT_BUILD_PROFILE_SCOPE`           | `--build.profile-scope`           | what a profile build instruments or optimizes with the profile: all (every lifted file and the runtime) or hot (only the hot shards of build.hot and the runtime, so the other objects stay the plain ones)                                                                                                                                                                                                                                                                                          |
<!-- /docgen:output -->

## The game's identity and local state

`relift.toml` can be committed to a repository for one game. For a Switch game `[game]` holds the identity: `guest`, `title_id`, `version` (the title version) and one `[[game.module]]` with `name` and `build_id` for each module. `relift import` writes them, and when the file already has a `[game]` it checks the dump against the keys present there (guest, title id, version, every module's build id) and fails with the differing fields instead of importing.

The keys that belong to one machine are in `relift.local.toml` beside `relift.toml`, a `[game]` table that `relift import` writes and a repository ignores: `dump` (the path of the dump) and `dump_toc` (the hash of its table). Every reader takes `relift.toml` with the keys of every table in `relift.local.toml` laid over it, so a project that holds all of them in `relift.toml` works as before. `game.import_dir` is optional; without it the import directory is `projects/<folder name>/import` under the cache directory, and a value there (relative to the cache directory, or absolute) overrides that.

## Game or application

The `game` key of the `[game]` table says whether the program is a game. It is
`true` or `false`, and without it the guest decides:

| Guest                                               | Default |
|-----------------------------------------------------|---------|
| Switch, Switch 2, GB, GBC, GBA, NDS, N64, SMS/GG    | game    |
| Linux (and any PC guest)                            | not a game, unless its packaging says so |

A PC program does not say what it is, so for the PC guests the default comes
from the program's own packaging metadata where there is some, and is false
where there is none. For the Linux guest that is a desktop entry for the
program whose `Categories` lists `Game`, found beside the program, in the
`share/applications` of its folder's parent or in the sysroot given to
`relift import`; the import writes the result into `relift.toml` as `game` and
prints which file decided. A Windows guest will read the Game Definition File
resource of the executable, and an import from a Steam install the app type of
its manifest, the same way. `game` in `relift.toml` always wins.

What a game gets:

- Android: `android:appCategory="game"` on the application, so Game Mode and
  the Game Dashboard apply. `android:isGame` is not used; its flag is
  deprecated since API level 26 in favor of the category.
- macOS and iOS: the games category and `LSSupportsGameMode`.
- Linux (AppImage): `Categories=Game;` in the desktop entry; an application
  has `Categories=Utility;`.
- Windows: nothing. Microsoft documents no way for an unpackaged program to
  declare itself a game to Game Mode or the Game Bar (the Game Bar's
  "Remember this is a game" is the user's own switch).
- Run time: the pause sheet and its hotkeys take input only in a game
  (`rl_app_is_game`). An application keeps all its input; its settings screen
  is reached from outside, the app's icon menu.

## External SDK archives

A project that lifts a library it may not redistribute declares where the
vendor publishes it, with the hash of the file, and relift fetches it before
lifting. No vendor file enters the repository: only the URL and the hash.

```toml
[[sdk]]
name = "vendor-sdk"
url = "https://example.com/sdk-1.2.3.zip"
sha256 = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
strip = 1
```

`relift build` downloads each archive that the cache lacks, refuses a file
whose SHA-256 differs (nothing from it is unpacked), unpacks it (`.tar`,
`.tar.gz`, `.tgz`, `.tar.xz`, `.tar.zst` with `tar`; `.zip` with `unzip`; any
other file is stored under its own name) and keeps the tree in
`<cache-dir>/sdk/external/<sha256>/`. A later build, on or off the network,
uses that tree. `strip` drops leading path components, as `tar
--strip-components` does. An entry with an absolute path or a `..`, or a link
that points out of the folder, fails the unpack. `url` may be `file://` for a
mirror on disk. The build prints each tree's folder (`sdk <name>: <path>`).

## Defaults for relift's settings

A game repo sets its own defaults for relift's run-time settings in a `[defaults]` table of `relift.toml`. The player's choice (the settings file, a flag, or the environment) still wins, and resetting a setting returns it to the game's default. The build checks each key and value against the guest's settings, and `--relift-info` lists the game's defaults. A game setting takes its default from its own `default` field. Port bindings (`bind.*`) take their defaults from the game's port declarations, but runtime bindings such as [`input.menu`](input.md#opening-the-menu) accept a binding list in `[defaults]`.

```toml
[defaults]
input.mouse.mode = "stick"
```

A `[places]` table shows some of relift's own settings on the game's pages instead of relift's: each key a relift setting, with the game's `page`, a `section` heading and an `order` there, and optionally the game's own `label` and `description` for the row (its words for the setting in the game's look), and for a setting with choices `choice_labels`, the game's word for each choice in order (`""` keeps relift's). The build checks each key.

```toml
[places."video.frame_pacing"]
page = "Debug"
section = "Developer"
order = 410
```

## ScreenFX

In a game built with the optional ScreenFX component, use **Picture → ScreenFX preset**
to change the game picture without affecting menus or counters. **Off** leaves
the picture unchanged and disables the **Strength** control.

For runtime flags or `settings.json`, `picture.screen_shader` accepts an empty
string for Off, a bundled preset such as `relift:scanlines`, or a custom
shader or preset path (absolute or relative to the `screen-shaders` data folder).
`picture.screen_shader_strength` blends the effect with the original picture.
The range is <!-- docgen:const file=runtime/core/settings.c name=SCREENFX_STRENGTH_MIN -->`0`<!-- /docgen:const --> to
<!-- docgen:const file=runtime/core/settings.c name=SCREENFX_STRENGTH_MAX -->`100`<!-- /docgen:const --> percent in
steps of <!-- docgen:const file=runtime/core/settings.c name=SCREENFX_STRENGTH_STEP -->`5`<!-- /docgen:const -->, with a default of
<!-- docgen:const file=runtime/core/settings.c name=SCREENFX_STRENGTH_DEFAULT -->`100`<!-- /docgen:const --> percent.

## Switch application memory

Set `application-memory-mib` in `[game]` to replace the base application pool
with a positive integer number of MiB. Without it the base is 3,285 MiB on
Switch and 9,809 MiB on Switch 2.

A bundled mod can add a fixed number of MiB or select an amount at startup
from one of its own numeric settings. A disabled mod adds nothing. For example:

```toml
[[mods.bundled]]
name = "draw_distance"
source = "mods/draw_distance.c"
extra-memory-mib = { setting = "distance", values = { "1" = 0, "4" = 192, "8" = 320 } }

[settings.distance]
mod = "draw_distance"
type = "float"
min = 1
max = 8
default = 1
step = 0.25
```

The keys in `values` are inclusive upper bounds, compared numerically. Here
1 adds nothing, 1.25 through 4 add 192 MiB, and 4.25 through 8 add 320 MiB.
The bounds must be distinct, finite, within the setting's range and include
its maximum. Amounts are whole MiB from 0 through 4294967295. Both the mod
and its setting must apply at start. Use a `float` or `int` setting (integer
limits must fit within ±2⁵³). The loader adds each enabled mod's selected
amount to the base pool once, before the program starts.

For `[mods]` and mod settings, see the [mods reference](mods.md).
