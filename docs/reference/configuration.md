# Configuration

relift reads its own settings from `relift.toml` in the working directory (or
the file given with `-c`), then `RELIFT_*` environment variables, then flags.
The project folder has one `relift.toml` for both: the keys below go at the top
level and in the `[toolchain]`, `[emit]` and `[package]` tables, and the
project's own data goes in the tables `[game]`, `[hints]`, `[settings.<key>]`,
`[input]`, `[mods]`, `[n64]` and `[nds]`, which `relift import` and `relift run` write and
which this page does not list, apart from `[[mods.bundled]]` ([Bundled code
mods](#bundled-code-mods)). The settings loader skips those tables, so a
mistyped setting is still an error. A project folder from an earlier relift has
a `game.toml`; relift stops and says to move its tables into `relift.toml`.
`relift.example.toml` lists every key. The table below is generated from the
settings struct (`relift/src/settings.rs`) by docgen; CI fails when it is
stale. The built program's own run-time settings and environment
switches are in [the C runtime](../../runtime/README.md).

<!-- docgen:configulator crate=relift type=settings::Settings env=RELIFT_ -->
| Key                             | Type    | Default  | Environment                            | Flag                              | Description                                                                                                                                                                                                                                                                                                      |
|---------------------------------|---------|----------|----------------------------------------|-----------------------------------|------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------|
| `cache-dir`                     | string  |          | `RELIFT_CACHE_DIR`                     | `--cache-dir`                     | where lifted, emitted and built artifacts are cached (empty: the user cache dir)                                                                                                                                                                                                                                 |
| `jobs`                          | integer | `0`      | `RELIFT_JOBS`                          | `-j`, `--jobs`                    | worker threads for every parallel stage of a build: analysis, emit and compile (0: one per CPU)                                                                                                                                                                                                                  |
| `runtime-dir`                   | string  |          | `RELIFT_RUNTIME_DIR`                   | `--runtime-dir`                   | the C runtime sources to build against (empty: the ones beside this relift's source)                                                                                                                                                                                                                             |
| `color`                         | string  | `auto`   | `RELIFT_COLOR`                         | `--color`                         | color in output: auto (a terminal that shows it, and NO_COLOR unset), always or never                                                                                                                                                                                                                            |
| `shader-math`                   | string  | `exact`  | `RELIFT_SHADER_MATH`                   | `--shader-math`                   | the GPU float math of the shader tables a build makes for this machine: exact (the console's results), or native or both (also the table of the host GPU's own math, which a run uses with gpu.math=native). Packages and phone targets always carry both                                                        |
| `toolchain.clang`               | string  |          | `RELIFT_TOOLCHAIN_CLANG`               | `--toolchain.clang`               | the clang driver                                                                                                                                                                                                                                                                                                 |
| `toolchain.zig`                 | string  |          | `RELIFT_TOOLCHAIN_ZIG`                 | `--toolchain.zig`                 | zig, for `zig cc` player builds                                                                                                                                                                                                                                                                                  |
| `toolchain.ninja`               | string  |          | `RELIFT_TOOLCHAIN_NINJA`               | `--toolchain.ninja`               | the ninja build tool                                                                                                                                                                                                                                                                                             |
| `toolchain.appimagetool`        | string  |          | `RELIFT_TOOLCHAIN_APPIMAGETOOL`        | `--toolchain.appimagetool`        | appimagetool, which packs the Linux release output                                                                                                                                                                                                                                                               |
| `toolchain.android-sdk`         | string  |          | `RELIFT_TOOLCHAIN_ANDROID_SDK`         | `--toolchain.android-sdk`         | the Android SDK with build-tools and platforms (empty: ANDROID_HOME, then common places)                                                                                                                                                                                                                         |
| `toolchain.android-ndk`         | string  |          | `RELIFT_TOOLCHAIN_ANDROID_NDK`         | `--toolchain.android-ndk`         | the Android NDK (empty: ANDROID_NDK_HOME, then the SDK's newest)                                                                                                                                                                                                                                                 |
| `toolchain.codesign-identity`   | string  |          | `RELIFT_TOOLCHAIN_CODESIGN_IDENTITY`   | `--toolchain.codesign-identity`   | the identity that signs macOS game builds, such as a Developer ID Application certificate name or its SHA-1 (empty: an ad-hoc signature)                                                                                                                                                                         |
| `toolchain.codesign-keychain`   | string  |          | `RELIFT_TOOLCHAIN_CODESIGN_KEYCHAIN`   | `--toolchain.codesign-keychain`   | the keychain that holds the signing identity (empty: the default keychain search list)                                                                                                                                                                                                                           |
| `emit.shard-kib`                | integer | `4096`   | `RELIFT_EMIT_SHARD_KIB`                | `--emit.shard-kib`                | the most KiB of C per emitted file; clang needs about 120 bytes of memory per byte of C                                                                                                                                                                                                                          |
| `emit.piece-kib`                | integer | `1024`   | `RELIFT_EMIT_PIECE_KIB`                | `--emit.piece-kib`                | the most KiB of C per C function; a larger guest function is split into several                                                                                                                                                                                                                                  |
| `emit.cold`                     | boolean | `true`   | `RELIFT_EMIT_COLD`                     | `--emit.cold`                     | also emit a cold copy of every function that dispatch enters at any instruction, so no guest code is missed                                                                                                                                                                                                      |
| `emit.cold-piece-kib`           | integer | `4`      | `RELIFT_EMIT_COLD_PIECE_KIB`           | `--emit.cold-piece-kib`           | the most KiB of C per C function of the cold copy                                                                                                                                                                                                                                                                |
| `emit.cold-first`               | boolean | `false`  | `RELIFT_EMIT_COLD_FIRST`               | `--emit.cold-first`               | for tests: run every function from the cold copy, which then calls only itself                                                                                                                                                                                                                                   |
| `emit.fpcr-guards`              | boolean | `false`  | `RELIFT_EMIT_FPCR_GUARDS`              | `--emit.fpcr-guards`              | for debugging: keep the FPCR guards of lifted code even when the build proves the FP mode constant (RELIFT_FP_EXACT=1 needs them)                                                                                                                                                                                |
| `emit.fenv-windows`             | boolean | `false`  | `RELIFT_EMIT_FENV_WINDOWS`             | `--emit.fenv-windows`             | for measuring: let a saved and restored FP environment (fegetenv then fesetenv on a stack slot) hide the FPSR flags in between, which holds only under assumptions about code the build cannot see (no reads past an object's bounds, no pointer arguments kept past a call, no reads of unwritten stack memory) |
| `emit.fp-mxcsr-entry`           | boolean | `false`  | `RELIFT_EMIT_FP_MXCSR_ENTRY`           | `--emit.fp-mxcsr-entry`           | on x86-64 hosts: keep the guest's flush-to-zero mode in MXCSR while lifted code runs, set at every entry into lifted code and every FPCR write, with the host's own mode around runtime calls, so FPCR.FZ operations write no MXCSR                                                                              |
| `emit.trampoline`               | boolean | `false`  | `RELIFT_EMIT_TRAMPOLINE`               | `--emit.trampoline`               | make every guest return and indirect branch go through dispatch, so the host stack never mirrors the guest stack (a Linux program that the build proves safe otherwise returns directly)                                                                                                                         |
| `emit.line-tables`              | boolean | `true`   | `RELIFT_EMIT_LINE_TABLES`              | `--emit.line-tables`              | give the lifted C of a host build line tables, so a crash names the guest function; false compiles it about 40% faster                                                                                                                                                                                           |
| `package.appimage`              | string  | `auto`   | `RELIFT_PACKAGE_APPIMAGE`              | `--package.appimage`              | the desktop release output: an AppImage on Linux, a signed .app on macOS. auto (an AppImage when appimagetool is found), always (a Linux build without appimagetool fails) or never (no desktop package; the Android APK is always built)                                                                        |
| `package.android-id`            | string  |          | `RELIFT_PACKAGE_ANDROID_ID`            | `--package.android-id`            | the application id of the Android APK (empty: dev.relift.game.<project folder>)                                                                                                                                                                                                                                  |
| `package.android-keystore`      | string  |          | `RELIFT_PACKAGE_ANDROID_KEYSTORE`      | `--package.android-keystore`      | the keystore that signs the APK, with the key alias relift (empty: a debug key in the cache)                                                                                                                                                                                                                     |
| `package.android-keystore-pass` | string  |          | `RELIFT_PACKAGE_ANDROID_KEYSTORE_PASS` | `--package.android-keystore-pass` | the password of the keystore and its key                                                                                                                                                                                                                                                                         |
| `package.notarize`              | boolean | `false`  | `RELIFT_PACKAGE_NOTARIZE`              | `--package.notarize`              | notarize a macOS game build with Apple (needs toolchain.codesign-identity and the notarize-* keys)                                                                                                                                                                                                               |
| `package.notarize-key`          | string  |          | `RELIFT_PACKAGE_NOTARIZE_KEY`          | `--package.notarize-key`          | the App Store Connect API key file (.p8) that notarization signs in with                                                                                                                                                                                                                                         |
| `package.notarize-key-id`       | string  |          | `RELIFT_PACKAGE_NOTARIZE_KEY_ID`       | `--package.notarize-key-id`       | the key ID of the notarization API key                                                                                                                                                                                                                                                                           |
| `package.notarize-issuer`       | string  |          | `RELIFT_PACKAGE_NOTARIZE_ISSUER`       | `--package.notarize-issuer`       | the issuer ID of the notarization API key                                                                                                                                                                                                                                                                        |
| `package.ios-id`                | string  |          | `RELIFT_PACKAGE_IOS_ID`                | `--package.ios-id`                | the bundle identifier of the iOS app (empty: dev.relift.game.<project folder>)                                                                                                                                                                                                                                   |
| `package.ios-identity`          | string  |          | `RELIFT_PACKAGE_IOS_IDENTITY`          | `--package.ios-identity`          | the keychain identity that signs the iOS app for a device (empty: the first Apple Development identity)                                                                                                                                                                                                          |
| `package.ios-data`              | string  | `bundle` | `RELIFT_PACKAGE_IOS_DATA`              | `--package.ios-data`              | where an iOS app finds the game data: bundle (copied into the app, sealed by its signature) or documents (added later to the app's Documents, for example with relift push)                                                                                                                                      |
| `package.ios-profile`           | string  |          | `RELIFT_PACKAGE_IOS_PROFILE`           | `--package.ios-profile`           | the provisioning profile of the iOS app (empty: one from Xcode's profile folders that covers the bundle identifier)                                                                                                                                                                                              |
<!-- /docgen:configulator -->

## The game's identity and local state

`relift.toml` can be committed to a repository for one game. For a Switch game `[game]` holds the identity: `guest`, `title_id`, `version` (the title version) and one `[[game.module]]` with `name` and `build_id` for each module. `relift import` writes them, and when the file already has a `[game]` it checks the dump against the keys present there (guest, title id, version, every module's build id) and fails with the differing fields instead of importing.

The keys that belong to one machine are in `relift.local.toml` beside `relift.toml`, a `[game]` table that `relift import` writes and a repository ignores: `dump` (the path of the dump) and `dump_toc` (the hash of its table). Every reader takes the `[game]` keys of `relift.toml` with those of `relift.local.toml` laid over them, so a project that holds all of them in `relift.toml` works as before. `game.import_dir` is optional; without it the import directory is `projects/<folder name>/import` under the cache directory, and a value there (relative to the cache directory, or absolute) overrides that.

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

## Defaults for relift's settings

A game repo sets its own default for any of relift's run-time settings in a `[defaults]` table of `relift.toml`; the player's choice (the settings file, a flag, the environment) still wins, and resetting a setting returns it to the game's default. The build checks each key and value against the guest's settings (a game setting takes its default from its own `default`, and key bindings from the game's ports), and `--relift-info` lists the game's default.

```toml
[defaults]
input.mouse.mode = "stick"
```

## Bundled code mods

`[[mods.bundled]]` tables in a project's `relift.toml` declare code mods that are built into the program and switched at start, or with `apply = "live"` also while the game runs. Each is a bool game setting `mod.<name>`, off unless `default = true`. A mod has a `patch`, a `source` or both.

| Key | Meaning |
|-----|---------|
| `name` | Lowercase letters, digits and `_`; the setting is `mod.<name>`. |
| `label`, `description` | What a launcher shows. |
| `default` | Whether the mod is on when the player has not chosen. |
| `patch` | A mod directory (Atmosphere or Ryujinx layout), an `.ips` named for the module's build id, or a `.pchtxt`; relative to the project. |
| `source` | One C file of hooks (`relift/mod.h`, below); relative to the project. |
| `exclusive` | Mods never on together with this one. |
| `after` | Mods declared earlier that this one applies after when both are on. |
| `apply` | `"start"` (the default): the mod is chosen at start. `"live"`: the player also switches it while the game runs (a settings screen, a launcher, an input script `set` step); the switch happens at the next frame boundary (the guest's present), where every function it touches is pointed at the variant for the new set of mods (a call already running finishes in the one it entered), its bytes are written or the game's own bytes put back, and its pad filters start or stop. A mod turned on beside one it is `exclusive` with stays off, with a warning. |

Every function a mod patches, or holds one of its hooks, is lifted once for each mix of the mods that touch it, and the program picks the variant at start. Two mods may touch one function only when they are `exclusive` or ordered with `after`; at most four may touch one function.

### Hooks

A hook is a few lines of C that lifted code runs before a guest instruction. The source includes `<relift/mod.h>` and holds any number of hooks:

```c
#include <relift/mod.h>

RL_GUEST_STRUCT(res, RL_FIELD(0xe5c, float, scale) RL_FIELD(0xe2c, uint32_t, apply));

RL_HOOK(main, 0x31d3efc, RL_REG(x20, struct res *, r), RL_REG(w8, uint32_t, flags)) {
    if (r->scale != 1.0f)
        flags |= 8;
}

RL_HOOK_ENTRY(main, 0xafe140, RL_FARG(0, float, dt)) {
    dt *= (float)relift_setting_float("text_speed");
}

RL_HOOK_RETURN(main, 0x623f10, RL_RET(float, speed)) {
    speed *= 2;
}
```

- `RL_HOOK(module, offset, bindings...)` runs before the instruction at `offset` in `module`; `RL_HOOK_ENTRY` before the first instruction of the function whose entry is at `offset`; `RL_HOOK_RETURN` before each of that function's returns (`ret`; a tail call out of the function is not a return). `module` is the name of a module of the game (`main`, `subsdk0`); `offset` counts from the module's start, in hex (`0x...`) or decimal.
- Bindings name registers as typed variables. The body reads and writes them, and each one the body changed goes back to its register when the body ends, by `return` too. On A64: `RL_REG(r, type, name)` for `x0`-`x30`, `sp`, `w0`-`w30` (written back zero-extended), `s0`-`s31` and `d0`-`d31` (the low bytes of the vector register; the rest is kept); a `float` on a `w` register or a `double` on an `x` register holds the register's bits (a game that moves a float through a general register, `mov w9, #0x3f800000`, gives `1.0f`), and a `float` on an `x` register or a `double` on a `w` register does not compile; `RL_ARG(i, type, name)` for the i-th integer or pointer argument (`x0`-`x7`) and `RL_FARG(i, type, name)` for the i-th floating-point argument (`v0`-`v7`), in `RL_HOOK_ENTRY` only; `RL_RET(type, name)` for the result (`x0`, or `v0` for `float` and `double`), in `RL_HOOK_RETURN` only.
- A binding of pointer type points at guest memory, at the register's guest address. `RL_GUEST_STRUCT(name, RL_FIELD(offset, type, field) ...)` (no commas between fields) declares `struct name` by the offsets of the fields a hook uses, so `r->scale` reads the float at offset 0xe5c. Fields are `const`: write one with `RL_SET(r->scale, 1.0f)`, which stores as lifted code does and sets the write marks the runtime's caches watch (a plain store through a pointer would miss them).
- In `RL_HOOK_ENTRY`, `rl_return()` returns to the caller at once, the function not run; `rl_return_u64(v)`, `rl_return_f32(v)` and `rl_return_f64(v)` also set the result.
- Plain forms: `X[n]` and `SP` (lvalues), `W(n)`, `S(n)`, `D(n)`, `rl_set_s(n, v)`, `rl_set_d(n, v)`, and the vector lanes `S_LANE(n, k)` and `rl_set_s_lane(n, k, v)`; the condition flags `FLAG(n)` (0 or 1) and `rl_set_flag(n, v)`, with `n` one of the CPU's flags (A64: `N`, `Z`, `C`, `V`), so a hook before a conditional branch, select or compare chain changes its outcome without changing the compared registers (`rl_set_flag(Z, 1)` before a `b.ne` makes it fall through); guest loads `rl_u8`, `rl_u16`, `rl_u32`, `rl_u64`, `rl_f32`, `rl_f64` (address) and stores `rl_put_u8` ... `rl_put_f64` (address, value), with write marks; `rl_ptr(addr)` and `rl_guest_addr(ptr)`; `rl_str(addr, buf, n)` copies a guest C string and `rl_streq(addr, "text")` compares one. These and the plain register forms also work in a plain function of the mod file that a hook calls (they reach the running hook's context through a thread-local); `rl_return` and `rl_stack_alloc` work only in a hook body.
- `RL_ADDR(module, offset)` is the guest address of `offset` in `module`, for static data a hook reads or compares with (a vtable, a singleton's slot in `.data` or `.bss`): `rl_u64(rl_u64(RL_ADDR(main, 0x4c86bc0)))`, `if (rl_u64(view) != RL_ADDR(main, 0x4bf8a88)) return;`. The build gives each module's load address, so a hook holds no absolute address that would move when the modules are laid out again. It is a constant expression; `offset` is a number literal, and the build checks the module and that the offset lies in it (bss included), anywhere in the file.
- `rl_frame_seconds()` is the time the last frame the guest presented took, in seconds, as the player sees it (between the last two presents, on the guest's clock: the fixed-step clock of a test run, else the host's monotonic one); before the second frame it is one period of `video.frame_cap` (1/60 by default). `rl_frame_count()` counts the presented frames and `rl_time_seconds()` reads the guest's clock in seconds. A frame-rate mod scales the game's per-frame steps by `rl_frame_seconds() * 60` and is played with `video.frame_cap` above 60 ([run-time settings](../../runtime/README.md#settings)). All three are lock-free.
- `rl_pad(player)` is the pad of `player` (0 is player 1) as the player holds it now, the state the game's input layer made last (key bindings and input scripts applied, before the mods' pad filters): `connected`, `buttons` (`RL_PAD_A`, `RL_PAD_B`, `RL_PAD_X`, `RL_PAD_Y`, `RL_PAD_L`, `RL_PAD_R`, `RL_PAD_ZL`, `RL_PAD_ZR`, `RL_PAD_PLUS`, `RL_PAD_MINUS`, `RL_PAD_UP`, `RL_PAD_DOWN`, `RL_PAD_LEFT`, `RL_PAD_RIGHT`, `RL_PAD_LSTICK`, `RL_PAD_RSTICK`) and the sticks `lx`, `ly`, `rx`, `ry` from -1 to 1, right and up positive (`relift/pad.h`). Before the game opens its input, every pad reads not connected. Lock-free.
- `rl_call(fn, args...)` calls the guest function at guest address `fn` (`RL_ADDR(main, 0x1234)`, or a pointer the game holds) with up to eight integer or guest address arguments in `x0`-`x7`, through dispatch as the game's own `blr` would (a lifted, overridden or mod-switched function alike), and returns its `x0`; `rl_call_f32` and `rl_call_f64` return its `s0` or `d0`. Every register is as it was afterwards, so the hooked code goes on unchanged and the body's bindings keep their values. The callee runs on the guest stack below the hooked code's stack pointer; `rl_stack_alloc(n)` reserves `n` bytes there first (16-byte aligned, until the body ends) and returns their guest address, for a callee that takes a pointer to a buffer. Rules: the callee runs any guest code it likes, so do not call a function that reaches the same hook again, nor one that takes a lock the hooked code holds; the callee must return, and an exception thrown out of it or a thread exit in it ends the process with a message naming `fn`. `rl_call` works in every kind of hook.
- `relift_guest_memory(n)` returns the guest address of `n` zeroed bytes of guest memory that live until the program ends (0 when the guest layer has none), for data the game reads after the hook returns, such as the strings of an event the mod requests; take it once and keep it. `relift_log(fmt, ...)` logs a printf-style line under the tag `mod`, as the runtime's own lines, for a mod's trace and debug output; log every frame only while one of the mod's settings asks for it.
- `relift/hud.h` places a game's 2D HUD for a picture of another shape than the one it was made for (a widescreen mod's other half). The mod tells the planner about the game's UI engine from three hooks: where a pane's final transform is made (`rl_hud_parent(parent)`, then `rl_hud_placed(&pane, &move)` with the translation, size and anchor the game stored; it adds `move.dx` and `move.dy` to the translation, and scales a menu root's transform by `move.fit` on a narrower picture), where a pane's drawn size is read (`rl_hud_size(pane, &w, &h)`), and where the engine skips panes whose transform is clean (mark them dirty while `rl_hud_force()` is nonzero). `rl_hud_setup` takes three callbacks: `classify` (which root layouts are the HUD's, which cover the whole picture, and rules by pane name for what the shape rules get wrong), `alive` (a noted pane is still its layout's) and `name` (for logs). Each frame the mod calls `rl_hud_set_shape` with the picture's ratio and the player's choices (edges or the middle, the widest ratio the sides follow, the ratio under which the HUD is drawn smaller) and `rl_hud_tick`, which plans once per presented frame: a pane spanning the canvas is drawn the screen's width, a pane at a side or corner, or the panes on one side of their parent together, move to that side, a container across the middle is looked into, and up and down the same when the HUD is drawn smaller. `rl_hud_scale` gives the canvas projection's factors. The player can place groups of the HUD: `classify` names the panes that head each placement group (`place`, 1 to `RL_HUD_PLACES`; a layout flagged `RL_HUD_IS_PLACED` is not the HUD's but its group panes are placed with it), and `rl_hud_set_place(group, x, y, scale)` moves a group by shares of the picture's width and height and sizes it about its middle, kept on the picture; `rl_hud_placed` returns `move.place_scale`, `place_x` and `place_y` for a group's head, and the mod scales its transform and adds the move. `rl_hud_set_place_box(group, x0, x1, y0, y1)` gives a group's rectangle where its panes' sizes do not show it (a map drawn into a capture); it moves out with the side it sits on. `RELIFT_HUD_LOG=<n>` logs each root layout and the first n changes of the plan after each change of shape.
- `relift_setting_bool`, `_int`, `_float` and `_enum` read the game's `[settings.<key>]` as in an override, or one of relift's own run-time settings (`relift_setting_int("video.frame_cap")`), and the build checks each key and type either way. `relift_setting_is(key, "choice")` tests an enum against a choice by its name (`relift_setting_is("input.mouse.mode", "stick")`); the build checks that the enum has the choice. Each call site looks its setting up once and then reads one word (`rl_setting_cell`), so a hook that runs every frame pays nothing. A game setting with `apply = "live"` changes while the game runs, at frame boundaries, so a hook sees one value for a whole frame.
- A mod's own rows on the settings screen are game settings that name the mod: `mod = "<name>"` in the `[settings.<key>]` table (a `[[mods.bundled]]` name; the build refuses another) shows the row only while that mod is on, and `section = "<heading>"` puts it under a heading on its `page`, the section's rows together in `order`. A `[[mods.bundled]]` entry takes the same `page`, `section`, `order`, `help` and `mod` for its own on/off switch, so one mod's switch can sit under another's (a tool shown only while the debug tools are on). Their values are the game's, kept with its other settings, and the mod reads them live as above; relift's own settings list does not grow.
- `type = "action"` makes a button row (`button = "Mark"` is the word on it; an action has no `default`). Each press counts, nothing is saved, and `relift_setting_pressed("mark")` in a hook is true once for each press since that call site last looked. An input script or `--relift-set mark=press` presses it too.
- `RL_PAD_FILTER(name) { ... }` declares a pad filter: a function of `player` (0 is player 1) and `pad` (`rl_pad_state *`) that runs on each pad state the guest layer makes, while the mod is on, before the game sees it. Clearing a bit of `pad->buttons` keeps that button from the game; setting `pad->lx` and `pad->ly` to 0 keeps the left stick from it; setting a bit presses a button. `rl_pad(0)` still reads what the player holds, so the mod uses the buttons it took. A filter runs on the input thread, not in lifted code: no guest memory, registers or `rl_call`; share state with the hooks through atomics.
- A hook runs inside lifted code on the guest thread: it must not block or call into the runtime beyond `relift/mod.h`.

The build finds hooks by scanning the source for `RL_HOOK(`, `RL_HOOK_ENTRY(` and `RL_HOOK_RETURN(` outside comments, strings and preprocessor lines, one hook per macro, and adds the bindings at the start of each body (on the same line, so compiler messages name the file's own lines). It refuses, naming the mod and `file:line`: a malformed hook, binding or `RL_ADDR`, an `RL_ADDR` of a module the game does not have or past a module's end, two hooks of one kind at one offset, `rl_return` outside `RL_HOOK_ENTRY`, a module the game does not have, an offset that is not an instruction of a function the analysis found (`RL_HOOK`) or not a function entry (`RL_HOOK_ENTRY`, `RL_HOOK_RETURN`), a return hook on a function with no return, and an undeclared or mistyped setting. It also refuses a mod whose patch files all name build ids no module of the game has, naming the ids it was made for and the dump's: a mod for another version of the game would otherwise build and do nothing.

### Checking mods without the game

A game repository holds no game data, so its checks split in two:

- `relift mods check` needs only the repository and relift. It parses `relift.toml` and every bundled mod, compiles each mod's C against relift's mod headers for the game's CPU with every warning an error, checks every `relift_setting_*` read against the declared settings (and that every declared setting is read by a mod or an override), that hooks and `RL_ADDR` name pinned modules and patches name pinned build ids, and that `mods.lock` lists exactly the mods' sites for the pinned build ids. It runs on hosted CI.
- `relift mods verify --game <dump>` needs the player's own dump. It imports it (refused when it is not the pinned game), checks each site's fingerprint in `mods.lock` against the dump, then builds, which checks that each hook lands on an instruction of a function the analysis found. `--no-build` stops after the fingerprints; `--update` writes them instead of checking them, after a mod adds, moves or removes a site.

`mods.lock`, committed beside `relift.toml`, holds one fingerprint per hook and per patched range: the SHA-256 of the module's bytes from 16 bytes before the site to 16 after it, clipped to the module. It never holds the bytes, and a window of nine instructions or more cannot be recovered from its hash. A fingerprint that differs means the code the mod was written against changed, as when the game repository moves to another version of the game.

```toml
version = 1

[modules]
main = "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348000000000000000000000000"

[[site]]
mod = "text_speed"
kind = "hook"          # hook, entry, return or patch
at = "main+0xafe1bc"   # a patch: main+0x10..0x14
sha256 = "..."
```
