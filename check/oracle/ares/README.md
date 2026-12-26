# ares oracles

Separate builds from the same pinned ares commit: `build.sh` builds the
Nintendo 64 oracle for the VR4300 lifter, `build-step.sh` builds the
steppers for the Z80, MC68000, TLCS-900H and V30MZ templates and the SN76489 and
YM2413 devices, and `sega/build.sh` builds the Master System, Game Gear,
SG-1000, ColecoVision, MSX1, Mega Drive and 32X oracle the Sega guests'
frame-by-frame runs compare against (see `sega/README.md`).
`ngp/build.sh` builds the Neo Geo Pocket frame and audio oracle that
`ngp/parity.py` compares relift's builds of local cartridges against (see
`ngp/README.md`).
`fc/build.sh` builds the Famicom, NES and Famicom Disk System frame and instruction
oracle the NES guest's runs compare against (see `fc/README.md`).

## VR4300 oracle (n64-oracle)

`n64-oracle` is a headless build of the ares Nintendo 64 core that runs one
unit of CPU instructions from a JSON machine state and prints the resulting
state, so `relift-check --oracle ares lift` can compare relift's VR4300 lifter
against it. ares is ISC licensed: its source is fetched at a pinned commit,
never vendored, and the binary is a separate process nothing in relift links.
`driver.cpp` is MIT; `patches/` holds the hooks ares needs (a headless
frontend, state injection and extraction, exception reporting).

### Build

    check/oracle/ares/build.sh [cache dir] [build dir]

Needs git, cmake (3.24 or newer), ninja and clang (`CC`/`CXX` override it;
`JOBS` sets parallelism, default 4). The script fetches
`https://github.com/ares-emulator/ares` at commit
`0b928930af4cc59ed99e942996f0d3c815379388` into `<cache>/src/ares` (default
cache `~/.cache/relift/n64-ares`), applies `patches/*.patch`, builds only the
n64 core and the driver, and copies the binary to `<cache>/bin/n64-oracle`.

### Running the check

    relift-check --oracle ares lift [-n N] [--seed S] [--mutate] [--fp-corpus]
                 [--bin FILE] [--rom FILE] [--work DIR] [KIND...]
    relift-check --oracle ares lift --list

The binary is found through `--bin`, `RELIFT_ARES_ORACLE`, or
`~/.cache/relift/n64-ares/bin/n64-oracle`. Every lifted encoding runs on N
random states (one or two instruction units, with delay slots) on the IR
interpreter and on ares; GPRs, HI/LO, FPRs, FCR31, the CP0 set, a 128-byte
data region, the next PC and the exception code are compared.

- `--fp-corpus` runs the 7,040-case FP special-value corpus. Cases where the
  lifted code takes the FP slow path (guard 0x2000, handled by the runtime)
  are not compared against ares's result but against the rule the runtime
  applies (`RULE` lines); the check fails if the rule and ares differ.
- `--mutate` breaks the first live operation of each lifted block and expects
  the comparison to catch it.
- `--rom FILE` runs the oracle's boot code from a ROM first (any N64 test ROM;
  never committed). Without it the oracle starts at once.
- Known divergence: SC/SCD with a misaligned address and LLbit clear, where
  relift follows the manual and ares does not (counted separately).

Reference numbers at `-n 25`: 157 kinds, 3,890 cases pass, 0 fail, 2 known
divergence, 33 slow path. With `--fp-corpus`: 2,735 compared pass and 4,305
slow path, all matching the rule.

This is a local check, like the GBA oracle: it is not in CI because the ares
build and the full run take several minutes each.

## Z80 oracle (z80-step)

