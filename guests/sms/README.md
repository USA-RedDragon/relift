# guests/sms

The Sega Master System, Game Gear and SG-1000 guest. `relift import` takes a
`.sms`, `.gg` or `.sg` cartridge, and `relift build` discovers and lifts its code.

| Crate | Folder | Does |
|---|---|---|
| `relift-sms-formats` | `formats` | Image size and bank layout (odd sizes, copier header), the `TMR SEGA` header and export BIOS checksum, the Codemasters header and checksum, system detection, a static mapper guess |
| `relift-sms` | `guest` | The Z80 frontend for the runtime's machine (`runtime/guests/sms/run`), and a ROM's code lifted into one unit per ROM bank and slot and one per group of code in work RAM, with the program files that run it |
| `relift-sms-analyze` | `analyze` | Discovers cartridge code from reset, following mapped banks and interrupt edges |
| `relift-sms-tools` | `tools` | `relift-smsrom`: `info` prints all of the above as text or JSON; `lift-trace` (development) lifts the instructions an ares trace executed |

```sh
cargo build --release -p relift-sms-tools
cargo test -p relift-sms-formats -p relift-sms -p relift-sms-tools
cargo test -p relift --test sms_run
relift-smsrom info rom.sms
relift-smsrom info --json rom.gg
```

The system comes from the header's region code; the file extension is used
only when there is no usable header. The mapper guess is the Codemasters
header checksum; otherwise the Sega mapper (or the Korean one when stores
to its register are found). Tests build their input with
`synth`; no game data is used.

## MSX1 cartridges with battery SRAM

