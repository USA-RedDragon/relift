# Supervision hardware probes

These cartridges run on a real Supervision without a BIOS. The generator contains the source of these original MIT-licensed programs. It produces 70 images and a DMA marker table. No game data or built images are included. None of the five coverage rows is closed by these probes: they produce stimuli, not measurements. In particular `lcd.fields` already covers the digital tone codes and `snd.mix` covers the digital sums; neither proves the optical or electrical response.

```sh
python3 guests/supervision/tools/probes/build.py /tmp/sv-probes > /tmp/sv-dma-markers.tsv
```

Program one `.sv` file at a time into a writable Supervision cartridge that supports 32 KiB. Reset or power cycle between files. Keep the exact file name, model, board/ASIC revision, power supply, clock, and raw captures with the results. Use stock timing on connected glass; nonstandard width runs below are for capture without that glass attached. The TV-Link and replacement panels are not a stock handheld LCD.

## `mem.openbus`

Run `bus.sv` first with nothing held and then hold A or direction during reset. The screen is a 15-row, four-column bit table; read each eight-block cell MSB first (dark is 1, grey is 0). From top the addresses are `$2020 $202F $2030 $2040 $2060 $2120 $3020 $3000 $3FFF $6000 $6020 $6120 $7000 $7FFF $C000`. The CPU also saves the same 60 bytes consecutively at `$0200`. Columns from left: absolute `LDA`; noncrossing `LDA abs,X`; crossing `LDA abs,X` (blank value zero for `$xxFF`); repeat crossing with changed wrong-page sentinel only at `$2030/$6000` (zero on other rows). For those two targets, RAM/VRAM locations `$1F30/$5F00` start as `$A5` and change to `$5A` before the repeated test. `$2020` is the active-low pad control and `$C000` must return `$78`.

Capture CPU/cartridge bus cycles for the loads and initial results stores, including instruction operand and dummy/fixup cycles: the actual 65SC02 bus cycle need not access the wrong page. Compare saved A against the previous driven byte and against pad state. The page-crossing pair distinguishes a data-following latch from fixed bits or a register only if the observed previous driven byte actually changes. Probe genuinely driven pins rather than taking a pulled-up cartridge data line as internal ASIC data. If an apparent alias changes with the pad, follow with a full read-only decode sweep before generalizing mirror boundaries. Capture with LCD/audio DMA off first; if a static pattern is found, check whether it differs when those engines drive their buses.

Trauner and FluBBa tentatively label `$6000` to `$7FFF` unreadable, without returning byte values. Horton describes open bus in the high nibble of the link register, not in either disputed window (sources 1, 2). The MiSTer core implements a last-data latch and a register decode, not a physical trace (source 5).

## `lcd.quirk`

Use `lcd-<width>-<x-scroll>-<y-scroll>-<low|high>.sv`. The VRAM is seeded with the low byte or the upper five bits of its address offset. For each matched capture decode the four LCD data pins in each field using the pixel clock, line latch and polarity/frame boundary; combine the two fields for each packed byte and the matched low/high runs for each 13-bit address. An address probe is preferable where available and necessary if clipping hides a fetch. Keep at least four consecutive field transitions and compare the first two lines in each field.

Start with the `00-00` no-wrap controls at widths `$A0/$C3/$C4/$FF`; read the first-byte addresses of lines 0 and 1. Horton reports wide pitch `$60` on his hinged unit, Trauner and FluBBa give `$60` tentatively, and Celimli specifies `$70`; the MiSTer model is not independent evidence (sources 1, 2, 3, 5). Then run `23-a9` (computed START `$1FB8`) and find which address follows `$1FDF` at fetch index 40 and the first address of line 1. `1f-a9` and `27-a9` shift the crossing by one fetch in opposite directions, and `c3-a9` puts the computed START at `$1FE0` before initial trimming. Report the observed sequence for each width and revision separately: finding wide pitch does not establish the in-line jump or next-line correction.

## `lcd.greys`

Use `greys-0.sv` through `greys-3.sv`. On rotation zero the stripes from left to right have packed codes 0, 1, 2, 3 (bytes `$00/$55/$AA/$FF`). Each subsequent ROM adds one modulo four to the code at every fixed stripe position. At fixed contrast, angle and uniform lighting, measure linear reflectance or calibrated luminance inside each stripe after it settles. Average over both field polarities and across multiple frames. Keep raw data, include dark and light references, and repeat at another contrast setting. Swapping positions distinguishes the tone transfer from uneven illumination or panel uniformity. Report the values by panel/revision and condition, not as an emulator RGB prescription.

Trauner and FluBBa publish scan RGBs `(53,73,42)`, `(42,64,47)`, `(22,42,51)`, `(22,25,32)` labeled “scanned --> too dark.” The scan's illumination, transfer and calibration are not reported. The MiSTer palette's entries match a channel-wise scaling of those numbers, not a second optical measurement. The same technical document's PAL TV-Link values concern the adapter, not the handheld panel. MAME cites a different handheld scan for its disabled green palette and Chris Covell's black-and-white photos for its active palette. Neither source supplies a calibratable raw capture (sources 1, 5, 7).