`z80-step` runs one instruction of the Z80 core of ares, or takes one
interrupt, per input line, so `relift-check --oracle ares-z80` can compare the
Z80 templates of `relift-cpu-z80` with an independent implementation on random
states. ares is ISC-licensed (https://github.com/ares-emulator/ares); its
source is fetched at a pinned commit, never vendored, and the binary is a
separate process that nothing in relift links. `z80-step.cpp`, `json.hpp` and
`ares.gen.cpp` are MIT.

### Build

    check/oracle/ares/build-step.sh [cache dir]

Needs curl, tar, sha256sum and clang++ (`CXX` overrides it); a build takes
under a minute. The script downloads the GitHub archive of ares commit
`0b928930af4cc59ed99e942996f0d3c815379388`, checks its SHA-256, unpacks it to
`<cache>/src` (default cache `~/.cache/relift/ares-oracle`) and builds the
core's Z80 and the harness into `<cache>/bin/z80-step`. Nothing else of ares
is compiled: no frontend, audio or video.

### Running

    z80-step [--check] [--quiet] < states.jsonl

Each input line is a SingleStepTests/z80 case (only `initial` is read), or a
whole SST file. The output has one line per case: the final state, the RAM
bytes the case lists or the instruction wrote, `cycles` (address, value, kind
`f r w i o`, and the time the access is logged at) and `tstates`. A line with
`"irq": K` takes an interrupt instead (0 NMI, 1 IM 0, 2 IM 1, 3 IM 2, with 0xFF
on the data bus). `--check` compares with the `final` of each case and prints
the pass counts and the failing opcodes on stderr.

    relift-check --oracle ares-z80 run [N [SEED]] [--bin FILE]
    relift-check --oracle ares-z80 rand N SEED [--irq] > in.jsonl
    z80-step < in.jsonl > out.jsonl
    relift-check --oracle ares-z80 compare in.jsonl out.jsonl

`run` does all three steps: N random states per template (default 100, seed
31), then 10 N per interrupt entry. The binary is `--bin`, `RELIFT_ARES_Z80`
or `~/.cache/relift/ares-oracle/bin/z80-step`.

### Where ares and relift differ

ares departs from SingleStepTests, and so from the real chip, in a few
places. The comparison counts these as known and fails on any other
difference. With 100 states per template and seed 31, 177,416 of 178,000
instruction states are equal, and the 584 others are:

| Opcode | Difference |
|---|---|
| `ED 40`, `ED 48` (`IN B,(C)`, `IN C,(C)`) | ares sets WZ to BC + 1 after the `IN` has overwritten B or C |
| `DD 37`, `DD 3F`, `FD 37`, `FD 3F` | ares keeps Q across the `DD` or `FD` prefix, which is an instruction of its own for Q, so X and Y of `SCF` and `CCF` differ |
| `E3`, `DD E3`, `FD E3` (`EX (SP),HL/IX/IY`) | ares writes the low byte first; the chip writes (SP+1) first |

The interrupt entries agree on registers, RAM and T-states. The access
times of the NMI and IM 2 entries differ: ares pushes PC and then waits where
the chip's 5 T-state acknowledge cycle comes first (NMI), and reads the vector
before pushing PC where the chip pushes first (IM 2). The templates follow
the Zilog manual.

## SN76489 oracle (psg-step)

`psg-step` drives ares' SN76489 and the mix of `ms/psg/psg.cpp` from a script
of timed writes and prints every sample: the four attenuations ares' `clock()`
returns and the left and right values, as hexadecimal floats. ares' volume
table is the same scale as relift's (`2^(-level/3)`, 15 off), so the mixed
values are compared exactly too, with no mapping.

    check/oracle/ares/build-step.sh [cache dir]
    make -C runtime BUILD=<dir> <dir>/sms_psg_script
    python3 -I check/oracle/ares/psg-compare.py --ares <cache>/bin/psg-step \
        --relift <dir>/sms_psg_script [--scripts N] [--events N] [--seed N]

Each random script runs once as a Master System and once as a Game Gear and
must give identical samples. The script format is in the header of
`psg-step.cpp`. A write at clock t is applied after every sample complete by t;
the harness fixes that order itself, so the comparison covers the chip and the
mix, not ares' thread scheduling.

## 2A03 APU oracle (apu-step)

`apu-step` builds ares' `fc/apu/*.cpp` unmodified against a small stand-in
`fc/fc.hpp` (`apu-stub/`) that supplies the CPU, region and thread members the
APU touches, and drives it from a script of timed register writes, `$4015`
reads and DMC DMA services. Every CPU cycle it prints the pulse sum, triangle,
noise and DMC outputs, the mixed sample and the IRQ line; each read prints the
status byte and each DMA the CPU cycles it stole. The DMC DMA loop is ares'
`CPU::dma` with no sprite DMA running.

    check/oracle/ares/build-step.sh [cache dir]
    make -C runtime BUILD=<dir> <dir>/nes_apu_script
    python3 -I check/oracle/ares/apu-compare.py --ares <cache>/bin/apu-step \
        --relift <dir>/nes_apu_script [--cycles N] [--random-scripts N] [--seed N]

The fixed script covers every channel, both sweep units, the envelope, both
frame counter modes and a DMC sample with its DMA, for at least a million
cycles on NTSC and on PAL, followed by random register scripts. All lines
must be identical.

## 2C02 and 2C07 PPU oracle (ppu-step)

`ppu-step` builds ares' `fc/ppu/*.cpp` unmodified against a stand-in
`fc/fc.hpp` (`ppu-stub/`) and drives it from a script of timed register
writes and reads, OAM DMA bytes and mirroring changes, with CHR RAM given by
the script. ares runs the picture unit as a per-scanline coroutine; the
stepper runs it on a `ucontext` that yields after every dot, which is where
ares yields to the CPU thread. Every CPU cycle it prints the NMI line and the
A12 rises seen on the address bus; each read prints the value and the NMI
line; each frame prints a hash of the 256 by 240 9-bit pixels. The Dendy has
no oracle: ares' Famicom has no Dendy CPU timing.

    check/oracle/ares/build-step.sh [cache dir]
    make -C runtime BUILD=<dir> <dir>/nes_ppu_script
    python3 -I check/oracle/ares/ppu-compare.py --ares <cache>/bin/ppu-step \
        --relift <dir>/nes_ppu_script [--frames N] [--random-scripts N] [--seed N]

Fixed scripts cover mid-frame scroll writes, mask toggling, sprite 0 hit,
sprite overflow, mirroring with `$2007` reads, mid-line register writes, the
vblank read race and the odd-frame skip, for at least 60 frames on NTSC and
on PAL, followed by random register scripts. All lines must be identical.

## NES CPU bus and DMA oracle (dma-step)

`dma-step` builds ares' `fc/cpu/timing.cpp` (the CPU read and write, the OAM
DMA and the DMC DMA) and its 2A03 APU unmodified against a stand-in `fc/fc.hpp`
(`dma-stub/`) and runs a script of CPU bus operations back to back: reads and
writes at chosen addresses, `$4014` writes and DMC setup writes. Every CPU
cycle it prints the access on the bus, the DMA unit's included (halt reads,
get and put cycles, dummy reads, `$2004` writes with the byte, DMC fetch
addresses), and every operation prints the cycles it took, which is the stall
of a DMA.

    check/oracle/ares/build-step.sh [cache dir]
    make -C runtime BUILD=<dir> <dir>/nes_dma_script
    python3 -I check/oracle/ares/dma-compare.py --ares <cache>/bin/dma-step \
        --relift <dir>/nes_dma_script [--random-scripts N] [--ops N] [--seed N]

