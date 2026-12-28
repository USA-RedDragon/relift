# guests/n64

The Nintendo 64 guest. State: `relift import`, `build` and `run` take a
ROM in any byte order and run it with every CPU and RSP instruction lifted;
the RDP and audio are not there yet; controller 1 and the cartridge saves (SRAM, Flash and EEPROM, found by behavior) are.

| Crate | Folder | Does |
|---|---|---|
| `relift-n64-formats` | `formats` | Byte orders and normalization, the header, the boot variant by hash, CRC1/CRC2, Yay0, Yaz0 and MIO0 decoders and a stream scan |
| `relift-n64-analyze` | `analyze` | Code discovery: the VR4300 IR over abstract values from the boot entry, the PI DMA fixed point, the ROM-wide region scan with the link address vote, relocation masks, the sweep, the RSP image list and the microcodes' IMEM layouts |
| `relift-n64` | `guest` | The VR4300 frontend for the runtime's N64 layer, the RSP frontend for its RSP layer and the build's lift: one unit per segment linked in RDRAM, one per relocatable RSP image of at most 4 KiB and one per IMEM layout, `program.c` with every code run's source, link address and hash, `rsp_images.c` with every RSP image's bytes and successors |
| `relift-n64-tools` | `tools` | `relift-n64rom`: `info`, `streams`, `normalize`, `functions` |

```sh
cargo build --release -p relift-n64-tools
cargo test -p relift-n64-formats -p relift-n64-analyze -p relift-n64-tools
relift-n64rom info rom.z64
relift-n64rom info --json rom.v64
relift-n64rom streams rom.n64
relift-n64rom normalize rom.v64 rom.z64
relift-n64rom functions rom.z64
relift-n64rom functions --json --cic 6102 rom.z64
```

`functions` prints the entry point, the counts, the constant PI DMAs, the RSP
images, the IMEM layouts and one line per function entry (address, source,
source offset, origin), then the transfers left unknown. With `--json` it also lists the
segments and the code units: each unit is a run of code words with its
source (the ROM or a decoded stream), offset, link address and a hash of the
words with the relocation fields cleared, the key the runtime binds code by
when it finds those bytes in RDRAM. The analysis uses no per-game table.

The boot code area (`0x40..0x1000`) is hashed to name the boot variant. For a
known variant the analysis also lifts the boot code where the console runs
it, in DMEM from `0xA4000040`, and follows the code it copies to RDRAM with
a word copy loop; the game it loads is placed by the variant's rule. The
boot code of a variant not known by its hash is not followed. The checksum check is available for the
variants whose checksum is computed from the game's own data (6101, 6102,
6103, 6106); for the others it reports `not checked`. `info --cic 6102`
checks as that variant, for images with a custom boot code.

A bundled VR4300 code hook uses the `rdram` module and a physical RDRAM address
as its offset. Enable it with `--relift-set mod.<name>=true`. The RSP mod header
exists for C consumers, but the build does not place hooks in microcode. See the
[VR4300 hook reference](../../docs/reference/mod-api.md#mips-nintendo-64-vr4300).

## Running a ROM

```sh
relift import rom.z64        # writes relift.toml with guest = "n64"
relift build                 # analysis, lift, C, the runtime's N64 layers
relift run
game --headless --frames 60 --png out.png --stats
```

The program runs the cartridge's boot code as lifted code: the runtime sets
only what the PIF's boot leaves (the ROM's first 4 KiB in DMEM, the PI
timing from the header, the RI registers, the registers at the jump to
`0xA4000040`), and the boot code loads, checks and starts the game at the
console's cycles. A ROM whose boot variant is not known by its hash boots at
a high level instead: the runtime sets what the boot code leaves (the first
MiB of the game at the entry point, the RDRAM size word, the registers). No
lifted code is in dispatch at the start. Each code run the analysis found
is entered through a check that hashes its bytes in RDRAM and binds the run
when they match; a PI, SP or SI DMA into RDRAM or an instruction cache
invalidation makes the next entry check again. An entry that no lifted run
matches is missed code: the program stops with a report (and an RDRAM dump
with `--dump`). Nothing is interpreted; `--stats` prints `interpreted 0`
with the binding counters.

RSP microcode is found the same way, with no per-game table: the scan finds
runs of RSP code, and each microcode the CPU code loads is run over abstract
values from its start (`analyze/src/ucode.rs`). Its own SP DMAs to IMEM
lead, through the task words the CPU code wrote into DMEM and the constant
addresses the CPU code builds, to the RSP code and data in RDRAM and, through
the analysis's segments, to their bytes in the ROM; an overlay table in the
microcode's data gives the overlays. Each IMEM layout it can make (its own
code, the overlays over it and what remains of the code around them) is
lifted as its own image, with the IMEM its DMAs may overwrite entered only
through the layer's byte check.

