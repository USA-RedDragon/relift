# GameCube audio: what programs need, and the plan (no audio built yet)

Status 2026-12-07. Plan only. Per the rule that a CPU is a Sail model, the
DSP is `cpus/gcdsp`, a Sail model with a generated lifter; no HLE that
changes behaviour (section 5.2 of `gc-wii-guests.md` has the decision; this
note adds the measured needs and an order of work).

## What runs on the DSP and AI today, measured

Measured on the installed libogc 3.x (`/opt/devkitpro/libogc/lib/cube`) with
`gcdsptool` (devkitPro, installed; GPL, used as an assembler and
disassembler only):

- Every libogc program, GX examples included, contains a 64-word DSP
  program: `_dsp_initcode` (128 bytes, lesson08 at 0x800253C0). It is
  uploaded by `DSP_Init`/`__dsp_bootstrap` through the DSP DMA and run by the
  boot ROM. Its code (disassembled): eight vector words (JMP to 0x10 and
  RTI stubs), `SBCLR #6,3,4,5`, `LRI`, then two `BLOOP`/`LOOP` passes that
  clear IRAM-side data (`ILRRI`, `SRRI`, `LRRI`), a poll of the mailbox
  (`LR @0xfffc; ANDF #0x8000; JLNZ`), then it writes the mail 0x00544348
  (`SI @0xfffc,#0x54; SI @0xfffd,#0x4348`) and `HALT`s. 13 distinct
  instructions: SBCLR, LRI, BLOOP, ILRRI, LOOP, SRRI, LRRI, LR, ANDF, JLNZ,
  SI, HALT, RTI, plus NOP and JMP. Today relift answers this handshake with
  a fixed boot mail after a delay (GAPS.md); that answer is a stand-in, and
  the first thing the DSP model must replace.
- The GX examples need nothing else: no AI, no ARAM, no sound.
  `AUDIO_Init` and the AI DMA are not called by lessons 1-12, 19, acube,
  triangle, texturetest or gxSprites (no `AUDIO_*` symbol in their ELFs).
