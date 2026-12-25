# SAA1099 oracles

`build.sh [cache]` builds three programs that run the same register script
(`saa-scripts.py`: a register write lands before a numbered sample; one
sample is 256 clocks of 8 MHz, 31,250 Hz) and print one left/right pair per
sample:

- `saasound-step`: the device classes of SAASound (Dave Hooper and Simon
  Owen, BSD-3-Clause, https://github.com/stripwax/SAASound at
  3d92322030d1e5627cbf8295bed1efc872bad6eb, tarball SHA-256
  dc8c9322411e2af47888f837a3a9a446706f344821e5a3a72c6aed59fa260648), built
  unmodified, no oversampling, raw amplifier sums before SAASound's output
  scaling and high-pass filter. SAASound carries a LICENCE file (BSD-3, SHA-256
  dac0fc9adbfe8f559ca4c4447fc605fd9af44e23eeb288416dd895ccef366cd9); the
  GitHub API reports it as NOASSERTION only because of the file name.
- `mame-saa-step`: MAME's `saa1099_device` (BSD-3-Clause, src/devices/sound,
  commit a8572262e93dbc7125d34ba01ce05440044c5beb, hashes in
  `../mame/saa-sources.txt`) through the shim in `../mame/ep/emu.h`.
- `relift-saa-step`: runtime/chips/saa1099.

`run.sh [cache] [NAME...]` runs all three on every script and prints, per
script, samples, differing values (left and right), and the maximum and mean
absolute difference on SAASound's raw scale (one channel at amplitude 15
without envelope is 480). `gen-cases.py` pins SAASound's output as hashes in
runtime/guests/samcoupe/tests/saa_oracle_cases.h, replayed by
`make -C runtime test-samcoupe` (saa_oracle_test.c).

## Authority

The published sources are the Philips SAA1099 data sheets (1984 and 1986;
copies with the TT06 SAA1099 project, github.com/rejunity/tt06-psg-saa1099,
which also holds two real-chip recordings), Dave Hooper's 2018 measurements
of a real chip (Vogons, CMS/GameBlaster emulation thread; summarised in
SAASound's README) and Jepael's recording of a real SAA1099P's noise
generator (Vogons viewtopic.php?f=9&t=51695: an 18-bit Galois shifter,
x^18 + x^11 + x, period 2^18 - 1). SAASound implements those measurements;
MAME's device predates them (Fibonacci noise shift, envelopes on all three
channels of a group, a tone that restarts low, immediate frequency writes).
Where the two differ relift follows SAASound. SimCoupe (GPL-2.0) embeds
SAASound, so it is not an independent SAA oracle.

## Results (2026-12-25)

40 scripts, 1,371,828 samples (2,743,656 values).

| comparison | scripts exact | differing values | max diff | mean diff |
|---|---|---|---|---|
| MAME vs SAASound (relift before: MAME port) | 0 of 40 | 2,161,304 | 2400 | 305.5 |
| relift (MAME port, before) vs MAME | 40 of 40 | 0 | 0.1 (rounding) | 0.04 |
| relift (SAASound port, now) vs SAASound | 40 of 40 | 0 | 0 | 0 |

Per script, relift vs SAASound: 0 differing on each of tone_oct0-7,
tone_f0_o0, tone_f255_o7, six_tones, amp_sweep, noise0-2, noise_from_tone,
tone_and_noise, env_mode0-7, env_mode5_3bit, env_mode3_rev,
env_mode4_3bit_rev, env_ext_mode5, env_ext_mode2_g1, env_no_tone,
env_rewrite, freq_change, octave_then_freq, sync_hold, enable_toggle,
random0-3. MAME vs SAASound differs on every script (e.g. random0 85,824 of
120,000 values, max 1792; six_tones 58,779 of 60,000, max 2400).

Not proven: no hardware recording is compared sample by sample (the TT06
recordings are analogue captures of a CMS card at an unknown clock phase);
the analogue output stage (the chip's current outputs, the SAM's mixer and
filter) is not modelled.