## `dma.phase`

Run `dma-{on,off}-{16,32}-{0..5}.sv`. Each run writes `$86` to WRAM `$0300`, triggers ROM-to-VRAM DMA from `$E000`, and writes `$79` to `$0301` immediately after the first post-DMA `LDA`. The TSV gives the trigger instruction PC and first post-trigger opcode PC in hex. The source bytes count up from zero and VRAM starts `$FF`. Use the *first* transfer after reset to see the overwrite against that sentinel. The tiny delay before the trigger covers all six clock residues in each length/display matrix; for recurring transfers classify by the measured clock, not by filename alone.

Capture the reference/CPU clock, LCD pixel clock and line boundary, VRAM read/write strobes and cart select/address (including the trigger and resume instruction fetches). Use the last CPU operand fetch and the CPU clock to locate the MMIO write if the ASIC does not expose its bus directly. Record the trigger clock, first and last DMA writes, LCD read edge within the group, and first resumed CPU fetch. Compare each to the control with LCD disabled. The same average cadence can come from free-running reservations or trigger-relative groups. Horton and Celimli disagree about CPU availability at the LCD-owned clock; Celimli's later WaTest includes DMA-time and IRQ/NMI diagnostics, but the archive does not supply an aligned physical trace (sources 2, 3, 4).

## `snd.analog`

Run `sound.sv`. At power-up the cartridge disables ADMA and noise. It loops over left only, then right only. Each channel starts with a full-scale marker, a short silent guard, then 16 steps (0 through 15), then a long silent guard. Each nonzero step is a nominal 1 kHz half-duty square with programmed low code 0 and high code N. Steps are approximately 164 ms, the short guard 82 ms and long guard 409 ms on a 4 MHz board. Zero is the first step even though it extends the guard. The true step count and order can also be verified by the writes to `$2016` (left) and `$2012` (right).

Use a high-impedance probe and DC coupling at the DAC/ASIC output if accessible; Horton identifies ASIC pins 14/15 as left/right on his board, but confirm orientation and revision before probing (source 2). Record low and flat high parts of many cycles at each code with the other channel monitored for leakage and a common ground/reference. Log the contemporaneous supply. Repeat at the headphone jack with a specified load and volume; label that trace as the combined analog path, not the bare DAC. A file recorded through an arbitrary AC-coupled input or a game recording cannot recover DC offset or calibrated step heights. The die image, WaTest's saturation stimulus, and Celimli's digital sum description do not supply a voltage curve (sources 3, 4, 6).

## Verify the stimulus, not the console

`verify.py` runs the original ROMs with the independent Py65 65C02 CPU and checks programmed VRAM, displayed bus-result encoding, DMA register order/phase residues, and the timed stereo level sweep. It does not model the Supervision ASIC and cannot validate any of the five hardware rows. With the [Py65 source checkout](https://github.com/mnaberez/py65/tree/f85723378a852b62d2580aec2eb5d7bd5d4111f6) on `PYTHONPATH`, run:

```sh
PYTHONDONTWRITEBYTECODE=1 PYTHONPATH=/path/to/py65 \
  python3 guests/supervision/tools/probes/verify.py /tmp/sv-probes /tmp/sv-dma-markers.tsv
```

## Sources

1. [Trauner and FluBBa, Supervision Technical Document v0.15](https://github.com/DutchMaker/Supervision-LCD-v2/blob/131aad217f4289a32d1db6b204f2f2375ef34c43/docs/supervision_tech-peter_trauner.txt)
2. [Horton, Supervision Reverse Engineering Notes v4.00](https://github.com/GrenderG/supervision_reveng_notes/blob/master/README.md), Link Port, LCD System, DMA Timing and pin descriptions
3. [Celimli, EQU_WATARA.asm](http://tailchao.com/Wataroo/EQU_WATARA.asm), pin map, LCD Controller, DMA and Audio Overview
4. [Celimli, Wataroo archive](http://tailchao.com/Wataroo/index.php?Extend#Archive), 0.7.1.1 DMA halt correction; [0.8.0.0 archive](http://tailchao.com/Wataroo/Wataroo_v0-8-0-0.zip) contains diagnostic `WaTest.bin` (SHA-256 `dcec1a79c9b5cc9ee8e0d703a2223bf9b9fa078a7b4bdd6b562864bfca62106a`)
5. [SuperVision MiSTer RTL at 1f02b7b](https://github.com/MiSTer-devel/SuperVision_MiSTer/tree/1f02b7b6250ba5f9571f61552f46b3ec5e692cbf), cartridge bus, `rtl/lcd.sv` and `Supervision.sv` palette
6. [Furrtek, KS5360 die and package photographs](https://siliconprawn.org/archive/doku.php?id=furrtek%3Awatara%3Aks5360), no published netlist or measured transfer curve on the index
7. [MAME handheld palette provenance](https://github.com/mamedev/mame/blob/4873b416e7ed574e1823110b8b4ee6a6f8e0afc5/src/mame/svision/svision.cpp#L492-L507); [Covell's account of his handheld](https://chrismcovell.com/Archive/sv.html)