Fixed scripts cover OAM DMA started on even and odd cycles, DMC fetches inside
an OAM DMA at 40 offsets, DMC fetches landing on `$4016`, `$4017`, `$2007`,
`$2002`, `$4015` and RAM reads, DMC fetches on write cycles and the DMC loop,
on NTSC and PAL, followed by random scripts. All lines must be identical.

## YM2413 oracle (ym2413-step)

`ym2413-step` drives ares' YM2413 (the FM unit of the Japanese Master
System) from a script of timed address and data writes and prints every
sample, one per 72 CPU clocks: the chip's mix, melody plus twice the rhythm,
as an integer.

    check/oracle/ares/build-step.sh [cache dir]
    make -C runtime BUILD=<dir> <dir>/sms_ym2413_script
    python3 -I check/oracle/ares/ym2413-compare.py --ares <cache>/bin/ym2413-step \
        --relift <dir>/sms_ym2413_script [--scripts N] [--events N] [--seed N]

Random scripts write the custom tone, the rhythm register, the frequency,
key and tone registers of every voice, and some unused addresses; the
samples must be identical. 60 scripts of 400 writes, 1,062,001 samples, gave
0 mismatches.

## TLCS-900H oracle (tlcs900h-step)

`tlcs900h-step` runs one instruction of the TLCS-900H core of ares per input
line over a flat 24-bit memory that logs every access, so the templates of
the TLCS-900H lifter can be compared with an independent implementation on
random states. `build-step.sh` builds it next to `z80-step` into
`<cache>/bin/tlcs900h-step`; `tlcs900h-step.cpp` and `tlcs900h-gen.py` are MIT.
ares' own diagnostics go to stderr; stdout holds only the JSON lines.

    python3 -I check/oracle/ares/tlcs900h-gen.py [-n N] [--seed S] \
        [--forms PFX[,PFX...]] [--limit M] [--list] > in.jsonl
    tlcs900h-step < in.jsonl > out.jsonl