`mapper = "ascii8-sram"` and `mapper = "ascii16-sram"` in `relift.toml` pick
the ASCII8 board with 8 KiB of SRAM and the ASCII16 board with 2 KiB. No
static check tells them from the plain ASCII boards, so `relift import`
never guesses them. A bank register value with the SRAM bit (ASCII8: the
bit just above the ROM's bank count, 0x20 for a 256 KiB cartridge; ASCII16:
0x10) maps the SRAM over that window; it reads in every window and takes
writes at 0x8000-0xBFFF only. The ASCII16 SRAM is mirrored through the 16 KiB
window, and its registers cover 0x6000-0x67FF and 0x7000-0x77FF. The SRAM
starts as 0xFF, is the cartridge's battery image (`<id>.sav`, or `--save
FILE`, `--no-save`) as on the Sega mapper, loaded at start and written on
exit when it changed. The behaviour follows the MSX.org wiki's "MegaROM
Mappers" page and was checked against an unmodified openMSX 22.0 binary
(`e2e_msx`).

## Building a game

```sh
relift import game.sms
relift build
relift run
```

`relift import` copies the ROM (less a copier header) into the project and
writes `relift.toml` with `guest = "sms"`, the console (`sms`, `gg`, `gg-ms`
for a Master System cartridge on a Game Gear, `sg`, or `cv` for a
ColecoVision cartridge), the region (`ntsc-u`,
`ntsc-j` with the FM unit, `pal`) and the mapper guess; edit them there.
`mapper = "bios"` builds a Master System BIOS image as the BIOS, with no
cartridge. Code the Z80 fetches from the open bus, after the memory control
port unmaps the memory there, is the 0xFF the Master System II and Game
Gear read (an `RST 38H`), lifted as a unit of its own.

A ColecoVision game also runs a BIOS (8 KiB at 0x0000). By default it is
the free ColecoJam BIOS (MIT) that relift ships; `bios = "FILE"` in
`[game]` of `relift.toml` (a path relative to the project directory) names
your own image instead (at most 8 KiB). `relift import` and `relift build`
copy it into the project's import directory as `bios.bin`, beside the game
file, and write its SHA-256 to `game.bios_sha256` under the `bios` line; a
later build checks the file against that pin, and builds from the copy if
the original is gone. relift ships no other BIOS and never reads one in
place. The build prints which (`bios: ...`) and the
program's `--relift-info` has it in its `bios` section. The vendored images
are in `formats/bios/` with their notices, which ship in the runtime
notices: ColecoJam BIOS at commit 8a47fdc and, for MSX1, C-BIOS 0.29a
(BSD 2-Clause); `relift_sms_formats::bios::default_image` gives them by
console. Discovery
starts at the BIOS's reset and follows the frame interrupt as an NMI; the
BIOS is lifted as a unit of its own (`rl_unit_sms_bios`) and the program
carries the image it was lifted from (`c/bios.bin`). A cartridge over
32 KiB is a MegaCart (`mapper = "megacart"`): the last bank at 0x8000, and
the bank a read of 0xFFC0 to 0xFFFF selects at 0xC000.
For standalone discovery without an execution trace, run
`relift-smsrom functions IMAGE --json`. Use `--budget STEPS` to limit
abstract execution. The report includes unresolved transfers and whether
it stopped at the budget. This command does not run the resulting code.

`relift build` discovers code from reset. If it misses a path, add a
project-relative ares `exec.tsv` as `game.exec_trace` in `relift.toml` to
supplement discovery. For trace-only development, use `RELIFT_SMS_TRACE`
without a `game.exec_trace` entry. The program takes `--headless`,
`--frames N`, `--input FILE` (an input script per
frame), `--png`, `--png-dir`, `--wav FILE`, `--no-audio` and `--stats`; in
a window it reads the pad from the keyboard or a gamepad and plays the PSG
and FM sound. `relift/tests/e2e_sms.rs` runs the whole path on a synthetic
cartridge. `relift/tests/e2e_sg.rs` builds our own SG-1000 test ROM (the
TMS9918A's four modes with pseudo-random VRAM, sprites, the frame
interrupt, the pad and the PSG) and checks five frames against the CRCs
the ares SG-1000 core gives; its 600-frame run and instruction log matched
ares. `relift/tests/e2e_cv.rs` does the same for the ColecoVision with a
test BIOS of our own and code found by discovery alone, plus a MegaCart.

A ColecoVision input script may name the buttons as the ares oracle's
`--input` does: lines of `FRAME BUTTON [HOLD]` (hold in frames, default 4),
with `up down left right fire fire2` (`a` and `b` for the fire buttons),
`p2.` before any of them for controller 2, and the keypad as `k0` to `k9`,
`kstar` and `kpound`. A script is all hex masks or all names; the Master
System, Game Gear and SG-1000 keep the one-byte hex mask per line. The
ColecoVision masks are 32 bits: bits 0-5 stick and fire buttons, 8-19
keypad, 20-25 controller 2.

The MSX1 window has three ports (`msx1` platform): `p1` and `p2` are the two
joysticks (`up down left right a b`; `p1` is the first gamepad's d-pad, left
stick and face buttons plus the cursor keys, `z` and `x`; `p2` is the second
gamepad) and `keyboard` has the 88 keys of the international matrix (MSX
Technical Handbook, keyboard matrix; MSX.org wiki "Keyboard matrix"), in
matrix order, row `i / 8`, column `i % 8`: `0`-`9`, symbols, `a`-`z`, `shift`,
`ctrl`, `graph`, `caps`, `code`, `f1`-`f5`, `esc`, `tab`, `stop`, `bs`,
`select`, `return`, `space`, `home`, `ins`, `del`, the cursor keys and the
keypad. Each MSX key is on the host key with the same label where the PC has
one (table below). Since the MSX keyboard uses F1-F5, Insert and Esc, the
MSX1 opens relift's menu with F12 (no MSX key there) and the gamepad's menu
button (`menu.shortcut` defaults to `f12` for this guest; host F1 and Home are
MSX keys). The player can still choose another menu shortcut in Controls;
every other console keeps F1. A gamepad's Start is Space and its Back is Esc,
the way the Master System pad reaches Pause and Reset.

| MSX key | Host key | MSX key | Host key |
| --- | --- | --- | --- |
| `0`-`9` | 0-9 | `a`-`z` | A-Z |
| `-` | - | `^` (`equals`) | = |
| `¥`/`\` (`backslash`) | \ | `@` (`lbracket`) | [ |
| `[` (`rbracket`) | ] | `;` | ; |
| `:` (`apostrophe`) | ' | `]` (`grave`) | ` |
| `,` `.` `/` | , . / | `_` dead key (`dead`) | none (rebind in Controls) |
| SHIFT | Left or Right Shift | CTRL | Left or Right Ctrl |
| GRAPH | Left Alt | CAPS | Caps Lock |
| CODE (KANA) | Right Alt | F1-F5 | F1-F5 |
| ESC | Esc, gamepad Back | TAB | Tab |
| STOP | Pause/Break | BS | Backspace |
| SELECT | End | RETURN | Enter |
| SPACE | Space, gamepad Start | HOME | Home |
| INS | Insert | DEL | Delete |
| cursor keys | arrow keys | keypad 0-9 `*` `+` `/` `-` `.` | the same keypad keys |
| keypad `,` | keypad Enter | relift menu | F12, gamepad menu button |

