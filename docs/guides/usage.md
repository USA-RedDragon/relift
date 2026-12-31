# Using relift

The commands of `relift`, for every source platform. Start with the
[executable walkthrough](../start/02-first-program.md), which provides its
own C source, import and build commands, and expected output. Library
inputs have their own build and linking requirements; a program's support
does not establish support for its libraries or dependencies.
The [library walkthrough](../start/03-first-library.md) demonstrates an
arm64 Linux input linked by Linux x86-64 C applications and states its
current limits.

For console inputs, [Recompile a game](workflow.md) describes that separate
workflow. The per-guest details (import layouts and built-program flags) are in
[Switch](../../guests/switch/README.md), [Game Boy](../../guests/gb/README.md) and
[Game Boy Advance](../../guests/gba/README.md); packaging for each host is in
[Package a game for each host](packaging.md).

## Projects and the cache

Run `relift` in an empty project folder. Each project holds one `relift.toml`.
Executable projects use the cache directory (`cache-dir`,
[Settings](../reference/configuration.md)). Library projects instead write
their products under the project-local `build/library/<namespace>`.

The executable cache is relocatable: copy or hard-link it to another path, or move the
project, and the next build reuses every lifted file and object (Ninja runs
nothing). Build commands name files by paths relative to the build
directory, the runtime sources are copied into the cache, and debug info
records `.` as its compilation directory, so the program is byte-identical.
What stays absolute: a cartridge ROM's path and SDL3 library search paths
outside the cache. Battery-save locations depend on the guest and host:
Game Boy and Game Boy Advance can save beside the ROM, while the Master
System family accepts an explicit save path or uses the runtime's save path
selection (`save.dir`, the app's save directory, or the legacy path beside
the ROM). See the guest pages for overrides and packaged builds. relift
writes each cache file as a new file renamed over the old one, so hard-linked copies stay
independent; Ninja rewrites `.ninja_log` and `.ninja_deps` in place, so a
hard-linked cache must copy those two.

## Commands

| Command | Does |
|---|---|
| `relift import <input>` | Makes a project from a supported executable or library, including a Linux executable as in the first walkthrough. Console guests also accept their documented decrypted dumps and cartridge formats. Support depends on the source platform and input format. |
| `relift build` | Builds the project's product. A Linux executable project produces a native executable; supported console guests can make host packages as described in [Packaging](packaging.md). A library project makes static and shared libraries by default, with `--crate-type` selecting one product. Target support and development-build behavior depend on the guest and product. |
| `relift run` | Builds and runs a supported executable project. Library projects are linked by a host application instead and reject `run`. |
| `relift push --target <t>` | Copies the project's game data (romfs, DLC) onto a phone for the app `relift build --target` made and checks every file against the app's data manifest |
| `relift report <file>` | Explains a stop report and adds the missed target as a root for the next build |
| `relift info [binary]` | Prints a built program's self-description without running it |
| `relift coverage` | Switch projects: what discovery could not resolve |
| `relift diff <function>` | Switch projects: one lifted function against the reference interpreter in a live run |

`relift check` and `relift where` are parsed but not implemented yet; they
stop with "not implemented yet" and say which command to use instead.

## Optimization of lifted code

A release build compiles lifted C at <!-- docgen:const crate=relift-build name=RELEASE_LIFTED_OPT -->`-O2`<!-- /docgen:const -->:

<!-- docgen:doc crate=relift-build name=RELEASE_LIFTED_OPT -->
The optimization of lifted C in a release build: `relift build` for this
host or for any `--target`, and the packages made from it (AppImage,
macOS app, APK, iOS app, Windows program). A release build is made
rarely and kept, so it pays for the smaller, faster code: a Nintendo DS
game's 650 lifted files hold 469 MB of x86-64 code at -O2 against 898 MB
at -O0, and run 3000 frames in 21.2 s against 27.4 s, for 4660 CPU
seconds of compiling against 1040 at -O0 and 4150 at -O1. A dev build
(`relift run`, `relift build --dev`) compiles lifted C at its guest's
own choice, the `LIFTED_OPT` of each guest crate, which favors compile
time.
<!-- /docgen:doc -->

