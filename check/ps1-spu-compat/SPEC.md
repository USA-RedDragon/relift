# PS1 SPU voice and mixer compatibility contract

## Scope and provenance

* **[H]** [PlayStation Specifications, Sound Processing Unit](https://psx-spx.consoledev.net/soundprocessingunitspu/) (stable edition, prose: *SPU Overview*, *SPU ADPCM Samples*, *SPU ADPCM Pitch*, *SPU Volume and ADSR Generator*, *SPU Voice Flags*, *SPU Noise Generator*, *SPU Control and Status Register*, *SPU Memory Access*). Hardware context: 24 voices at 44.1 kHz, 16-byte sample blocks, loop and key flags, four-point Gaussian filtering using pitch bits 4–11, adjacent-voice modulation, shared noise, ADSR, independent stereo sweeps, CD input and four capture areas. Use the independently supplied signed hardware table `gaussian[512]` (see *4-Point Gaussian Interpolation*).
* **[I]** `runtime/guests/ps1/{ps1.h,ps1_int.h}`: state names, memory sizes and callback contracts.
* **[G]** Everything below is a **gate compatibility requirement**, derived from behavioral probes calling the two public entry points of `.proof/gate.o`, not a claim of hardware accuracy. In particular do not substitute nominal hardware timing, pitch ceiling, IRQ rules, envelope arithmetic or mixing order. Probe names refer to historical C stimuli and callback observers, not files required by the current harness.

## [G] Notation and register map

Hexadecimal register offsets are **bytes** relative to `RL_PS1_SPU_BASE`; `R(x)` is `m->spu.regs[x/2]`. Paired masks use the lower offset for low 16 bits. Voice index `n` runs from 0 to 23; test mask bit `n`. Read signed gain words in two's complement. `sat` clips to −32768…32767; `s16` instead wraps to 16 bits then interprets as signed. All right shifts on signed quantities are arithmetic (round down); `Q(a,b)` means floor of the signed product divided by 32768, **not saturated**. Keep intermediate sums wide. Sound RAM is little-endian, byte addressed modulo 0x80000; ring positions wrap modulo 32.

|Offset (hex)|Use|
|---|---|
|10×n + 0,2,4,6,8,A,C,E (hex stride 10)|voice L/R controls, pitch, start, ADSR1, ADSR2, ENVX, loop register|
|180,182|main L/R controls|
|188/18A,18C/18E|KON, KOFF|
|190/192,194/196,198/19A,19C/19E|pitch modulation, noise selection, reverb send, ENDX|
|1A4,1AA,1AC|IRQ address in eights, control `C`, RAM control|
|1B0,1B2,1B8,1BA|CD L/R gains, main L/R current readbacks|
|200 + 4×n, 202 + 4×n|voice L/R current readbacks|

## [G] Key writes and frame order (`probe`, `states`, `order`, `irq`)

`ps1_spu_key(s,off,value)` only ORs into pending masks. 0x188 adds `value` to `kon_pending` by bitwise OR, 0x18A adds `(value & 255) × 65536` likewise. 0x18C/0x18E do the same to `koff_pending`. Other offsets do nothing. Neither a zero write nor the opposite operation cancels a bit. This function does not store the register.

`ps1_spu_voices_step(m)` makes one frame. Take both pending masks and clear the fields before voice callbacks; advance shared noise once. Process voices in increasing order, including silent, off, held and noise voices. For each: refill/check IRQ; form mono and stereo contributions; advance playback/ADSR unless held; update stereo volumes; apply keys and enable override; expose final ENVX and current volumes before the next voice. After all voices mirror `endx` into both ENDX halves and update main gains/readbacks before CD pop. Capture, reverb and output follow below. Do not increment `steps`, advance scheduler state, edit `statx`, rewrite key registers, or implement output queueing or IRQ masking here.

### Shared noise (`noise`, `timing`, `pitch`, `border`)

Let `h` be C bits 10…13, `b` bits 8…9. Increase `noise_div` by 2 raised to `min(15,h+1)`. If the result has bit 15 set, reset it to **zero**, losing any excess, and add `h == 15 ? 8 : 4+b` to `noise_cnt`. On bit 3 of this sum, retain the low three bits and shift `noise_level` left one within 16 bits, inserting the XOR of 1 and the **previous** bits 15,12,11,10 into bit zero. Otherwise the level holds. The resulting signed level is available immediately to every NON-selected voice. No dependence on voice pitch, key state, mute, or number of users.

### Fetch, loop and IRQ (`fetch`, `edges`, `irq`, `filters`, `anomaly`)

* `addr` is the next byte address. If `avail > 10`, do not fetch or act on flags; still perform the IRQ comparison below with `A = addr − 2` (unsigned subtraction, no RAM mask for this comparison; at addr zero no match).
* Otherwise fetch exactly **four samples**. At a 16-byte boundary only, process the **old** flags first. Bit 0 sets this ENDX bit and redirects to `loop` rounded down to 16 bytes. If bit 1 is clear and NON is clear, also set `env=0, phase=3` immediately, leaving ADSR counter intact. NON prevents only this shutdown, not the jump or ENDX. Do not flush the queue or prediction history. Bit 1 alone does not redirect.
* IRQ comparison for a fetch uses `A` = address after redirection, **before** skipping a header. In either case call `ps1_spu_irq(m)` once if `8 × R(1A4)` equals **either A itself or A rounded down to a 16-byte boundary**. No 8-byte rounding of A, no checking C bit 6 here, no `touch` for decoding. E.g. 0x1008 matches IRQ words 0x200 and 0x201 in separate runs; 0x100A matches only 0x200.
* For a boundary fetch, header byte zero gives low nibble `shift` and high nibble `weight` (retain all four bits each), byte one gives full `flags`. If new flags bit 2 and `!loop_written`, store header byte address into `loop` and address/8 into the loop register; do not set `loop_written`. Skip these two bytes. Mid-block fetches retain latched header state.
* Take the next little-endian halfword and advance `addr` by two, wrapping RAM. Decode from least to most significant nibble. A signed nibble `d` contributes `(4096 × d) >> shift` for shift 0…12, otherwise **−128 for negative d, zero otherwise**. Predictor coefficient pairs by weight 0…4 are (0,0), (60,0), (115,−52), (98,−55), (122,−60); all others (0,0). Add `floor(old × first / 64)` and `floor(older × second / 64)` **separately** to the nibble contribution, then saturate once. Per sample move old into older, result into old and into `ring[wpos]`, advance wpos. Increase avail by four total.

### Current signal and playback (`pitch`, `corner`, `anomaly`, `order`)

For ADPCM take the four consecutive ring entries **starting at rpos**, including newly fetched samples. For `i = (counter >> 4) & 255` their respective Gaussian indices are `255−i, 511−i, 256+i, i`. Sum the four signed products first, then arithmetic shift by 15 once. At i=0 the weights in this order are 4807, 22963, 4871, −1. NON replaces the result with signed noise but does not stop the decoder.

Mono is `Q(signal,env)` using the **current** envelope before its tick; do not truncate +32768 to signed 16 here. This is the source for capture and modulation, independent of stereo volume, phase and mute. Each side contributes `Q(mono,vol[side])` with the **old** voice volume, even in direct mode. Accumulate into dry and, if send enabled, also wet. No per-voice clipping.

When `hold` is nonzero decrement it, skipping both pitch consumption and ADSR but **not** signal production, fetch, stereo sweeps, or keys. Otherwise:

* With PMON clear or n=0, use unsigned pitch. With PMON set and n>0, use the **low 16 bits** of `Q(s16(pitch),32768 + preceding voice mono)` interpreted unsigned. Cap either result at **0x3FFF**. Add to `counter`; retain the low 12 bits, advance `rpos` and subtract from `avail` by the whole-sample carry (sum >> 12). Do not test for silence or freeze at zero envelope.
* Tick ADSR as below.

### Post-sample keys (`states`, `order`, `detail`, `anomaly`, `border`)

KOFF if phase is not 4 sets phase 3 and resets `adsr.counter` even if already releasing. If the ADSR tick just reached 4, KOFF does nothing. KON wins ties: clear this ENDX bit, set `addr` to `8 × start` rounded down to 16 bytes, `phase=0`, `hold=4`. Zero `env`, `adsr.counter`, `counter`, `old`, `older`, `flags`, `rpos`, `wpos`, `avail` and `loop_written`. Preserve the ring array, `loop`, loop register, `shift`, `weight` and stereo sweep state as they stand after this frame's work. No start-address fetch until the next frame. Finally if C bit 15 is clear force `phase=3, env=0` **without** resetting ADSR counter or hold. Publish final env as a halfword to ENVX. Thus disabling does not suppress the current signal or bypass processing.

## [G] Gain engines (`adsr`, `sweep`, `rates`, `detail`, `border`)

All tick sources below share these arithmetic rules but have separate 32-bit counters: one ADSR and two volume counters per voice, two main volume counters. Each level is signed. Denote the shift by `s`, step selector by `k`, decrease by `D`, phase inversion by `I`, and exponential mode by `X`. A seven-bit rate has `s = rate >> 2` and `k = rate & 3`. A frozen rate does **nothing** to counter or level, including no clamping.

* Base increment of the counter is `2^max(0,26−s)` limited to 32768. Base signed level delta is `(D XOR I ? k−8 : 7−k) × 2^max(0,11−s)`.
* Exponential **increase** with both bits 14 and 13 of the level set (24576…32767 **or** −8192…−1) is slower. At s≤9 divide delta by four; at s=10 halve both delta and counter increment; at s≥11 quarter only the counter increment. Never let counter increment fall below one for an unfrozen rate. Exponential **decrease** instead replaces delta by `Q(delta,current level)`; inversion still matters.
* Add increment to counter. If bit 15 of the new counter is clear, leave the level unchanged. Otherwise reset counter to **zero**, discarding excess, and take `sat(level+delta)`. For a decrease only, further restrict this result to nonnegative if not inverted, or nonpositive if inverted. A level at its limit does not stall the counter.

### ADSR

Use the voice's `env` field, not the ENVX register as input. ADSR never inverts. Let A=ADSR1 and B=ADSR2. A frame with no hold and phase in 0…3 ticks **one** rate:

|phase|rate or shift|decrease|exponential|frozen when|
|---|---|---|---|---|
|0 attack|rate A[14:8]|no|A15|rate 127|
|1 decay|s=A[7:4], k=0|yes|yes|never|
|2 sustain|rate B[12:6]|B14|B15|rate 127|
|3 release|s=B[4:0], k=0|yes|B5|s=31|

**Before** selecting that rate, an attacking voice already at 32767 enters decay and uses decay this very tick. Reaching 32767 during attack does not immediately change phase. **After** the tick (even with a frozen or non-firing counter), decay goes to sustain if `env < 2048 × (1 + (A & 15))` (strict, signed; threshold can be 32768). Release goes to phase 4 if env equals zero. No automatic phase change resets the counter. Phase 4 does not tick, and does not by itself zero a level. Sustain remains sustain even at zero.

### Volume and main sweeps

A direct control word (bit 15 clear) sets level to `s16(2 × word)` and leaves its counter untouched. Otherwise tick with seven-bit rate from bits 6…0 (127 freezes), D=bit 13, I=bit 12, X=bit 14; ignore bits 11…7. Update both sides every frame. Mirror new signed levels as halfwords at their current readback offsets. Voice levels affect the **next** frame; main levels affect **this** frame.

## [G] Mixer and callbacks (`mix`, `timing`, `corner`, `order`, `irq`)

1. Start with the signed dry and wet voice sums. If C bit 14 is clear discard **both** voice sums, but not capture samples or previous-voice modulation. Bit 15 is not a mixer mute.
2. Call `ps1_cdaudio_pop(m,&l,&r)` once even if CD disabled. Use the two samples regardless of the boolean return (`cdreturn`); the [I] helper owns XA/CD-DA selection, ATV, muting and silence on underflow. Capture the returned channels **before** SPU gain. If C bit 0 is set, add `Q(channel,s16(CD gain))` to the corresponding dry sum and, only if C bit 2 is also set, to wet. No expansion-port source. Do not saturate the wet sums.
3. Independently of enable, mute and routing, write four little-endian low halfwords at byte addresses `base + 2 × capture_pos`, in this order: base 0 CD left, 0x400 CD right, 0x800 voice **1** mono, 0xC00 voice **3** mono. If `R(1AC) & 0xC` is nonzero, call `ps1_spu_touch(m,address)` for each after storing. Advance capture_pos once modulo 512; no STATX update here.
4. Call `ps1_spu_reverb_step(m,wetL,wetR,&returnL,&returnR)` unconditionally including when C bit 7 is clear. The external helper owns filtering, addressing, enable behavior and effect gains. Per channel the final sample is `sat(Q(sat(sat(dry) + return), new main level))`. In particular clip dry **after CD but before adding reverb**, clip again before applying the new main gain, and guard the −32768 × −32768 case. Call `ps1_spu_output(&m->spu,left,right)` once, last.

## [G] Trace landmarks

The historical probes used stubbed IRQ, RAM touch, CD, reverb and output callbacks. The paired implementation comparison now lives in `check/ps1-spu-compat/check.sh`.

Cross-checks of the formulas against the emitted measurements: `sweep_grid` (all 128 rates × 8 modes × 4 initial states), `adsr_grid` (800 states), `noise_grid` (700 states), `decode_grid` (768 halfwords across all header combinations), `rounding` (256 fractional indices, impulse and mixed-sign samples), `modulation` (600 cases across voices 1–23), and `mix_grid` (460 signed stereo-path left-channel cases). These probe programs print observations, not pass/fail decisions.

* `probe.c`: with control C=0xC000, SSA=0x201, pitch=0x1000, zero ADSR words and pending KON bit 0, the first frame ends at addr 0x1000, hold 4, avail 0. The following four frames end with avail 4,8,12,12; then avail 11, rpos 1 and env 14336. The old voice still contributed during the KON frame.
* `pitch.c`: pitch 0x8000 with preceding mono 32766 advances by 2 after signed multiply and wrap. Four constant +1 samples at fraction zero interpolate to zero, four −1 to −1.
* `timing.c`: dry 50288 plus CD −30000, reverb −31000 and main 16384 gives −5356; changing CD to +29999 gives 883. This distinguishes the saturation boundaries.
