# Pokémon Mini timer, interrupt, PRC, LCD, sound and port oracle (PokeMini)

Checks `runtime/guests/pokemini` (the interrupt controller, the timers,
the register file, the PRC, the LCD controller, the sound device, the keys,
shock and battery sensors and the I/O port with its EEPROM) against PokeMini, the GPL-3.0 reference emulator, which
is built unmodified as a separate program that nothing in relift links.
Only facts are taken from it.

    check/oracle/pokemini/build.sh POKEMINI_SRC OUT
    check/oracle/pokemini/run.sh OUT WORK | python3 -I check/oracle/pokemini/summary.py

`POKEMINI_SRC` is a checkout of https://github.com/libretro/PokeMini at
commit 132111b76343559860532a1ccc094f93f1ed5650; `build.sh` checks every
file it compiles against `sources.txt` (sha256). `Hardware.c` is compiled
with its three bus hooks renamed by `-D` so `harness.c` (MIT) can wrap them;
no PokeMini file is changed. PokeMini runs with its own FreeBIOS.

- `gen.py` writes the 175 synthetic homebrew-style programs (no retail data),
  45 for the timers and interrupts:
  timers 1-3 in 8- and 16-bit modes at every oscillator 1 prescaler and
  several oscillator 2 ones, timer 3's pivot at several values, the 256 Hz
  timer, the second counter, every register's read mask, open bus, rescale,
  enable and mode changes inside handlers, and the priority rule with equal
  and unequal levels. Each samples its registers into RAM in a loop while
  its handlers clear their flags.
- `harness.c` runs one instruction at a time, then PokeMini's timers one
  clock at a time, and records every register access, every flag a device
  raises and every interrupt the CPU takes, with its clock.
