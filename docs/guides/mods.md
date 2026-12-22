# Write a mod

A bundled code mod adds C hooks to a recompiled program. A hook runs at a
place you choose in the original code and can change values the program
uses. Use a hook when a setting or a replacement asset cannot make the
change on its own. You do not need to edit the original file or the C that
relift generates. Mod C runs as native host code, so build and run only
sources you trust.

This tutorial draws a grid on the background of relift's own Game Boy test
cartridge. You will check the hook without the cartridge, build it, and
compare frames from the same executable with the mod off and on. For the
full rules, see the [mods reference](../reference/mods.md) and the
[C mod API](../reference/mod-api.md).

## Try the mod in a browser

Once you have the project below, open it in the browser launcher with its
`relift.toml`, C sources and original cartridge. Build it, open **Mods** in
the library, turn the grid on and choose **Apply at launch**. Run the game,
then turn the grid off and launch again. The same module contains both
choices. If you change the order, choose **Review rebuild** and select the
project again.

You can also run `relift build --target wasm32-wasip1` from the project
directory with Zig installed. This produces `program.wasm` with the bundled
hooks. The same command works for Game Boy Advance, Nintendo DS and
Nintendo 64 projects with their own guest-specific hooks.

## Make a project

Use a Linux desktop with [relift and its build tools installed](../start/01-install.md),
Python 3, and a checkout of the same relift source. SDL3 is needed for the
in-game settings screen, but not for the headless runs. Set `repo` to the
absolute path to your checkout and choose a new folder for `work`. Keep
these variables in the same shell for all the commands below.

```sh
repo=/path/to/relift
work="$HOME/shade-tutorial"
mkdir "$work"
python3 -I "$repo/runtime/guests/gb/devtests/gen_roms.py" "$work/roms"
mkdir "$work/shade-demo"
cd "$work/shade-demo"
export RELIFT_CACHE_DIR="$work/cache"
export RELIFT_RUNTIME_DIR="$repo/runtime"
export RELIFT_PACKAGE_APPIMAGE=never
export RELIFT_AUDIO=null
relift import ../roms/cb-fetch-dma.gb
```

The generator makes a synthetic test ROM distributed with relift's source.
`import` writes `relift.toml` with the cartridge identity and its path.
Leave that information in the file.

## Find the hook site

The test cartridge finishes its work and then repeats a short idle loop.
That loop is a good place to change the picture while it is on screen.
Make an unmodified development build first:

```sh
relift build --dev
exe="$RELIFT_CACHE_DIR/projects/shade-demo/build/host/shade-demo"
build=$(dirname "$exe")
awk '/^L_[[:xdigit:]]+: \{/ { label = $1; sub(/:$/, "", label) }
     $1 == "goto" && $2 == label ";" { print label }' \
  "$build/c/fixed/shard0000.c" | sort -u
```

```text
L_196
```

Use the `output:` path printed by your build if it differs. The adjacent
`c/fixed/` directory contains lifted code for the fixed ROM bank. The `awk`
command finds blocks that branch back to their own label. Look at the
matching block to see where the loop starts:

```c
L_196: {
    budget -= INT64_C(12);
    (void)0;
    if (RL_UNLIKELY(budget <= 0 || RL_E_BP_ARMED())) { rl_s = 43; goto rl_sync0; }
    RL_LOOP_FENCE();
    goto L_196;
}
```

To find a site on another input, use its symbols when it has them, or
follow the lifted code from the part of the program you want to change.
For this cartridge, you can confirm that the loop runs with relift's GDB
server. Start the executable in one terminal:

```sh
"$exe" --headless --no-save --no-audio \
  --relift-set debug.gdb=2345 --relift-set debug.gdb_wait=true
```

In another terminal, use a GDB build with `gbz80` support:

```text
(gdb) set architecture gbz80
(gdb) target remote 127.0.0.1:2345
(gdb) break *0x196
(gdb) continue
Breakpoint 1, 0x00000196 in ?? ()
(gdb) monitor sym 0x196
fixed+0x100 gb_f_0100_part1
(gdb) x/2xb 0x196
0x196:  0x18    0xfe
(gdb) detach
```

