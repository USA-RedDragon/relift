# Reading the `cdrom/timing` result

The `Remaining Sectors` field measures separate guest waits, not the time
between sector arrivals. In build-158, `cdrom/timing/main.cpp:240–245` waits
for the first INT1 and measures 100 further waits. `common/measure.hpp:25–39`
reads timer 2, checks overflow, restores its mode and leaves the critical
section. It enters another critical section and resets the timer before the
next wait. A pending vertical blank can run during that gap.

## Repeat the measurement

Use the same synthetic bootable test disc and `cdrom/timing/timing.exe` in both
engines. The disc needs data through 00:03:41. Match reads by sector header
from 00:02:16 through 00:03:41; ignore boot reads and the pre-INT1 seek. The
ordinary disc-less suite run does not exercise this measurement.

- Timestamp INT1 at the sector-event deadline in relift, not the next CPU
  synchronization. In Mednafen 1.32.1, record the data-ready event at the end
  of the triggering CD update chunk; accumulate completed frames and use the
  end time of that chunk on the CPU clock.
- Record timer 2 count reads and resets on the CPU clock, plus the enabled
  pending interrupt mask at handler entry. The guest wait is the difference
  between consecutive INT1 deadlines, less the prior timer-read-to-reset gap,
  plus the change in IRQ polling latency. Printed waits also round to
  eight-cycle ticks.

## Historical measurements

Audit row 408 recorded 500 intervals per row. Values below are system cycles;
these are retained measurements, not a new run on the current tree.

| Engine | Speed | INT1 spacing (min = max) | Counter running (mean) | Read to reset (mean) | Gaps with IRQ0 |
|---|---:|---:|---:|---:|---:|
| relift | 1× | 451584 | 451219.000 | 364.918 | 400 |
| Mednafen | 1× | 451584 | 448630.400 | 2953.608 | 400 |
| relift | 2× | 225792 | 225588.714 | 203.338 | 202 |
| Mednafen | 2× | 225792 | 223771.890 | 2020.136 | 201 |

The excluded interval was longer with IRQ0 in both engines. The relift HLE
kernel handles these interrupts directly; Mednafen runs BIOS code. The two
engines disagreed on the guest wait but agreed on sector cadence.

The console capture gives mean waits of 446131.2 and 222288.6 cycles but no
INT1 timestamps, timer reset timestamps or interrupt trace. It cannot separate
CPU, BIOS and drive timing. Keep sector cadence at 75 or 150 Hz; do not retune
it to match these printed waits.