- `compare.c` replays the accesses against relift's machine at the same
  clocks: it compares every read, raises every oracle flag in relift's
  controller (so the controller is checked alone) and pairs the flags
  relift's timers raise with the oracle's (so the timers are checked alone).
  Modes: `exact` (the hardware rules), `oracle-rates` (PokeMini's
  approximate rates), `oracle` (also PokeMini's period rule).
  And 47 video programs: frame copy at every rate, the map in all four
  sizes at in-range and out-of-range scrolls, invert, scroll changes in
  the frame interrupt, sprites with every flag (three layouts), map plus
  sprites, render without copy, rate changes in handlers, stages enabled
  during their own count, every PRC register's read mask, direct LCD
  writes (all nine pages, the column limit), data reads, read-modify-write,
  and every LCD command against a copied frame: start line, reverse scan,
  both, reverse display, all points on, ADC, bias, display off, power
  control off, reset, the static indicator, contrast through $20FF, the
  contrast query, power-on contrast, a contrast sweep and a grey made by
  blinking copies.
- With `video`, `harness.c` also records the CPU's RAM writes, the stall
  (honoured as PokeMini's frame loop does), each copied frame buffer, each
  panel refresh and the display RAM at the end; `compare.c` replays the RAM
  writes and compares PRC and LCD reads, PRC interrupt clocks, every copy's
  $300 bytes, every refresh's 96 x 64 luminances pixel by pixel, stall ends
  and the display RAM. Extra mode `oracle-lcd=RULES` turns PokeMini's LCD
  rules on one by one (`PM_LCD_PM_*` in `lcd.h`) to size each departure.
  And 55 sound programs: every AUD_VOL value 0-7, every AUD_CTRL value
  1-7, 19 preset/pivot pairs in 16-bit mode (pivot 0, 1, mid, preset - 1,
  preset, above preset, $FFFF; presets 0, 1, $7F, $80, $FF, $100, $1234;
  oscillator 1 prescalers 0, 1, 2, 3, 7), 8 in 8-bit mode (high pivot
  below, equal and above the high preset, low pivot bytes that only the
  16-bit compare sees), oscillator 2 in both modes, and changes from
  interrupt handlers: pivot at the underflow and pivot interrupts, volume
  up/down and to 0, mute, timer enable, reset, preset, pivot mid-period,
  prescaler off and on, 8/16-bit mode switch.
- With `sound`, `harness.c` also runs PokeMini's direct PWM engine (piezo
  filter off) every clock and records each sample with its clock;
  `compare.c` compares relift's level at that clock with the sample, and
  relift's box-filtered stream at PokeMini's rate (4000000 x 184969 / 2^24
  = 44100.0 Hz) with PokeMini's samples in order. Extra mode
  `oracle-audio=RULES` turns PokeMini's output rules on one by one
  (`PM_AUDIO_PM_*` in `audio.h`).
  And 28 port programs: every input, port and unknown register's read and
  write mask (all at once and one by one), PokeMini's $53-$55 fall-through,
  every IO_DIR x IO_DATA pattern of 8 x 4, rumble and IR transmitter
  toggled by data and by direction from timer handlers, the IR disable bit,
  key scans with 60 and 70 injected key masks (every key and power, slow and
  fast), key interrupts enabled, partly masked, at priority 0 and flags only,
  shock pulses with and without the interrupt, keys and shocks mixed; and
  the EEPROM bit-banged as a program does it: a byte write, a page write, a
  40-byte page write that wraps, writes at $1FFE and $0000 read across the
  array's wrap, current-address reads, acknowledge polling during the write
  cycle (and a write and a read issued inside it), a foreign control byte
  ($A2, $50) and a read NACKed at once, a read that goes on after a NACK,
  STOPs and STARTs in the middle of bytes, both lines changed by one write,
  and writes with the rumble bit set.
- With `port`, `harness.c` also injects the key and shock events gen.py
  puts in the image at 0x7E00 through PokeMini's `MinxIO_Keypad`, before the
  first instruction at or after each event's clock, and records each event,
  each rumble and IR transmitter change after the write that made it, and
  the 8 KB EEPROM at the end; `compare.c` applies the events to relift's
  machine at the same clocks, pairs the key and shock flags relift raises
  with the oracle's (they are not taken from the oracle), checks every
  rumble and transmitter change and compares the EEPROM byte by byte. Extra
  mode `oracle-eeprom=RULES` turns PokeMini's EEPROM rules on one by one
  (`PM_EEPROM_PM_*` in `eeprom.h`).
- `expected.txt`: program name, image digest prefix, trace sha256.

## Result (45 programs, 2026-12-25)

1,287,233 register reads, 32,784 interrupts taken.

| | reads equal | timer flags | interrupts taken |
|---|---|---|---|
| `oracle` | 1,287,233 / 1,287,233 | all sources but $0A: 118,078 paired, 0 unpaired, all on the same clock | 32,450 equal; 334 differ (below) |
| `exact` | 1,130,495; the rest are timers 1-3 and 256 Hz counts | $05-$09: max 47,255, see below | same |

Interrupt controller: 212,402 register reads, all equal in every mode.
Second counter: 375,778 reads, open bus 7,838 reads, all equal. The 334 interrupt choices that
differ are PokeMini's, not relift's: 60 because PokeMini picks by group
order and ignores the priority levels of IRQ_PRI1-3 (pm-dev-docs PM_IRQs:
"IRQs are processed by priority first, then by the internal IRQ number"),
274 because PokeMini latches the vector when a flag rises and takes it
after another source of the same level rose (relift asks the controller
when the CPU takes it, as the S1C88 manual's acceptance does).

Timer 3 pivot ($0A), `oracle` mode: 9,760 paired, 7,315 on the same clock,
max error 488 clocks, mean 1.01; 3 only in PokeMini, 1,060 only in relift.
All of them are PokeMini differences from the documentation:

- In 8-bit mode PokeMini compares the 16-bit count with the 16-bit pivot;
  the Timers page says only the high byte against the pivot's high byte
  (programs `t3_8_osc1_*`: 108 + 5 + 1 flags).
- With a pivot of `$xxFF` PokeMini never raises it in 16-bit mode, because
  it compares before the high byte takes the borrow (`t3_16_pivot_00ff`,
  `_01ff`: 946 flags).
- After a reset-bit write PokeMini compares against the count before the
  write for one step (`t3_16_pivot_0200`, `t3_8_pivot_high_p2`,
  `t3_mode_switch`: one flag each).

Differences in `exact` mode come from two PokeMini approximations:

- Rates: PokeMini's oscillator 2 prescalers are 2^24/122, /244, ... (not
  32768 Hz / 2^n) and its 256 Hz timer adds 2^24/15625 a clock, so the
  32/8/2/1 Hz flags drift (max 5,963 clocks over 9 s) and oscillator 2
  timers drift by up to 780 clocks.
- Period: a load and every underflow restart PokeMini's prescaler, so a
  period is preset × divider + 1 clocks. In relift a load starts a whole
  prescaler period and an underflow keeps the phase, so a period is
  (preset + 1) × divider, the rule of
  pm-dev-docs PM_Audio (sound frequency = timer frequency / (preset + 1)).
  This is the whole difference of timers 1-3 at oscillator 1 rates (max
  47,255 clocks at prescaler 7 with preset changes, where PokeMini drops
  most of 4096 clocks per period).

## PRC and LCD result (47 video programs, 2026-12-25)

| mode | PRC reads | LCD reads | PRC flags $03/$04 | copies (bytes) | frames (pixels) | display RAM | stall ends |
|---|---|---|---|---|---|---|---|
| `oracle` | 483,208 / 483,208 | 44,546 / 44,546 | 506 paired, 0 unpaired, all on the same clock | 170 / 170 equal (130,560 bytes) | 759 / 759 equal (4,663,296 pixels, max error 0) | 55,836 / 55,836 | 167 paired, error 0 |
| `oracle-rates` | 472,589 | 5,111 | 414 paired (max 111,154, mean 1,308 for $03); 92 $04 only in PokeMini | all equal | 19 differ, 58,400 pixels, max 234 | 1,054 differ | 165 paired, max 1,710, mean 1,689 |
| `exact` | 177,249 | 5,111 | 413 paired ($03 max 110,429, mean 3,805); 93 + 1 unpaired | all equal (bytes); clock max 110,429 | 53 differ, 178,208 pixels, max 234 | 1,054 differ | not comparable: the stages fire at other clocks |

Copies are byte-exact in every mode: the map, sprite and copy stages
follow pm-dev-docs and PokeMini alike. Every other difference is one of
these departures, where relift follows pm-dev-docs PM_PRC or the Epson
SED1565 datasheet (the chip pm-dev-docs LCD_Controller names) and
PokeMini does not; neither has a published hardware recording behind it,
so each id is marked partial in `docs/coverage/pokemini/notes.tsv`:

- Frame length: pm-dev-docs 55,638 clocks (its own timer reading between
  copy interrupts); PokeMini 65 × 2^24 / 19,622 = 55,576.4, 61.6 clocks a
  frame shorter. This is the `exact` vs `oracle-rates` difference (PRC_CNT
  reads, interrupt clocks).
- Stall: pm-dev-docs halts the CPU to count $03 of the next frame (44
  counts with render, 11 with copy only); PokeMini to the frame end in
  32-clock steps: relift's stall ends 1,689 clocks later on average (max
  1,710).