STOP is on Pause/Break because it is the MSX break key (CTRL+STOP stops a
BASIC program); SELECT has no PC key and sits on End, beside Home, Insert and
Delete. Joystick 1 also reads the arrow keys, Z and X. The window feeds the keyboard through `sms_msx_keys` at power on and at
each frame edge. An MSX input script is names, `FRAME NAME [HOLD]`: `up down
left right fire fire2` (also `a` and `b`) and `p2.` forms for the joysticks,
and `k:NAME` for a key, with the ares oracle's names (`k:space`, `k:a`,
`k:return`, `k:kp5`, `k:kana` or `k:code`); hex masks still work for the
joystick and the keys of the input mask in msx.h.

Bundled C hooks in `[[mods.bundled]]` use the `rom` module and a ROM file offset
after any copier header has been removed. The static analysis or optional
trace must cover the site. Enable a compiled hook mod with `--relift-set mod.<name>=true`. See the
[Z80 hook reference](../../docs/reference/mod-api.md#z80-master-system-game-gear-and-sg-1000).

## Lifted code

`relift-sms` lifts the instructions it is given by location: a CPU address
and a ROM bank, or the instruction's bytes in work RAM (`code::Code`, the
shape of discovery's report). Every block ends in a sync point
(`rl_sms_sync`) and every access goes to the machine, so interrupts, the
VDP and the ports see each access at its T-state. Each ROM bank, as one
slot shows it, is a unit; an exit that may go on inside its unit carries a
check that the slot still shows the bank (or that work RAM still holds the
group's bytes), and every other transfer goes through dispatch by the
mapping. An instruction with no lifted body stops the run with a stop
report; there is no interpreter.

`relift-smsrom lift ROM --out DIR` discovers cartridge code and emits C
without a project. `--exec exec.tsv` adds code observed in an ares trace;
`lift-trace` is accepted as an alias. A BIOS image (`--bios`) still needs
an execution trace.

The earlier trace-only path was measured on 26 test and homebrew ROMs of the Sega spike
(commit 77bc5f0b plus this guest): 23 match ares on all 3000 frames
(the CRC of every frame's VDP colours, VRAM and CRAM hashes), and their
per-instruction logs (T-state, pc, registers, every port access) match
ares for the first 300 frames; zexall and zexdoc match up to their stop at
RAM code whose opcode bytes change while it runs (the forms come from
discovery). Code in work RAM or cartridge RAM is lifted with its operands
read when it runs. On a sample of 60 commercial Master System and Game Gear
ROMs, 59 match ares on all 3000 frames; the other stops at RAM code whose
opcode bytes change.