`monitor sym` identifies the lifted function containing the current
instruction. `0x100` is the start of that function, not the hook site.
The bytes `18 fe` are the Game Boy instruction that jumps back to itself.
`0x196` is in the fixed bank, so here the guest address is also the ROM
file offset. Write the site as `rom, 0x196`, not as a host address or
`fixed, 0x100`. Stop the first terminal with Ctrl+C after detaching. See
[Debug a game with GDB](debug-gdb.md) for other guests and banked code.

## Write the hook and add a setting

Create a `mods` folder in `shade-demo` and save this as `mods/grid.c`:

<!-- docgen:code file=relift/tests/fixtures/mod-guide/mods/grid.c -->
```c
#include <relift/mod.h>

RL_HOOK(rom, 0x196) {
    uint8_t ink = relift_setting_bool("grid.wide") ? 0xCC : 0xAA;
    if (rl_u8(0x8000) == ink)
        return;
    for (uint16_t row = 0; row < 8; row++)
        rl_put_u8(0x8000 + 2 * row, row % 2 ? 0 : ink);
}
```
<!-- /docgen:code -->

`RL_HOOK` calls the body before the instruction at `0x196`. The body
rewrites the first tile at video RAM address `0x8000`, which the cartridge
repeats across the background. Each write changes the first byte of a tile
row. Alternating filled and empty rows makes the pattern visible.
`relift_setting_bool` chooses the bits for narrow or wide stripes. The
early return avoids writing the same pattern on every trip through the loop.

Append this to the imported `relift.toml`:

<!-- docgen:code file=relift/tests/fixtures/mod-guide/grid.toml -->
```toml
[[mods.bundled]]
name = "grid"
label = "Tile grid"
source = "mods/grid.c"
page = "Tile demo"
order = 10
apply = "live"

[settings."grid.wide"]
type = "bool"
label = "Wider stripes"
page = "Tile demo"
order = 20
default = false
mod = "grid"
apply = "live"
```
<!-- /docgen:code -->

The `source` path is relative to the project, and `name` gives the toggle
its key, `mod.grid`. The setting key has quotes because `grid.wide` is a
single key with a dot. `page` and `order` put the two rows together on
**Tile demo**. The `mod = "grid"` setting ties **Wider stripes** to
**Tile grid**, so the menu shows the setting only while the mod is on.

## Check, build, and compare

```sh
relift mods check
relift build
```

`mods check` compiles the C without needing the ROM. With only `grid`
declared, it prints:

```text
checked 1 mods (1 with C, each compiled), 1 settings, 1 hooks
```

`build` lifts the cartridge, checks that the hook can be placed at an
instruction, and links it into the executable. Use the executable from
this successful build. These two launches use the same executable:

<!-- docgen:code file=relift/tests/fixtures/mod-guide/frames.sh -->
```sh
set -eu
export RELIFT_AUDIO=null
exe=$1
"$exe" --headless --no-save --no-audio --frames 12 --relift-set mod.grid=false --png off.png
"$exe" --headless --no-save --no-audio --frames 12 --relift-set mod.grid=true --png on.png
```
<!-- /docgen:code -->

In that block, `exe=$1` takes the path when you save it as a script. Run the
checked-in copy with your `exe` variable, from the project directory:

```sh
sh "$repo/relift/tests/fixtures/mod-guide/frames.sh" "$exe"
```

The two frame summary lines, in order:

```text
relift-gb: pass: frame 8fd5ebc8c6e9e545 serial
relift-gb: pass: frame f5814fce7efdcc05 serial
```

![Frame 12 with the mod off on the left and on on the right](mod-guide/frames.png)

## Change the setting while the program runs

Launch without `--headless` to open a window:

```sh
"$exe" --no-save --no-audio --relift-set mod.grid=true
```

Press **F1**, open **Settings**, and select **Tile demo**. Turn on
**Wider stripes**, then select **Back to game** to see the wider pattern.

![The Tile demo page with Tile grid and Wider stripes both on](mod-guide/settings.png)

The `apply = "live"` on the mod switch and on the setting lets both changes
reach the hook at a frame boundary without a rebuild. A switch with the
default startup behavior takes effect the next time you run the program.
Turning off a live mod stops its hook; it does not undo writes your C code
already made. In this example, restart with the mod off for a clean picture.

The same change can be tested without a window. This run starts with the
mod off, enables it at frame 3, and sets the wider pattern at frame 6:

