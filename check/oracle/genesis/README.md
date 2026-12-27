# YM2612 `$27` hardware capture

`python3 check/oracle/genesis/ym27-probe.py --phase 0 --operator 0 > ym27.csv`
produces an authored stimulus, not a capture. Drive each CSV row on a genuine
YM2612 with a fixture synchronized to the chip's input clock. The clock column
is in input clock edges from reset assertion; a write or read row specifies
its strobe assertion edge. Use valid bus setup, hold and strobe widths for
that chip. For reset rows, `port` is the new `/IC` level. All writes use the
part-I address or data port; reads sample the part-I status port.

Record the input clock, `/IC`, `/CS`, `/WR`, `/RD`, address and data pins,
plus the raw analog output on the same timebase. Preserve the YM2612 package
marking, input-clock frequency and scope calibration with the trace. Keep
bus turnarounds and BUSY visible; repeat with a slower bus if any write is
rejected. The 12-clock status-poll spacing bounds flag edge detection;
interleave repetitions with shifted read strobes if finer resolution is
needed.

Sweep `--phase 0` through `--phase 143` and `--operator 0` through `3`.
Repeat in non-CSM modes (`--mode 0`, `1`, and `3`), with `--status-disabled`,
and with `--manual` for an independently keyed channel-3 carrier. For the
manually keyed runs, sweep `--tl-offset` around the first overflow (near
3456 input clocks after the load), in addition to the default change well
before the overflow. All cases use a single audible operator and the same
frequency for normal and split-frequency modes.

Measure the clocks from the initial and rearmed `$27` LOAD writes to the
first CSM output for each operator, the duration of that key event, and the
clocks to first and periodic status-bit assertions. The unchanged LOAD
write is a negative control. Status enable must affect the flag without
being confused with the CSM output. Compare the attenuation before and
after the `$4x` write and at the next timer pulse in normal and manually
held CSM runs, using the same analog gain. This separates immediate gain
changes from attenuation applied to the envelope on a timer pulse, and
measures the per-operator sampling aperture. Periods or host PCM by
themselves do not resolve either timing question.

Model reference: Nuked-OPN2 at 335747d describes [LOAD/overflow sequencing][nuked]
separately from [CSM envelope total level][envelope]. The YM3438 model is not
a trace from the target YM2612.

[nuked]: https://github.com/nukeykt/Nuked-OPN2/blob/335747d78cb0abbc3b55b004e62dad9763140115/ym3438.c#L1066-L1172
[envelope]: https://github.com/nukeykt/Nuked-OPN2/blob/335747d78cb0abbc3b55b004e62dad9763140115/ym3438.c#L696-L833