Controller 1 reads `p1` (`bind.p1.<control>` settings; gamepad or keyboard).
The native runner reads gamepads 2–4 on the corresponding Joybus ports by
default. Their bindings use `bind.n64_p2.<control>` through
`bind.n64_p4.<control>` and aren't shown on the Controls page. The browser
still exposes its existing single-controller input manifest.
Saves go in the user folder's `save` folder as `<rom name>.eep`, `.sra` and `.fla` (`save.dir` or
`--save BASE` change the place, `--no-save` turns it off); only the stores
the game changed are written. Set `n64.cart.eeprom=4k` to start with a
[512-byte, 64-block EEPROM](https://danielcosenza.com/posts/rg-n64-cartridge-eeprom-joybus-block-contracts/)
or `16k` to start with 2 KiB. The default `auto` starts with 16 Kbit. An
existing `.eep` keeps its capacity regardless of the setting.
Set `n64.cart.sram=768k` to start with three 32 KiB SRAM banks at physical
addresses `0x08000000`, `0x08040000` and `0x08080000`, as used by the
[banked SRAM probe](https://github.com/meeq/SaveTest-N64/blob/main/savetest.c).
An existing 96 KiB `.sra` also selects this layout. Unpopulated window behavior
has not been verified on a cartridge.
`n64.cart.flash_id` selects the FlashRAM ID response: `mx29l1101` (default),
`mx29l1100`, or `mn63f81mpn`. The IDs and burst patterns follow the
[ares FlashRAM model](https://github.com/ares-emulator/ares/blob/master/ares/n64/cartridge/flash.cpp).
This does not change erase or program timing.
Set `n64.p1.pak` through `n64.p4.pak` to `controller`, `rumble`,
or `bio` to insert a virtual accessory; the default is `none`. The Bio Sensor
supplies a simulated 60 BPM pulse. A 32 KiB Controller
Pak starts with an empty filesystem and uses a per-game, per-port save
(`<rom name>.p1.mpk`, and likewise for the other ports). Set `n64.cart.rtc`
to `true` for a cartridge with a Joybus clock; the default is off. Clock
changes are saved per game in `<rom name>.rtc`. Running clocks account for
elapsed host time between launches; stopped clocks retain the saved time.

On native hosts, set `n64.p1.device=mouse` to replace the first controller with
the two-button [N64 Mouse](https://n64brew.dev/wiki/Mouse). Use the existing
mouse capture control; the mouse does not accept controller accessories. Its
identification and relative packet layout follow the
[ares mouse model](https://github.com/ares-emulator/ares/blob/master/ares/n64/controller/mouse/mouse.cpp).

For a [Transfer Pak](https://n64brew.dev/wiki/Transfer_Pak) on port 1, set
`n64.p1.pak=transfer` and `n64.p1.transfer_rom=/path/to/cart.gb` before launch;
replace `p1` with `p2`, `p3` or `p4` for another port. The cartridge image is
read-only. ROM-only, MBC1, MBC2, MBC3 (including its clock), and MBC5
cartridges are supported. Battery-backed boards save RAM and clock under the
N64 game’s save location as `.pN.<cartridge SHA-256>.tpk`, independent of the
Controller Pak and the read-only Game Boy ROM.
The [ares register model](https://github.com/ares-emulator/ares/blob/master/ares/n64/controller/gamepad/transfer-pak.cpp)
describes the window and power controls; [Pan Docs](https://gbdev.io/pandocs/The_Cartridge_Header.html)
describes the cartridge type and size fields. Reset flags follow the ares
model; the [published hardware observations](https://github.com/joeldipops/TransferBoy/blob/master/docs/TransferPakReference.md#bits-2--3) do not establish the transition timing or whether short reads consume flags byte by byte.

On a cartridge-only run, `--relift-set bind.n64_system.reset=key:f12` binds F12
to console reset. A press raises Pre-NMI; the guest re-enters boot after release
and at least half a second of emulated time. This models the basic path from
[Developer News 1.5](https://ultra64.ca/files/documentation/online-manuals/man/developerNews/news-05.html),
not reset delays caused by SI contention. It does not reset 64DD sessions.

Set `n64.p3.device=keyboard` or `n64.p4.device=keyboard` to use the Randnet
keyboard on native port 3 or 4. Both default to `controller`. The keys go in
the settings file, not the Controls menu. `relift settings --guest n64` lists
the port 3 setting and its values.
It reports common held keys using the [documented key matrix](https://n64brew.dev/wiki/Keyboard)
and the [measured Joybus packet](https://sites.google.com/site/consoleprotocols/home/nintendo-joy-bus-documentation/n64-specific/randnet-keyboard).
LED output and the full Japanese key layout are not emulated.

Set `n64.p1.device=train` for the native train controller. The left and right
triggers select power and brake positions. Change these inputs with
`bind.n64_train.power` and `bind.n64_train.brake`. This uses the
[measured button and lever values](https://sites.google.com/site/consoleprotocols/home/nintendo-joy-bus-documentation/n64-specific/train-controller)
for settled levers, not the transient codes between detents.

The picture is what VI scans out (ares' software path: 640 by 480, or 576
for a PAL cartridge, scaled and window-clipped by the video registers, one
field per frame when interlaced; no anti-aliasing, dither, divot or gamma)
and is presented at the guest's own frame rate. `--png FILE` writes the last
frame's picture, `--raw-png FILE` the raw framebuffer, `--shown-png FILE`
the last picture as the window shows it (after the player's picture
options, such as `picture.aa`). The sound is AI's DMA
read at the DAC's rate and resampled to 44100 Hz: it plays through the
audio output in a window, `--wav FILE` captures it (also headless) and
`--no-audio` opens no output.

Tests build their input with `synth`; no game data is used.
`relift/tests/e2e_n64.rs` builds and runs a synthetic ROM that loads a
routine with a PI DMA and calls it.

## 64DD

The 64DD drive sits behind the PI (`runtime/guests/n64/dd.c`, ported from
ares, ISC): the C2 and data sector buffers, the ASIC registers, the
microsequencer RAM and the IPL ROM window at `0x06000000`, the drive's
commands, the buffer manager that moves one sector at a time, and the MECHA
and BM interrupts on the CPU's cartridge line (IP3). The drive keeps the disk
in physical order (head, track, block). `guests/n64/formats` (`disk.rs`) reads
the three image formats the 64DD community uses: NDD (every LBA in order),
D64 (a development header and only the LBAs the disk uses) and the physical
order ares and MAME keep. It converts between them and maps LBAs to zones,
tracks and blocks for the seven disk types, defect tracks included.

```sh
relift-n64rom disk info disk.ndd
relift-n64rom disk ndd disk.d64 disk.ndd
relift-n64rom functions --disk disk.ndd            # a disk-only title
relift-n64rom functions --disk disk.ndd rom.z64    # cartridge and disk
```

`relift` imports a disk by its content, not its extension, and stores it as the
physical image `disk.n64dd` in the import directory (no IPL is read or
shipped):

```sh
relift import disk.ndd                  # a disk-only title (.ndd, .d64 or physical)
relift import rom.z64 --disk disk.ndd   # cartridge and disk
relift build && relift run
```

Code on the disk is lifted ahead of time like the cartridge's. The analysis
takes the disk's ROM area in LBA order (from LBA 24) as one more code source.
It runs the same region scan, `JAL` link-address vote, segment tables,
prologue roots and sweep over it, so the analysis finds code that the game
loads from any LBA range at run time without knowing that range. A disk-only
title boots at a high level from the system area: the boot load (its block
count and load address) is copied to RDRAM and the CPU starts at the load
address. The user's own IPL ROM, if supplied, is mapped and read for its fonts.
At run time, each sector the drive's data buffer hands to RDRAM through a PI
DMA makes the runs there check their hash again, as for a cartridge DMA.
Nothing is interpreted: code the analysis did not find stops with a report.

Writes to the disk's RAM area never touch the disk image. The written blocks
and the drive's clock go to a save next to the cartridge saves
(`<base>.ndr`). That save restores the blocks and moves the clock on by the
time that passed on the host. The IPL is never shipped.

### Several disks and the swap

A title may use more than one disk (a multi-disk game, or a user data disk).
`relift import rom.z64 --disk disk.ndd` stores disk 1 as before (`game.disk`,
`game.disk_sha256`, `disk.n64dd`). Further disks are listed in `relift.toml`
like the IPL, by editing it:

```toml
[game]
disks = [
  { path = "/home/me/disk2.ndd", sha256 = "<sha-256 of the physical image>" },
]
```

`relift build` reads them (a disk picked elsewhere with
`--original game.disk2 PATH`, `game.disk3`, ...; the physical image is kept as
`disk2.n64dd`), checks each against its hash and analyzes all of them: every
disk is its own code source (`Source::Disk(n)`, disk 0 is the first), so code
that any disk loads is lifted ahead of time. In the program the disks'
`Code::source` is `0xFFFFFFFE` for the first disk and `0xFFFFFFFC - (n - 1)`
for disk `n` of 1 and up (`0xFFFFFFFD` is the IPL); the runtime binds by hash,
so the id only tells units apart.

The disk in the drive starts as disk 1. `--disk-swap FRAMES` swaps while the
program runs, with the drive's real sequence: the disk goes out at once (the
status shows no disk and the changed flag; a command in flight ends with a
MECHA error and a transfer with a BM error; the motor stops), the game sees no
disk for half a second of machine time, and the next disk then goes in with the
changed flag set. `FRAMES` is a comma list of `F` or `F:N`: at VI frame `F`
swap to disk `N` (1-based) or, without `:N`, to the next disk (after the last
comes the first). The disk's save is written before it goes out. Each disk keeps
its own save: disk 1 keeps `<base>.ndr`, disk `n` is `<base>.<first 12 hex of
its SHA-256>.ndr`. The same sequence is available to the web build as the
exported `relift_swap_disk(n)` (the disks sit under `/data/relift/disk/<sha>.n64dd`
and the launcher declares `game.disk2`, ... beside `game.disk`).

There is deliberately no menu entry yet; one needs an approved mockup.