- A typical homebrew with sound uses one of:
  1. libaesnd (`AESND_*`): `aesnd_dsp_mixer_bin`, 0x3E8 bytes = 500 DSP
     words, a 32-voice mixer (PCM8/PCM16 mono/stereo, ADPCM, 32 kHz/48 kHz
     out, voice callbacks, `AESND_RegisterAudioCallback`), output through
     the AI DMA (`AUDIO_InitDMA`, double-buffered 32-byte-aligned buffers,
     the DMA-done callback refills).
  2. libasnd (`ASND_*`): `asnd_dsp_mixer_bin`, 0x606 bytes = 771 words, a
     16-voice mixer, same AI DMA path. libmodplay, libmad (mp3player) and
     oggplayer sit on ASND or AESND, so every homebrew sound player reduces
     to these two microcodes plus the AI.
  3. Raw AI DMA (`AUDIO_InitDMA` with the program's own PCM buffers) with no
     DSP microcode beyond the init code.
  4. Games ship their own microcodes (AX in the SDK, JAudio in Nintendo
     first-party games, the CARD unlock, the IPL's): the same machine, more
     code, and microcode uploaded at run time from data.
- Instruction census of the two mixers (gcdsptool disassembly): aesnd, 342
  listing lines: LRS 35, SI 34, LRI 23, SRS 22, MRR 19, LRRI 19, JMP 18,
  CALL 18, JEQ 11, CW 9, CLR 9, LR 8, JLNZ 8, RTI 7, RET 7, SRRD 6, SR 6,
  CMPI 6, BLOOP 6, ANDCF 5, XORI 4, SRRI 4, SBSET 4, S16 4, ANDF 4, then
  singles (ASL, ADDI, ADDARN, MULC, MULCMV, LOOP, ILRR, IAR, DECM, ADDAX,
  CLR15, ...). asnd, 498 lines: MRR 62, SR 48, LR 48, JMP 35, LRI 27, CLR 27,
  CALL 24, SI 21, LRIS 20, JEQ 17, LRS 14, CMPI 14, ..., LSL 8, ASR 5, MUL 2,
  MOVP 2, MOVAX 2, ADDAXL 2, IFLZ/IFLE/IFGT (conditional execute), JMPR 2,
  CALLLZ, RETLZ. The two use 72 distinct mnemonics between them, so the model
  must cover the whole ISA (no subset), but the first tests need 13.
- IROM: both mixers CALL 0x8000 and 0x80B5 (two IROM routines each). Those
  two are the only IROM dependence found; they are short routines of the
  boot ROM (coefficient and ADPCM helpers). Nintendo's IROM and COEF ROM are
  copyrighted and are not shipped (section 5.2): the two routines are
  rewritten from their measured behaviour on test inputs and checked against
  Dolphin LLE (which has the ROM dumps) sample for sample; the `COEF` table
  (resampling coefficients) is data to derive the same way.
- DSP I/O registers the mixers touch (data space 0xFFxx): mailboxes
  0xFFFC-0xFFFF (CPU to DSP and back: 99 references in aesnd, 55 in asnd),
  the DMA engine 0xFFC9-0xFFCF and 0xFFFx (IRAM/DRAM <-> main memory/ARAM),
  the ADPCM accelerator 0xFFD3-0xFFDD (ACCAH, ACDAT, address and format
  registers: needed for ADPCM voices), and the AI/DSP interrupt controls. Everything on that list has to be in the model's
  device layer, not the CPU model.

## What the CPU side needs (the AI and DSP interface)

- DSP interface (0xCC005000): DSPMBOX hi/lo both directions with the status
  bit 15, DSP control/status (reset, halt, interrupt assert, DMA status),
  DSP DMA (address, length, control: main memory <-> DSP IRAM/DRAM), ARAM
  DMA (0xCC005020-2A: RAM <-> ARAM 16 MiB), and the DSP, AI and ARAM interrupts into PI's INTSR
  (bit positions from YAGCD when built).
- AI (0xCC006C00): control (play, rate 32/48 kHz, DMA enable, sample
  counter), AI DMA start address, length and enable (32-byte blocks), the
  AIIT interrupt at a programmed sample count, streaming volume registers.
  The AI DMA plays from main memory at the DSP's output rate; relift pulls
  the 32-byte blocks into a host ring at the rate, resamples once to the host
  device in `core/audio` and raises the DMA-done interrupt when a buffer
  ends. Disc streaming audio (DTK, 0xE1 reads) is decoded in the runtime.
- Time: the DSP runs at 81 MHz against the CPU's 486 MHz; its work is
  charged to the guest time base so mailbox waits and DMA completions land
  where the hardware's do (the same cycle-budget rule as the PPC lifter).

## Does a DSP Sail model or spec exist?

- No Sail model of the GameCube DSP exists in this tree (`cpus/` has arm32,
  arm64, mips, ppc, rsp, sm83, x86, z80) and none that I know of upstream.
- Specifications that do exist (facts for writing the model; nothing is
  copied from GPL code):
  - Duddie's 2005 GC DSP documentation and `gcdsptool` (devkitPro
    gamecube-tools): opcode encodings, the extended-opcode slots, register
    names and I/O register map. The tool is installed here and gives
    a disassembly to compare against.
  - The DSP user manual material in Dolphin's `DSP_Doc` and wiki
    (instruction semantics, accumulator sign and overflow rules, the
    stack registers, loop counters and the `ST0-ST3` stacks, the SR flag
    layout).
  - pureikyubu's decoder (CC0) and `Pokechu22/ghidra-gcdsp-lang` (Apache-2.0)
    as encodings in machine-readable form; Dolphin's DSP LLE/JIT behaviour
    and DSPSpy hardware tests as the oracle for the corners (40-bit
    accumulator wrap, `MULX` fraction mode, `M0/M2`, `CLR15/SET15`,
    `SET40/SET16`, `LSL/ASR` by SR-controlled amounts, interrupt vectors).
- So the model is written, as for the RSP: `cpus/gcdsp/sail/*.sail` from the
  encoding table (a generator from the encodings like `cpus/ppc/gen`), the
  C/Rust lifter generated from the Sail, and a mutation run like
  `cpus/ppc/gen/mutate.sh` to show the tests catch changes.

## Order of work (each step has a checkable result)

1. `cpus/gcdsp` decode table and Sail for the 13 instructions of
   `_dsp_initcode`; a test that runs `_dsp_initcode` bytes (from
   `gx/ex/lesson08`) and sees the 0x00544348 mail and HALT, equal to Dolphin
   LLE's DSP log (`DSPLLE` log level) for the same upload.
2. The DSP interface device (mailboxes, control/status, DMA IRAM/DRAM) in the
   C machine and the IR bus; replace the fake boot mail with the ROM's
   behaviour: the ROM's boot is itself a program (IROM, copyrighted), so it
   stays a stand-in until a free boot ROM routine of the same externally
   observable behaviour (the 0x8071FEED mail, the upload by DMA of the first
   microcode and its start at the vector) is written; the stand-in is the
   only HLE and is named in GAPS.md.
3. The rest of the ISA from the encoding table, tested by instruction
   against DSPSpy-style vectors from Dolphin LLE on a gcdsptool-built test
   microcode that exercises every opcode and flag (generated, like the
   PPC's per-instruction vectors).
4. Lift the two libogc mixers ahead of time (they are in `libaesnd.a` and
   `libasnd.a`, so in the DOL), bound by hash at upload; tests: a homebrew
   that plays a generated PCM tone and an ADPCM clip, output compared with
   Dolphin LLE's (`DumpAudio`) sample for sample.
5. AI DMA and the host audio sink (`core/audio`), the AIIT and DMA-done
   interrupts, the sample counter; the same homebrew then plays aloud on
   the host.
6. IROM routines (`0x8000`, `0x80B5`, the ADPCM and resample helpers) from
   measured behaviour, COEF table derived, each checked against Dolphin
   output over random inputs.
7. First-party microcodes (AX, JAudio) and the CARD unlock the same way, then
   any speed-path HLE per microcode hash, enabled only after sample equality
   with the lifted DSP over a test stream.

Open: the DSP clock relation to the CPU for mailbox timing (measure with a
console record or Dolphin's own timing, which is approximate), and the
legality of shipping any IROM-derived data (not planned: rewritten routines
only).