```sh
RELIFT_INPUT_SCRIPT='3:set:mod.grid=true,6:set:grid.wide=true' \
  "$exe" --headless --no-save --no-audio --frames 12 \
    --relift-set mod.grid=false --relift-set grid.wide=false --png live.png
```

```text
relift-gb: pass: frame f1e53680b6022285 serial
```

## Run a second hook after the first

Create `mods/accent.c`. It reads the first row that `grid` drew and uses
the opposite bits for the second row:

<!-- docgen:code file=relift/tests/fixtures/mod-guide/mods/accent.c -->
```c
#include <relift/mod.h>

RL_HOOK(rom, 0x196) {
    uint8_t ink = rl_u8(0x8000) ^ 0xFF;
    if (rl_u8(0x8002) != ink)
        rl_put_u8(0x8002, ink);
}
```
<!-- /docgen:code -->

Append this second mod to `relift.toml`, below the first:

<!-- docgen:code file=relift/tests/fixtures/mod-guide/accent.toml -->
```toml
[[mods.bundled]]
name = "accent"
label = "Accent row"
source = "mods/accent.c"
apply = "live"
after = ["grid"]
requires = ["grid"]
```
<!-- /docgen:code -->

`after` orders the two hooks at the shared site. `requires` says that
`accent` is not valid without `grid` enabled. Use both here: ordering alone
would not make it an error to start with just `accent` on.

```sh
relift mods check
relift build
"$exe" --headless --no-save --no-audio --frames 12 \
  --relift-set mod.grid=true --relift-set grid.wide=false \
  --relift-set mod.accent=true --png accent.png
```

```text
relift-gb: pass: frame 8e5a739ac99300a5 serial
```

If you leave `accent` on and set `mod.grid=false`, the executable exits
with `mod.accent requires mod.grid; enable the dependency or disable the mod`.

## Manage mods in the launcher

In the desktop launcher, select **New build**, then **Choose folder…** and
open `shade-demo`. If it asks for the original, select your generated
`cb-fetch-dma.gb` and wait for the SHA-256 match. Continue through **Settings**
to **Mods**. On Linux you can select **Executable only** under **Linux
package** to build without an AppImage.

1. Use the up control on **Accent row** to move it before **Tile grid** in
   the preferred order. The launcher lists your preference. At build time,
   `after = ["grid"]` still puts the `accent` hook after `grid`.
2. To try an import, make this disposable IPS file in **Downloads**. It
   changes one unused byte in the tutorial ROM, not the background tile.

   ```sh
   mkdir -p "$HOME/Downloads"
   python3 -c 'from pathlib import Path; import sys; Path(sys.argv[1]).write_bytes(bytes.fromhex("5041544348003000000101454f46"))' \
     "$HOME/Downloads/spare-byte.ips"
   ```

3. In **Mods**, select **Import file** and choose `spare-byte.ips`. The patch
   is listed as a code patch applied at build time. Importing an IPS file
   does not add a C hook or edit the original cartridge.
4. When the launcher shows **Rebuild required**, continue to **Resources**
   and **Review**, then start the build. Keep your working build until
   its replacement succeeds. On an already built project, you can open
   **Mods** from its library entry rather than starting another project.

![The launcher lists both bundled mods, the imported patch, and Rebuild required](mod-guide/launcher.png)

To turn an already bundled mod on or off, use its switch instead of
changing the order or importing a file. If you edit the C source, rebuild
before testing it again.

## Share the source, not the original

Share `relift.toml` and the mod's sources and headers, along with the
required input version and instructions for binding a local copy. Do not
share an original or compiled program you are not allowed to redistribute.
Tell players to review the code or use a source they trust before building:
a successful check or verify is not a sandbox, signature, or safety review.

For this Game Boy project the imported manifest pins the ROM hash. A player
who has made their own matching copy of the test cartridge can check and
build against that copy:

```sh
relift mods check
relift --original game.rom ../roms/cb-fetch-dma.gb mods verify
```

```text
verified 2 mods against the GB cartridge
```

Switch projects with site fingerprints also share their `mods.lock`. The
player runs `mods verify` with their own matching input; a mismatch means
stop and check the input or mod version, not update the lock to fit. This
Game Boy project does not use `mods.lock`. See the
[mods reference](../reference/mods.md) for the lock workflow and input
options.
