# Pokémon Mini timer and interrupt oracle (PokeMini)

Checks `runtime/guests/pokemini` (the interrupt controller, the timers and
the register file) against PokeMini, the GPL-3.0 reference emulator, which
is built unmodified as a separate program that nothing in relift links.
Only facts are taken from it.

    check/oracle/pokemini/build.sh POKEMINI_SRC OUT
    check/oracle/pokemini/run.sh OUT WORK | python3 -I check/oracle/pokemini/summary.py

`POKEMINI_SRC` is a checkout of https://github.com/libretro/PokeMini at
commit 132111b76343559860532a1ccc094f93f1ed5650; `build.sh` checks every
file it compiles against `sources.txt` (sha256). `Hardware.c` is compiled
with its three bus hooks renamed by `-D` so `harness.c` (MIT) can wrap them;
no PokeMini file is changed. PokeMini runs with its own FreeBIOS.

- `gen.py` writes the 45 synthetic homebrew-style programs (no retail data):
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
