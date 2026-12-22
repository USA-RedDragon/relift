# The GameCube guest

## Build a disc

From an empty project directory, with a GameCube disc image you own:

```sh
relift import ../disc.iso
relift build
relift run
```

Import recognizes a raw ISO or GCM by its header, not its extension.
For GameCube discs, it also accepts RVZ, WIA, GCZ, CISO, WBFS and TGC
containers. NFS is for Wii titles, not GameCube. Import
writes `guest = "gc"` in `relift.toml` and caches `main.dol`, `apploader.img`
and `disc.iso` together. Allow space for an uncompressed disc in the cache.
No IPL dump is needed.

### Import a Wii game

Pass `relift import ../extracted` the output of Dolphin's **Extract Entire
Disc** or wit's extract command. The path can name the partition itself or
its parent (`DATA/` or `data/`). Keep the original layout and file sizes:

```text
sys/boot.bin
sys/bi2.bin
sys/apploader.img
sys/main.dol
sys/fst.bin
files/...
```

Alternatively, use `relift import ../disc.rvz` or `relift import ../disc.wia`.
The container must store the game partition as plaintext groups. relift
never decrypts a disc. For encrypted ISO, CISO or WBFS, extract the game
with your own tool first. No ticket, key file or IOS firmware is needed.

The project uses `guest = "gc"` and `model = "wii"`. Its cached `disc.iso`
is the logical DATA partition, starting with `boot.bin`, not a full Wii ISO.
Files keep their original positions; unextracted gaps read as zeroes.
The update partition is not imported.

### Wii DSP audio limits

Wii AX support is partial. Known command and parameter-block layouts support
PCM8, PCM16 and ADPCM with explicit linear SRC or SRC bypass. For coefficient-table
SRC, import with `relift import --system-data DIR` and put your console's
`dsp_coef.bin` in `DIR`. The importer caches an exact 4096-byte image beside the
logical disc and records its SHA-256. The importer and runtime check the tap
sums in the three used banks. This screens some corruption but does not
establish that a file came from a console. Replacing different cached bytes
requires `--replace-system-data`. To use a separate file for one run, set
`RELIFT_WII_DSP_COEF` to its path. The runtime checks the same size and tap
sums, rejects an invalid override and leaves the cached file untouched.

Active ITD, legacy short HPF and legacy remote-IIR modes are rejected rather than
silently approximated. Relift ships no DSP ROM or resampling coefficient tables.

DSP replies use a bounded FIFO. Both halfword and word reads consume the
mailbox correctly, and a command list must fit all its replies before it
starts mixing. New-ucode handoffs can suspend one known Wii AX context and
restore it later. Unknown replacement programs and DSP-private DRAM transfers
are unsupported. Interrupt delays are HLE policy, not cycle-accurate DSP
execution.

Synthetic DSP-LLE checks establish the tested bypass and linear paths, not
full hardware fidelity: the oracle's replacement DSP ROM and coefficients
do not establish console polyphase behavior.

### Native builds

The native build needs the source checkout, Cargo (for Flipper), a C compiler
and Ninja. It lifts the DOL and the apploader separately. The executable
boots from the cached disc even when launched outside the project. Keep that
copy for disc reads; `--disc PATH` overrides the path for a matching image.
Slot A uses the game's own card under `save/` in the working directory, or
`RELIFT_SAVE` if set. Pass `--card PATH` for a raw card or `--no-card` for
an empty slot. Disc REL modules are linked into the native program and
registered before boot.

## Source layout

- `formats/`: disc and executable formats (`relift-gc-formats`).
- `guest/`: the Gekko frontend, the HLE boot of a DOL, the interpreter's
  bus, the build-time boot trace and the lift of a DOL into C
  (`relift-gc`).
- `../../runtime/guests/gc`: the machine and the run layer.

Design: `.work/design/gc-wii-guests.md`.

## Relocatable modules

`cargo run --release -p relift-gc --example lift-rels -- game.iso out main.dol`
reads the disc FST and RARC archives, decompresses Yaz0, and emits the main
DOL plus one directory per REL ID. Compile each directory with its own
include path; include `dol/rels.h` in the driver and call
`rl_gc_register_rels()` before `rl_gc_main`. Only the DOL and apploader
belong in the static unit list. Apploader discovery is a separate step.
`--dol-only` after the DOL re-emits just the main unit and registry when
reusing previously emitted modules. Use a fresh output directory.

For x86-64 ELF, pass `@out/x86_64-elf.rsp` to clang when compiling **all**
DOL and REL sources (including the unit maps), and `-T out/x86_64-elf.ld`
when linking. These files are emitted by `lift-rels`. The large code model
lets shards reach data and helpers beyond ±2 GiB even at `-O0`. The linker
keeps the runtime near its data by placing lifted text after `.bss`, as
for the Switch cold copy. Recompile existing objects when changing flags.
Do not apply these flags to the runtime or to other host targets.

Each unit uses file offsets for labels and entry ranges. DOL discovery
also follows REL imports of module zero: a function called only by a REL
can have no DOL references. REL discovery follows its entry points, local
relocations and remaining executable runs. The frontend materializes
absolute PCs (including LR, sync and interrupt return) with a per-module
load bias. A relocated D-form immediate or REL24 displacement is a load of
that operand from the linked guest image, not a runtime instruction decode.
Unsupported text fixups fail the build rather than running stale code.

The guest runs its own lifted OSLink, OSLinkFixed and OSUnlink. They apply
the SDK's relocations, including later cross-module fixups, manage BSS and
publish the live module list at `0x800030c8`. On indirect entry the runtime
matches a linked executable section and module ID, sets its load bias and
enters the AOT range. It never caches these entries in the static dispatch
table, so unlink and address reuse are visible on the next entry. IDs must
uniquely identify modules within a build. Games using a different loader
or changing non-relocation instruction bits need separate support.

## Test programs

`formats/tests/prog/` holds the test DOLs, their sources and the output
Dolphin gives for each (`build.sh` rebuilds them with devkitPPC and
libogc): `uart.dol`, `ps.dol`, `sup.dol` (freestanding), `hello.dol`
and `pingpong.dol` (libogc).

- `cargo test -p relift-gc` runs every one on the IR interpreter
  (`tests/spike.rs`) and uart, ps and sup as emitted C (`tests/emitted.rs`).
- The libogc hello as emitted C is a manual test (about 20 minutes, over
  CI's 15-minute limit while every instruction ends in a sync point):

  ```sh
  RELIFT_GC_EMITTED=hello ~/.cache/relift/build-slot.sh \
      cargo test --release -p relift-gc --test emitted
  ```

  `pingpong` (libogc threads) runs the same way. With `RELIFT_GC_STATS=1`
  the built program (`target/gc-emitted/run/<name>/prog`) prints its
  interrupts, thread switches at interrupts and returns that went through
  dispatch, per guest second.