- Power-on divider: PokeMini divides by 2 until PRC_RATE is first written
  while PRC_RATE reads 7 (/8 in pm-dev-docs): 92 extra $04 interrupts, one
  a program, and the divider position after.
- LCD status: datasheet BUSY, ADC, ON/OFF, RESET; PokeMini $40 | on << 5:
  39,418 of 44,546 LCD reads.
- LCD data read: datasheet bus holder; PokeMini's dummy-read rule: 17
  reads.
- Reset command: the datasheet keeps display on, ADC, reverse, all on and
  bias; PokeMini clears them: 2,565 reads, 4 frames (24,576 pixels, max
  234), 1,054 display RAM bytes.
- Reverse common scan with a start line: 3 frames, 9,216 pixels, max 71.
- Power control below 7 blanks the panel (datasheet); PokeMini ignores it:
  3 frames, 9,216 pixels, max 71.
- Static indicator $AD is two bytes (datasheet); one in PokeMini: 4
  frames, 32 pixels, max 24.
- Power-on contrast $20 (datasheet) vs $1F: not observable, the FreeBIOS
  sets $1F before the cartridge runs.

The panel's luminance (the levels of each contrast value and the blend
of the last four refreshes) has no published hardware data and follows
PokeMini's analog output; it matches exactly in `oracle` mode.

## Sound result (55 sound programs, 2026-12-25)

88,225 AUD_CTRL/AUD_VOL reads, all equal in every mode. 347,262 PokeMini
samples.