`tlcs900h-gen.py` writes N random states per opcode form (a single-byte
opcode, or a prefix byte with its second opcode byte; the operand bytes after
it are random).

### Input

One JSON object per line:

- `name`: copied to the output.
- `regs`: `XWA0`..`XHL3` (the four banks of `XWA`, `XBC`, `XDE`, `XHL`), `XIX`,
  `XIY`, `XIZ`, `XSP`, `PC`, `SR`, `FP`, `DMAS0`..`DMAS3`, `DMAD0`..`DMAD3`,
  `DMAC0`..`DMAC3`, `DMAM0`..`DMAM3`, `INTNEST`, `HALT`; missing ones are 0.
- `mem`: `[[address, byte], ...]`; other bytes read as `fill`, or as random
  bytes from `fill_seed` when it is given.
- `bus_width` (8 or 16, default 16) and `wait` (states per access, default 1).

A line with `"irq": N` takes the interrupt of vector `4N` instead of running
an instruction.

### Output

One JSON object per input line: `name`, `pc0` (PC before), `final` (the
registers as in `regs`), `cycles` (states ares' `step` was given), `clocks`
(every state the instruction's `prefetch` calls counted, whether ares spent
it on a prefetch, still owes it in its prefetch counter or charged it to a
data access), `pic` and `piq` (the prefetch counter and queue length), `bus`
(every access in order as `[address, size, value, kind, clock]`, kind `f` a
read at PC plus the queue length, `r` read, `w` write, and the `clocks` count
when it happened) and `mem` (`[[address, byte], ...]` for every byte written).
A case on which ares traps on the host (a signed divide of the most negative
dividend by -1) gives `{"name": ..., "error": "host trap"}`.

### Comparing with the lifter

    relift-check --oracle ares-tlcs900h run [N [SEED]] [--bin FILE] [--all] [--mutate [flip-const|drop-set]]
    relift-check --oracle ares-tlcs900h rand N SEED [--irq] > in.jsonl
    tlcs900h-step < in.jsonl > out.jsonl
    relift-check --oracle ares-tlcs900h compare in.jsonl out.jsonl

`run` writes N random states (default 20, seed 31) for every form, a first
byte with an opcode byte the templates define: every base opcode, and every
opcode under every prefix byte, which covers every addressing mode (the
register-code forms of the `x3` prefixes, pre-decrement and post-increment of
each size are drawn per state). Register codes in the mode bytes name real
registers; LDIR, LDDR, CPIR and CPDR start with BC from 1 to 8; CPIR and CPDR
with XBC as the pointer are left out (the pointer and BC then step together,
so only a match ends the repeat, and ares runs it in one step until its log
fills memory). Then 10 N states per interrupt entry. The binary is `--bin`,
`RELIFT_ARES_TLCS900H` or `~/.cache/relift/ares-oracle/bin/tlcs900h-step`.

Each state is lifted with the templates of `relift-cpu-tlcs900h` and run on
the IR interpreter, a repeat until it ends as ares does. The comparison takes
every register of every bank, XIX to XSP, SR, F', PC, the micro-DMA
registers, INTNEST and HALT; the data reads and writes in order with address,
width, value and the clock count when each happens; the bytes written; and
the clock total. Instruction fetches are left out: ares fetches through its
prefetch queue, word-aligned and up to three bytes ahead, so which code bytes
it reads depends on the queue, not on the instruction. An undefined opcode is
equal when the lifter refuses it and ares takes its trap for it (SWI 2).
`--mutate` breaks every lifted block and succeeds when at least 95% of the
forms catch it.

### Where ares and relift differ

The model follows the TLCS-900/H data book where ares departs from it; the
comparison counts these as known and fails on any other difference. With
`run 20 31`, 439,800 instruction states: 381,149 equal (628 of them undefined
on both sides), 58,651 known departures and 0 others; the clock totals agree
in all 433,675 states both sides ran. All 12,800 interrupt-entry states are
equal.

| Opcodes | States | Difference |
|---|---|---|
| Flags ares marks `Undefined`: H of 32-bit ADD/ADC/SUB/SBC/CP, V of 32-bit AND/OR/XOR and of 32-bit shifts and rotates, S and V of BIT and TSET, H of CCF and ZCF | 39,271 | ares writes 0; the model keeps the flag, as decided for every undefined flag |
| TSET (Z), DIV and DIVS (V) | 11,807 | the data book's Z is the complement of the tested bit and DIV/DIVS set V when the quotient does not fit or the divisor is 0; ares sets Z to the bit, and V when the divisor is 0 or the remainder does not fit |
| LDI..CPDR (`8x/9x 10`-`17`) with a prefix other than `(XDE)`/`(XIX)` for LDI..LDDR or `(r32)` for CPI..CPDR | 5,280 | the data book does not encode them and the model calls them undefined; ares runs them on the registers of its own operand decode |
| ANDCF..STCF A,(mem) with bit 3 of A set | 1,102 | not a data book case: the lifter cannot make a bus access under a run-time condition, so the template always reads the byte (and STCF writes it back unchanged); ares makes no access. Registers, flags and clocks agree |
| LDIR..CPDR (`8x/9x 11`, `13`, `15`, `17`) | 720 | same total; ares charges its final 2 (4 for CPDR) states before the first round, the model after the last, so the access clocks differ by that much |
| Interrupts during LDIR and LDDR | 0 | the data book samples interrupt requests after every item LDIR and LDDR load, so the model takes an interrupt between rounds and returns to the repeat; ares takes none inside a repeat. The stepper runs one instruction with no interrupt request, so no state shows it; the NGP parity run does (`ngp/README.md`) |
| Interrupts during CPIR and CPDR | 0 | not a data book case: the book says nothing about interrupts inside CPIR and CPDR. The model treats them like LDIR and LDDR; this is our inference, not hardware-confirmed, and may be wrong |
| LDC with a control-register code not aligned to the operand size | 216 | the model calls it undefined; ares clears the low bit of the code and uses what that names |
| STCF A,r and STCF A,(mem) with A at least the operand width (byte: bit 3 of A clear) | 156 | ares sets bit A, outside the operand, so nothing changes; the model takes the bit number from the low 3 (byte) or 4 (word) bits of A, as for the other carry ops |
| MDEC1/2/4 | 92 | the data book's modulus test (`(r & n) == 0`); ares tests `(r & n) == n` |
| LDC byte code `0x2E` | 6 | ares maps it to byte 3 of DMAM3, as it does `0x2F`; the model to byte 2 |
| DIVS of 0x80000000 by -1 (word page) | 1 | ares divides on the host and traps; no result to compare |

1,000 states (`tlcs900h-gen.py -n 1 --seed 7`, every 11th line) run in about
0.3 s.

## V30MZ oracle (v30mz-step)

`v30mz-step` runs one instruction of the V30MZ core of ares (with its
prefixes; one round of a repeated string instruction), or takes one
interrupt, per input line, over a flat 1 MiB memory and a port space that
log every byte access, so the templates of `relift-cpu-x86-v30mz` can be
compared with an independent implementation on random states.
`build-step.sh` builds it next to the others into `<cache>/bin/v30mz-step`;
`v30mz-step.cpp` and `v30mz-gen.py` are MIT. Before each step the harness
fills ares' 16-byte prefetch queue from the code bytes, so no prefetch
stalls the step and code reads are left out of the log.

    python3 -I check/oracle/ares/v30mz-gen.py [-n N] [--seed S] \
        [--ops OP[,OP...]] [--prefix] [--irq] [--list] > in.jsonl
    v30mz-step < in.jsonl > out.jsonl

### Input

One JSON object per line: `name`; `regs` with `AX` `CX` `DX` `BX` `SP`
`BP` `SI` `DI` `ES` `CS` `SS` `DS` `IP` `PSW` and `HALT` (missing ones are
0); `mem` as `[[address, byte], ...]`, other bytes and every port read as
the hash of `fill_seed`; and the bus as `mem_width` and `io_width` (1 or
2 bytes) and `mem_speed` and `io_speed` (clocks per access), default a
16-bit bus at 1 clock. A line with `"irq": N` takes maskable interrupt N
instead of running an instruction.

### Output

One JSON object per input line: `name`, `cs0` and `ip0`, `final` (the
registers as in `regs`), `cycles` (every clock ares' `step` was given),
`steps`, `repeat` (1 when a repeated string instruction goes on), `bus`
(every data access in order as `[address, 1, value, kind, clock]`, kind
`r` `w` for memory and `i` `o` for ports, clock the cycles counted when it
happened) and `mem` (every byte written).

### Comparing with the lifter

    relift-check --oracle ares-v30mz run [N [SEED]] [--bin FILE] [--all] [--mutate [flip-const|drop-set]]
    relift-check --oracle ares-v30mz rand N SEED [--irq] > in.jsonl
    v30mz-step < in.jsonl > out.jsonl
    relift-check --oracle ares-v30mz compare in.jsonl out.jsonl

`run` writes N random states (default 20, seed 31) per form: every opcode
byte alone, and under a segment override, LOCK and repeat prefixes the
opcodes they change (the repeat prefixes only with string instructions,
which then start with CX from 0 to 4). A third of the states run on an
8-bit or two-clock memory or port bus. Then N states per interrupt
vector. The binary is `--bin`, `RELIFT_ARES_V30MZ` or
`~/.cache/relift/ares-oracle/bin/v30mz-step`.

Each state is lifted with the V30MZ templates (the `x86-16.sail` base with
the `v30mz.sail` overlay) and run on the IR interpreter, its taken half
too where it has one. The comparison takes every register, the PSW, the
next CS:IP, whether the repeat goes on, HALT, every memory and port access
in order with address, value, kind and clock, the bytes written and the
clock total.

### Results

With `run 20 31`: 10,400 instruction states, 10,400 equal, 0 known
departures, 0 others; the clock totals agree in all of them. All 5,120
interrupt-entry states are equal. There is no known departure: the model
follows ares wherever ares departs from the 8086 and 80186 manuals (the
V30MZ quirks listed in `cpus/x86/v30mz/README.md`), so the table of
departures is empty.

| Opcodes | States | Difference |
|---|---|---|
| none | 0 | |

## YM2612

`ym2612-step` (built by `build-step.sh`) runs ares' YM2612 from a script of
port writes; `ym2612-compare.py --ares ym2612-step --relift
<BUILD>/genesis_ym2612_script` compares relift's `runtime/guests/genesis/ym2612.c`
with it sample by sample on random scripts. `--log DIR` instead replays the
YM2612 writes a whole-machine run of sega-oracle logged (`--ym-log`) and
compares with the samples ares made there.