The dev build of each guest:

**Game Boy**: <!-- docgen:const crate=relift-gb name=LIFTED_OPT -->`-Os`<!-- /docgen:const -->.

<!-- docgen:doc crate=relift-gb name=LIFTED_OPT -->
Optimize each compiled bank for size: in exact mode the device library
still does the work at each access and boundary.
<!-- /docgen:doc -->

**Game Boy Advance**: <!-- docgen:const crate=relift-gba name=LIFTED_OPT -->`-O0`<!-- /docgen:const -->.

<!-- docgen:doc crate=relift-gba name=LIFTED_OPT -->
The optimization of lifted code in a dev build (`relift run`); a release
build uses `RELEASE_LIFTED_OPT`. Every access is a bus
call, so the lifted bodies are a small part of a run, and -O0 compiles
fastest.
<!-- /docgen:doc -->

**Nintendo DS**: <!-- docgen:const crate=relift-nds name=LIFTED_OPT -->`-O0`<!-- /docgen:const -->.

<!-- docgen:doc crate=relift-nds name=LIFTED_OPT -->
The optimization of lifted code in a dev build (`relift run`), as on the
GBA: every access is a bus call, and -O0 compiles fastest. A release
build uses `RELEASE_LIFTED_OPT`.
<!-- /docgen:doc -->

**Master System**: <!-- docgen:const crate=relift-sms name=LIFTED_OPT -->`-O0`<!-- /docgen:const -->.

<!-- docgen:doc crate=relift-sms name=LIFTED_OPT -->
The optimization of lifted code in a dev build (`relift run`), as on the
GBA: -O0 compiles fastest. A release build uses
`RELEASE_LIFTED_OPT`.
<!-- /docgen:doc -->

**Nintendo 64**: <!-- docgen:const crate=relift-n64 name=LIFTED_OPT -->`-O1`<!-- /docgen:const -->.

<!-- docgen:doc crate=relift-n64 name=LIFTED_OPT -->
The optimization of lifted CPU code in a dev build (`relift run`): -O1
runs a frame about twice as fast as -O0 and within a few percent of -O2,
which builds the most. A release build uses
`RELEASE_LIFTED_OPT`.
<!-- /docgen:doc -->

Lifted RSP code of a Nintendo 64 program is always built at
<!-- docgen:const crate=relift-n64 name=RSP_OPT -->`-O2`<!-- /docgen:const -->. A Switch program's lifted code is
built at -O2 in both builds, and its cold copy at -Os.

## Adding packed PlayStation 5 graphics shaders

<!-- docgen:doc crate=relift-orbis-stage name=PACKED_SHADERS -->
For a decrypted PS5 project on Linux x86-64, set `RELIFT_ORBIS_WHOLE=1`
and run `relift build --dev --emit.exec native`. To include packed AGC v24
graphics records stored outside the image, also set `RELIFT_ORBIS_PACKED_SHADERS`
to a flat directory of regular files. Use a dedicated, nonempty directory
without symlinks. Each file must contain at least one complete record.
Only complete records are read. A truncated record alongside a complete
one is ignored. Files are scanned by name after the loaded modules. Unsupported shaders
produce warnings. The first copy of a shader keeps its source location.
This option removes the image-only shader checkpoint and rebuilds the
catalog each time. Unset it to resume normal image-only caching.
<!-- /docgen:doc -->

## Building for another computer

A relift game is built on the player's own computer, so a desktop build
compiles its lifted code and the runtime for that computer's CPU: the
setting `cpu` defaults to <!-- docgen:const crate=relift-build name=THIS_COMPUTER -->`this-computer`<!-- /docgen:const -->, the
compiler's `native`. A build made on one computer and played on another
(a desktop build copied to a Steam Deck, say) needs the other computer's
CPU named, since a desktop CPU may have extensions the other lacks (a
Ryzen 7950X has AVX-512, the Steam Deck does not):