| mode | output level at PokeMini's sample clocks | PCM at 44100 Hz: equal | max abs error | RMS error |
|---|---|---|---|---|
| `oracle` | 347,262 / 347,262 equal | 309,173 | 30,795 | 2,686.3 |
| `oracle-audio=0x6` (8-bit 16-bit compare off) | 346,871 (max 16,384) | 310,704 | 30,795 | 2,690.0 |
| `oracle-audio=0x5` (preset < 128 rule off) | 340,756 (max 16,384) | 301,019 | 30,795 | 3,429.4 |
| `oracle-audio=0x3` (offset off) | 232,638 (max 16,382) | 232,264 | 31,779 | 5,491.5 |
| `oracle-audio=0x0` (relift's output rules) | 232,097 (max 28,670) | 230,661 | 31,779 | 6,162.3 |
| `exact` (also relift's timers) | 231,824 (max 32,682) | 230,658 | 31,779 | 6,621.8 |

In `oracle` mode relift's level equals PokeMini's at every sample clock,
so the whole PCM difference there is the sampling method: PokeMini takes
one point a sample, relift the exact mean over the sample's 90.7 clocks,
so every sample that holds an edge differs (by up to the full step). That
is the aliasing the box filter removes, not an error of the drive.

Departures, each a partial row of `docs/coverage/pokemini/notes.tsv`
(neither side has a published hardware recording):

- 8-bit mode: relift compares the high count with the pivot's high byte
  (pm-dev-docs Timers), PokeMini the 16-bit count with the 16-bit pivot.
- PokeMini holds the drive high while the 16-bit preset is below 128.
- PokeMini adds pivot x $1FFF / preset (x 0, 1 or 2 by its last unmuted
  volume) to every sample, muted or not; pm-dev-docs gives only the three
  levels.
- The speaker's analog response: no published measurement; relift models
  none, PokeMini's piezo filter (off here) is not a measurement either.

## Port result (28 port programs, 2026-12-26)

397 key masks and 190 shock levels injected; 489,525 port reads, 71,567
keypad/battery reads and 5,607 unknown-register reads over all 175
programs (the FreeBIOS reads $52, $60 and $61 in every program).

| mode | port reads equal | input reads | unknown reads | key/shock flags | rumble / IR TX changes | EEPROM bytes differing |
|---|---|---|---|---|---|---|
| `oracle` | 489,525 / 489,525 | 71,567 / 71,567 | 5,607 / 5,607 | 908 paired, all on the same clock, 0 unpaired | 839 / 839, 1,252 / 1,252 | 0 of 229,376 |
| `exact` (datasheet chip, registers apart) | 485,620 | 71,567 | 5,604 | 908, same clock | 839, 1,252 | 77 |

Each EEPROM rule's share, port programs only (488,937 port reads), with
only that rule relift's (`oracle-eeprom=` the others):

| rule off | port reads differing | EEPROM bytes differing |
|---|---|---|
| none (`0x1f`) | 0 | 0 |
| `PM_EEPROM_PM_NOWAIT` (`0x1e`) | 0 | 0 |
| `PM_EEPROM_PM_ANYCHIP` (`0x1d`) | 16 | 2 |
| `PM_EEPROM_PM_LINEAR` (`0x1b`) | 283 | 75 |
| `PM_EEPROM_PM_PINS` (`0x17`) | 7 | 0 |
| `PM_EEPROM_PM_NONACK` (`0x0f`) | 12 | 0 |
| all (`0x00`) | 666 | 77 |

With every rule off relift's chip refuses 315 polls over 11 write cycles.
NOWAIT alone shows nothing because PokeMini's linear writes start no
write cycle. The register fall-through accounts for 175 of the `exact`
port read differences (one FreeBIOS read of $60 a program) and the 3
unknown-register ones.

Departures, each a partial row of `docs/coverage/pokemini/notes.tsv`
(no published hardware recording on either side): the 24LC64 datasheet's
page buffer and STOP commit, its 5 ms write cycle with acknowledge
polling, its control byte check (A2-A0 = 000), its wired-AND bus, and its
NACK; PokeMini's register fall-through; and, beyond PokeMini, which models
neither, the IR receiver and the cartridge interrupts (unit tests only).
