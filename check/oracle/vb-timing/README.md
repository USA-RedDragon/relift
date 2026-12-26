# Virtual Boy timing cart

A synthetic cartridge (no game data, MIT like the rest of relift) that
measures the clocks relift's V810 timing takes from no document, so a
console can settle them. Three charges in `cpus/v810/timing.tsv` and
`docs/coverage/vb/notes.tsv` are marked "source: Mednafen accurate,
unverified": the instruction fetch with the instruction cache off, the ROM
and expansion wait clocks for each WCR setting, and the access clocks of
work RAM, VIP memory and the VSU. This cart is how to settle each on
hardware.

## What it does

`relift_vb_formats::synth::timing_hw` builds it. After the 200 us work RAM
needs and its 8 dummy reads, it starts the hardware timer at 0xFFFF,
counting every 20 us (400 CPU clocks at 20 MHz) with no interrupt, then
runs six probes. Each probe sets WCR (and, for the last, CHCW's ICE), reads
the timer's counter, runs 20,000 passes of `ld.b`, `add -1`, `bne` that read
one byte from the probe's address, and reads the counter again:

| probe | reads from | WCR | cache |
|---|---|---|---|
| `rom_wait2` | ROM, 0x07000000 | 0 (2 waits) | off |
| `rom_wait1` | ROM, 0x07000000 | 1 (1 wait) | off |
| `wram` | work RAM, 0x05000000 | 0 | off |
| `vip` | VIP memory, 0x00000000 | 0 | off |
| `vsu` | the VSU, 0x01000000 | 0 | off |
| `rom_cached` | ROM, 0x07000000 | 0 | on |

The loop's code runs from ROM in every probe, so a ROM wait shows in its
fetches as well as in the probe's read.

The counter bytes go to cartridge RAM, one byte in each halfword
(`0x06000000 + 2 * k`) so they land whether the cartridge's RAM sits on
the low byte lane only or on both. Bytes 0 to 3 get `VBT1` once every probe
has run; probe `i` has its counter before (low, high) and after (low, high)
at `k = 4 + 4 * i` to `4 + 4 * i + 3`. Then the cart halts.

## Running it on a console

1. Write the image:

       cargo run -p relift-vb-tools --bin relift-vbrom -- timing-cart vb-timing.vb

2. Put `vb-timing.vb` on a flash cartridge that has battery-backed RAM and
   keeps it in a save file (on the cartridge's SD card or by the
   cartridge's own tool). Run it for a second or more: the screen stays
   blank (the cart draws nothing), and the probes take about 60 ms.
3. Copy the cartridge's save file off and read it:

       cargo run -p relift-vb-tools --bin relift-vbrom -- timing-read vb-timing.sav

   It prints each probe's timer counts and clocks per pass (counts times
   400, over 20,000). A missing `VBT1` means the cart did not finish or the
   save holds something else; both a save with the bytes at even offsets
   and one packed without the gaps are read.

## Reading the result

relift and Mednafen 1.32.1's accurate timing give, per pass:

- 9.0 clocks for every cache-off probe: `ld.b` 5 (2 to fetch its second
  halfword with the cache off, 1, then 2 after a branch), `add` 1, `bne` 3;
- 7.0 for `rom_cached`, where relift charges no fetch (every fetch a hit).

Expect each figure within about 0.05 of a whole number: the reads around the
loop and the counter's phase add up to two counts. Then:

- `rom_wait2` and `rom_wait1` against 9.0 settle the ROM wait clocks
  (relift charges none for either setting) and, with `wram`, the
  fetch charge: if `wram` reads 9.0 the fetch charge holds, and any excess
  of the two ROM probes over `wram` is the wait clocks, larger under WCR 0
  than under WCR 1 if the waits count;
- `wram`, `vip` and `vsu` against each other settle the data access
  clocks (relift charges none): a probe above `wram` adds its excess to
  each read of that memory;
- `rom_cached` against 7.0 shows what the cache's misses cost (relift
  charges none; Mednafen charges line fills and a branch alignment clock,
  20 clocks more on the write-log cart's short loop).

Each figure that differs from relift's belongs in `cpus/v810/timing.tsv`
with the console as its source, replacing the Mednafen row.

## The emulator side

`synth::timing` is the same probe set with short loops, marked by writes
to the VSU's stop register instead of timer reads: `guests/vb/guest`'s
`the_timing_cart_pins_fetch_wait_and_access_clocks` pins relift's ticks,
and `check/oracle/mednafen/vsu-compare.py --timing-relift` compares them
with Mednafen's write log. `the_console_timing_cart_measures_its_probes_with_the_timer`
runs this cart under relift and checks the counts its save file holds.