```text
relift build --cpu steam-deck
```

or `cpu = "steam-deck"` at the top of `relift.toml`, or `RELIFT_CPU`.

| Choice | Covers | Compiler CPU (x86-64) | Compiler CPU (arm64) |
|---|---|---|---|
| `this-computer` | the computer that builds | `native` | `native` |
| `modern-pc` | AMD Ryzen 3000 / Intel Core 10th gen or newer | `x86-64-v3` | |
| `ryzen-3000` | AMD Ryzen 3000 or newer | `znver1` | |
| `intel-core-10` | Intel Core 10th gen or newer | `skylake` | |
| `steam-deck` | Steam Deck | `znver2` | |
| `any-pc` | any 64-bit PC | `x86-64` | |
| `apple-silicon` | Apple silicon Mac | | `apple-m1` |
| `any-arm64` | any 64-bit Arm computer | | `generic` |

Each choice maps to the lowest compiler CPU that every chip of the family
has:

- `ryzen-3000` is `znver1`, not `znver2`: the Ryzen 3 3200G and Ryzen 5
  3400G APUs are sold as Ryzen 3000 but are 12 nm "Picasso" Zen+ chips
  ([TechPowerUp](https://www.techpowerup.com/256425/amd-ryzen-3-3200g-and-ryzen-5-3400g-detailed-new-slide-leak),
  [WikiChip](https://en.wikichip.org/wiki/amd/ryzen_5/3400g)). With clang 23,
  `znver1`'s instruction set extensions are a subset of every later Zen's.
- `intel-core-10` is `skylake` (AVX2, no AVX-512): Intel's 10th generation
  Core is both 14 nm Comet Lake, a Skylake-derived core, and 10 nm Ice Lake
  with AVX-512 ([Ice Lake](https://en.wikipedia.org/wiki/Ice_Lake_(microprocessor)),
  [Comet Lake](https://en.wikipedia.org/wiki/Comet_Lake)). With clang 23,
  `skylake`'s extensions are a subset of Ice Lake's, Tiger Lake's, Alder
  Lake's and every later Core's (only SGX differs, which compiled C never
  uses). The choice says Core (i3 and up): the Pentium Gold and Celeron chips
  of the same generation have no AVX at all; the Pentium Gold G6400 lists
  only SSE4.1 and SSE4.2
  ([Intel](https://www.intel.com/content/www/us/en/products/sku/199288/intel-pentium-gold-g6400-processor-4m-cache-4-00-ghz/specifications.html)).
  Build those with `any-pc`.
- `steam-deck` is `znver2`: the Steam Deck's CPU is a Zen 2 4-core APU, both
  the LCD and OLED models ([Valve](https://www.steamdeck.com/en/tech)).
- `modern-pc` is `x86-64-v3` (AVX2, BMI2, FMA, MOVBE), a subset of both
  `znver1` and `skylake` with clang 23.
- `apple-silicon` is `apple-m1`, the first Apple silicon chip.

A compiler CPU name (`znver3`, `x86-64-v2`, `alderlake`, `apple-m2`) works
too, for experts. A release build that packs an AppImage compiles with
`zig cc`, which takes `-mcpu=` in its own spelling (`x86_64_v3`); relift
writes the flag for whichever compiler it runs. Builds for `--target`
(Android, iOS, Windows) keep the target's own flags. When building for
Android without a host build, omit `--cpu`: the CLI rejects tuning beyond
`any-arm64` (`generic`) or `any-pc` (`x86-64`), according to the ABI.
When building both, `--cpu` selects only the host CPU.

clang 23.1.1 crashes while compiling lifted code for a CPU where it prefers
512-bit vectors (Zen 4 and Zen 5, so `this-computer` on a Ryzen 7000 or
9000); LLVM fixed it in 23.1.5 (llvm-project issue 228264). Each x86-64
build compiles a small probe of that code with the build's CPU flags, once
per compiler and flags (the answer is kept in the cache folder's
`cpu-probe`). When the probe crashes and compiles with
`-mprefer-vector-width=256`, the build adds that flag and prints a warning
saying so. The CPU and its extensions stay the same; only vector width
changes, and a compiler with the fix gets no flag.

The choice changes how fast the program runs, never what the game
computes. Lifted code and the runtime are compiled with `-ffp-contract=off`,
and the runtime picks the host's fused multiply-add at run time, not from
the build's CPU. The test `relift/tests/e2e_cpu_exact.rs` checks this. It
builds a program of AArch64 FP, SIMD, crypto and integer instructions,
run under eight FPCR modes, for `this-computer`, `x86-64-v3` and `x86-64`.
All three builds must print the same output, FPSR flags included. A copy
built with `--cpu modern-pc` therefore runs the game the same way as a
native build, so diagnostic runs can go to other computers.

The build asks the compiler which extensions the choice enables and records
them in the program's description (`needs.cpu` in `--relift-info`: the
choice, its name in plain words, the compiler's CPU, the extensions). Before
any other code of the program runs, it compares them with the running CPU
(CPUID on x86-64, the auxiliary vector on Linux arm64, `sysctl` on Apple
silicon). When an extension is missing, a baseline startup check writes the
build's CPU, missing extensions and rebuild instructions to stderr and exits
with status 1 before the tuned runtime can start.
`RELIFT_CPU_HIDE`, a comma-separated list of extensions, makes the check
treat those as missing, to see the message on a computer that has them; a
`--cpu modern-pc` build run with `RELIFT_CPU_HIDE=avx,avx2,bmi2,fma,f16c` on
a Ryzen 9 7950X prints:

```text
This build of the game was made for: AMD Ryzen 3000 / Intel Core 10th gen or newer (CPU type x86-64-v3).
This computer's CPU, AMD Ryzen 9 7950X 16-Core Processor, lacks fma, avx, f16c, avx2, bmi2, which the build's code uses.

To play on this computer, build the game again with relift:
- on this computer: relift build, which builds for the computer it runs on; or
- on the other computer: relift build --cpu NAME, with a NAME this computer's CPU is, such as --cpu any-pc, which runs on any 64-bit PC (relift build --help lists the names).
```

`--relift-info` skips `RELIFT_CPU_HIDE` but not the hardware check. On a
computer that lacks the required extensions, use `relift info` to read the
description from the binary without running it.

## Profile-guided optimization (Switch)

A release build can compile the lifted code and the runtime with a profile
of a play session: the compiler then lays out, inlines and unrolls for the
paths the game takes. The profile changes where code goes, never what it
computes: every other flag stays the same, so the program's output is the
same as a plain build's.

1. Build a program that counts what runs:

   ```sh
   relift build --profile-generate
   ```

   Its objects go to their own folders (`obj/lifted-profile`,
   `obj/rt-profile`), so the plain objects stay for the next build.

2. Play the parts of the game that should be fast, then quit. The program
   writes a raw profile when it exits, through the game's own exit or the
   window's close. Without `LLVM_PROFILE_FILE` the file is
   <!-- docgen:const crate=relift-build name=RAW_NAME -->`profile/raw/%p.profraw`<!-- /docgen:const --> below the program's folder (`%p` is the process
   id, so each run keeps its own file). `LLVM_PROFILE_FILE` names another
   file, with the profile runtime's patterns (`%p`, `%h`, `%m`).

3. Build with the profile:

   ```sh
   relift build --profile-use build/host/profile/raw
   ```

   The path is a merged `.profdata`, one raw `.profraw`, or a folder of
   them. Raw profiles are merged with `llvm-profdata` (the setting
   `toolchain.llvm-profdata`, else the one beside clang, else `PATH`).
   To merge by hand: `llvm-profdata merge -o game.profdata
   build/host/profile/raw`.

A project keeps its profile with the setting `build.profile` in
`relift.toml`, so a recompilation repository can ship one:

```toml
[build]
profile = "game.profdata"
```

`--profile-use` replaces the setting for one build. A dev build
(`relift run`) ignores the setting.

The merged profile is copied into the build folder under a name made of its
content's hash, and every compile command names that copy, so the profile is
part of each object's cache key: the same profile again reuses every object,
and a new profile compiles every file again. Functions the profile does not
cover, or that changed since it was made, compile as without a profile.

On Linux x86-64 GNU, Zig 0.17.1 can generate profiles using the managed
LLVM 21.1.8 profile runtime. The launcher supplies the matching
`llvm-profdata` to merge the raw profiles. For CLI-only setup, see
[Configuration](../reference/configuration.md). Other hosts can select
`toolchain.clang` and its matching profile tools. `--profile-generate` builds
only for this host; `--profile-use` works for supported native targets.
WASI and non-Switch projects reject profile builds.

### Hot list

Lifted functions are compiled in shards by guest address: a shard holds
the functions of one window of the module (the setting `emit.shard-kib`
sets its size). A call from one shard to another is a call between
translation units, which the compiler cannot inline. A hot list
(`build.hot`) names the functions that take most of the time. They leave
their windows and are emitted together in `hotNNNN.c` shards, callers with
their callees, so a hot callee can inline into its hot caller. Each
function's C stays the same; only the file it is in changes. So the shards
of the windows it left are the only others that compile again.

The list is a text file with one function per line: its lifted C name, a
simple demangled name such as `guest::main::fn_00000400`, or
`<module>+0x<offset>`, with an optional weight after it. Unresolved or
ambiguous names select nothing; use an offset to disambiguate. `#` starts a comment.

```text
# from perf report --no-inline on the game
_ZN5guest4main11fn_0071a2c0E 1400
main+0x71a440 900
```

Or `build.hot` names a merged `.profdata`: each lifted function weighs the
sum of its counters, and the heaviest functions that together make
`build.hot-cover` (default 0.95) of each module's weight are hot. relift
groups the hot functions along their direct calls, heaviest pair first,
while a group's C fits the shard budget.

With `build.profile-scope = "hot"`, `--profile-generate` instruments only
the hot shards and the runtime, and `--profile-use` compiles only those
with the profile. Every other object keeps its plain command line and is
reused, so a profile build compiles a few hundred files, not every shard.
Use the same `build.hot` for the plain build you compare with.

## Picture scaling

A built program scales each window's picture by the `picture.filter` setting
(`RELIFT_PICTURE_FILTER`), the same way for the main window and for windows on
other displays, on the GPU. With `default`, the picture fills the window with its
shape kept (bars only for what is left over; whole multiples only where a guest
setting such as `video.nds_integer_scale` asks), and a whole multiple of the picture is
drawn nearest, a scale above 2x that is not whole is drawn sharp bilinear (nearest
to the largest whole multiple, then bilinear, so pixels stay even and only their
edges blend), and a scale up to 2x that is not whole is drawn bilinear. `integer`
draws whole multiples only, `nearest` fills the window with uneven pixels, and
`sharp_bilinear` fills it the sharp bilinear way. For programs that do not
upscale inside the frame, `picture.upscaler=auto` runs FSR 1 in the Vulkan
window when the picture needs to grow. The upscaler targets the picture's
rectangle, not the surrounding bars or controls. Pixel-art guests use sharp
bilinear at fractional scales and leave Auto upscaling off. Set
`picture.upscaler=off` to use only the window's sampling. After an in-frame
upscaler, a window stretch of at least 25% on either axis can get a spatial
pass. Set `RELIFT_STRETCH_UPSCALE=0` to disable just that pass. The choice
for `default` sampling is this function:

<!-- docgen:code file=runtime/core/post.c symbol=rl_post_sampling -->
```c
int rl_post_sampling(uint32_t src_w, uint32_t src_h, uint32_t dst_w, uint32_t dst_h)
{
    bool whole = !src_w || !src_h || (dst_w % src_w == 0 && dst_h % src_h == 0);
    int automatic = whole ? RL_POST_SAMPLE_NEAREST :
                    dst_w > 2 * src_w && dst_h > 2 * src_h ? RL_POST_SAMPLE_SHARP : RL_POST_SAMPLE_LINEAR;
    rl_post_publish_auto_filter(automatic);
    if (whole)
        return RL_POST_SAMPLE_NEAREST;
    rl_settings_declare_runtime();
    uint32_t f = rl_setting_enum("picture.filter");
    if (f == RL_POST_FILTER_SHARP_BILINEAR)
        return RL_POST_SAMPLE_SHARP;
    if (f != RL_POST_FILTER_DEFAULT)
        return RL_POST_SAMPLE_NEAREST;
    return rl_post_pixel_art() || (dst_w > 2 * src_w && dst_h > 2 * src_h)
               ? RL_POST_SAMPLE_SHARP : RL_POST_SAMPLE_LINEAR;
}
```
<!-- /docgen:code -->

## Missed code and stop reports

Discovery cannot see every code address (a pointer the program computes, a
jump table it does not recognize). A shipped build that reaches such code,
or stops on any other fatal guest error, writes a stop report and exits with
status <!-- docgen:const file=runtime/core/include/relift/abi_core.h name=RL_EXIT_SOFTWARE -->`70`<!-- /docgen:const -->. The report is a plain-text file `relift-stop-<date>-<time>-<pid>.txt`
in `RELIFT_REPORT_DIR` if set, else in `reports` in the app's user folder
(on Android in the app's files folder, on iOS in its Documents, where the
Files app shows it). `relift report <file>`, run in the project directory,
prints the transfer site and target with the guest instructions around them
and what the build knew about the target, and adds the target as a root: a
hint in `relift.toml` (Switch, GBA, Supervision) or a line in the learned file (Game Boy;
only development builds read it).
`--no-hint` only prints. The format and the folder rules are in
[the ABI contract](../abi.md#stop-reports), section 11, "Stop reports".

Under `relift run` a Switch program asks relift for the missed code instead:
relift lifts it and everything newly reachable from it, compiles one shared
library, the program loads it and goes on. relift adds each such address to
the `[hints]` list in `relift.toml`, and the next `relift build` lifts it with
the rest ([the ABI contract](../abi.md), section 6). Hot-loading is not available for the
Game Boy Advance yet; the Game Boy dev build runs such code on the device
library's CPU ([Game Boy](../../guests/gb/README.md)).

## Self-description

A built program prints its own description with `--relift-info`: identity,
run-time settings, input ports and bindings, mods and save kind. `relift
info` prints the same document without running the program. A launcher
reads it to build its settings and input screens ([Input ports and bindings](../reference/input.md)).

## Coverage and diff (Switch)

`relift coverage` (`--json` for a machine-readable form, `--module <name>`
for one module) lists, per module, the functions found, the instructions
that do not lift, each indirect call or computed jump left to the dispatcher
with its reason (`slot`, `table` or `pointer`), and the hint addresses
earlier dev runs recorded in `relift.toml`. For a Game Boy ROM use
`relift-gbrom functions`, for a GBA ROM `relift-gbarom functions`.

`relift diff <function>` builds a dev build, runs it under gdb and, at each
call of the function, runs the same function in the reference interpreter
from the same registers and live guest memory. It compares the registers and
every page the interpreter touched (`--count`, `--skip`, `--engine`). It
needs gdb and exits 1 on a mismatch and 2 when no call was compared.
