# PlayStation 2 coverage

What the PlayStation 2 is made of, part by part from its documentation, and how much of each part relift has. Sources for the list: the EE Core User's Manual and EE Core Instruction Set Manual (R5900, COP0, FPU, MMI), the EE User's Manual (DMAC, VIF, GIF, IPU, timers, INTC, SIF), the VU User's Manual (VU0 and VU1, macro and micro mode), the GS User's Manual (registers, primitives, local memory), the IOP's R3000A documentation and the ps2sdk headers (IOP devices, kernel calls). The hardware oracle is ps2autotests (github.com/unknownbrackets/ps2autotests, ISC): 78 test programs, each with the output a console printed.

Status words:

- **checked**: lifted from a Sail model, and the parts ps2autotests covers give the console's output (numbers below).
- **lifted**: lifted from a Sail model, checked by known answers worked from the manuals only.
- **decoded**: the decode table has the encodings; no templates yet.
- **missing**: nothing in relift.

## Summary

| Area | Parts | checked | lifted | decoded | missing |
|---|---|---|---|---|---|
| EE core CPU (R5900): encodings | 395 (383 decoded) | 152 | 156 | 75 | 12 |
| VU micro mode (VU0 and VU1) | 7 | 0 | 0 | 0 | 7 |
| EE devices (memory map, DMAC, VIF, GIF, IPU, timers, INTC, SIF) | 8 | 0 | 0 | 0 | 8 |
| GS | 5 | 0 | 0 | 0 | 5 |
| IOP (R3000A and its devices) | 8 | 0 | 1 (stub) | 0 | 7 |
| Kernels (EE and IOP, HLE) | 3 | 0 | 0 | 0 | 3 |
| ps2autotests programs | 78 | 7 whole, 3 in part: 1,104 result lines equal the console's | | | 68 not run |

The EE core row counts encodings (one per mnemonic or per mnemonic family the decode table names): `checked` are the FPU's 28 and VU0 macro mode's 124 templates, `lifted` the integer class (49) and the MMI (107), `decoded` the load/store, branch and system encodings without templates (23 + 28 + 24), `missing` LQ, SQ and the 10 EE-only COP0 forms. The other rows count the parts in the tables below.

## EE core (R5900)

| Part | Encodings | Model | Status |
|---|---|---|---|
| MIPS III integer: ALU, shifts, 64-bit ops, three-operand MULT/MULTU, DIV/DIVU, MFHI/MTLO family, MOVN/MOVZ | 49 (`int`) | sail-cheri-mips + `cpus/mips/gen/r5900.sail` | lifted: 26 known answers (`cpus/mips/tests/r5900.rs`); ps2autotests `cpu/ee` alu and muldiv not run |
| MMI: parallel arithmetic, saturation, compares, min/max, pack and extend, multiply-add into 128-bit HI/LO, parallel divide, logic, permutes, QFSRV, PLZCW; HI1/LO1, MULT1/DIV1/MADD1, SA | 107 (`mmi`) | `r5900-mmi.sail` (ours) | lifted; ps2autotests `cpu/ee_simd` (6 programs) not run; PMADDW/PMSUBW's last bits open (`.work/design/ps2-ee.md`) |
| Loads and stores: LB..LD, SB..SD, LWL/LWR/SWL/SWR, LDL/LDR/SDL/SDR | 19 (`ldst`) | sail-cheri-mips | decoded |
| LQ and SQ (128-bit) | 2 | to add to `r5900-mmi.sail` | missing (not decoded) |
| Branches and jumps, likely branches | 22 (`branch`) | sail-cheri-mips | decoded |
| SYSCALL, BREAK, traps, SYNC, CACHE, PREF | 18 (`system`) | sail-cheri-mips + `r5900.sail` | decoded |
| COP0: MFC0/MTC0, TLBR/TLBWI/TLBWR/TLBP, ERET | 6 (`system`) | sail-cheri-mips (MIPS III COP0) | decoded; the EE's 48-entry TLB with the scratchpad (S) bit, its Config, Debug and performance-counter registers are missing |
| COP0: EI, DI, BC0F/BC0T/BC0FL/BC0TL, MFPS/MTPS/MFPC/MTPC | 10 | `r5900-cop0.sail` (to write) | missing (not decoded); the debug-register moves (MFBPC and the rest) are not checked against the MFC0/MTC0 decode either |
| FPU (COP1): MFC1/CFC1/MTC1/CTC1, ADD..RSQRT, ADDA/SUBA/MULA/MADD/MSUB/MADDA/MSUBA, MAX/MIN, C.F/EQ/LT/LE, CVT.W.S, CVT.S.W | 28 (`cop1`) | `r5900-fpu.sail` (ours): no Inf/NaN/denormals, ±Fmax and ±0 clamping with O/U, the adder's alignment, the Booth multiplier, the SRT divider and root | checked: every line of ps2autotests `ee_fpu` arithmetic, muldiv, sqrt, compare, convert (901 of 901), fcr (53 of 53 lines), transfer (8 of 20 lines) |
| FPU: BC1F/BC1T/BC1FL/BC1TL, LWC1/SWC1 | 6 (`branch`, `ldst`) | `r5900-fpu.sail` | decoded (ps2autotests `ee_fpu` branch, branchdelay and 12 transfer lines wait for these) |
| VU0 macro mode (COP2): QMFC2/CFC2/QMTC2/CTC2, VIADD/VISUB/VIADDI/VIAND/VIOR, VCALLMS/VCALLMSR, the 48 special-1 and 65 special-2 operations (FMAC with dest masks and MAC/status flags, ACC forms, outer products, ITOF/FTOI, VABS, VCLIPw, VMOVE/VMR32, VU memory forms, VDIV/VSQRT/VRSQRT, VMTIR/VMFIR/VILWR/VISWR, R) | 124 (`cop2`) | `vu.sail` (ours) | checked: ps2autotests `vu0_macro` integer (106 of 106), transfer (22 of 30 lines), `vu/upper/clip` basic cases (14 of 14, as VCLIPw) |
| VU0 macro mode: BC2F/BC2T/BC2FL/BC2TL, LQC2/SQC2 | 6 (`branch`, `ldst`) | `vu.sail` | decoded |
| VU0 interlocks: the I bit of QMFC2/CFC2/QMTC2/CTC2, VCALLMS while VU0 runs | | runtime | missing (the model is cycle-free; the waits are runtime intrinsics) |
| Caches (16 KiB I, 8 KiB D), scratchpad (16 KiB), uncached accelerated space | | runtime | missing |

## VU micro mode (VU0 4 KiB / VU1 16 KiB micro memory)

| Part | Status |
|---|---|
| Upper instructions (FMAC): the macro-mode set plus the micro-only forms (bc, I, Q with ACC) | missing as a profile; the operations exist in `vu.sail` |
| Lower instructions only in micro mode: B, BAL, IBEQ/IBNE/IBLTZ/IBLEZ/IBGTZ/IBGEZ, JR, JALR, IADDIU/ISUBIU, ILW/ISW, LQ/SQ, FCAND/FCOR/FCSET/FCEQ/FCGET, FMAND/FMEQ/FMOR, FSAND/FSEQ/FSOR/FSSET, MFP, WAITP, XGKICK, XITOP, XTOP | missing |
| EFU (VU1 only): EATAN, EATANxy, EATANxz, EEXP, ELENG, ERCPR, ERLENG, ERSADD, ERSQRT, ESADD, ESIN, ESQRT, ESUM | missing |
| The 64-bit pair format: E (end), M, D, T and I (LOI) bits | missing |
| Pipelines: FMAC results 4 cycles late, FDIV 7, EFU, the MAC/status/clip flag pipelines, the VI load delay, the branch delay slot with a branch in it | missing |
| VU1 to GIF (XGKICK, PATH1) | missing |
| Discovery and lifting of microprograms (MPG uploads, CALLMS/MSCAL targets), bound by hash at run time (`.work/design/ps-guests.md` section 4) | missing |

## EE devices

| Part | Status |
|---|---|
| Memory map: 32 MiB RAM, kseg0/kseg1, the TLB-mapped areas, the EE register blocks at 0x10000000, VU memories at 0x11000000 | missing |
| DMAC: 10 channels (VIF0, VIF1, GIF, fromIPU, toIPU, SIF0, SIF1, SIF2, fromSPR, toSPR), normal, chain and interleave modes, stall control, MFIFO, D_STAT/D_PCR interrupts | missing |
| VIF0 and VIF1: the unpack formats (S-32 to V4-5) with mask, mode, STROW/STCOL and write cycles; MPG, MSCAL/MSCALF/MSCNT, FLUSH/FLUSHE/FLUSHA, BASE/OFFSET/ITOP/MARK; VIF1's DIRECT/DIRECTHL and double buffer | missing |
| GIF: PATH1, PATH2, PATH3 with their arbitration and PATH3 masking; PACKED, REGLIST and IMAGE tags | missing |
| IPU: BCLR, IDEC, BDEC, VDEC, FDEC, SETIQ, SETVQ, CSC, PACK, SETTH (MPEG-2 macroblocks) | missing |
| Timers T0 to T3 (gates on HBLANK/VBLANK, compare and overflow interrupts) | missing |
| INTC: 15 sources, INTC_STAT/INTC_MASK | missing |
| SIF: EE-IOP mailboxes (MSCOM, SMCOM, MSFLG, SMFLG) and SIF0/SIF1/SIF2 DMA | missing |

## GS

| Part | Status |
|---|---|
| Privileged registers: PMODE, SMODE1, SMODE2, SRFSH, SYNCH1, SYNCH2, SYNCV, DISPFB1/2, DISPLAY1/2, EXTBUF, EXTDATA, EXTWRITE, BGCOLOR, CSR, IMR, BUSDIR, SIGLBLID (19) | missing |
| General registers: PRIM, RGBAQ, ST, UV, XYZF2/3, XYZ2/3, FOG, TEX0/1/2, CLAMP, XYOFFSET, PRMODECONT, PRMODE, TEXCLUT, SCANMSK, MIPTBP1/2, TEXA, FOGCOL, TEXFLUSH, SCISSOR, ALPHA, DIMX, DTHE, COLCLAMP, TEST, PABE, FBA, FRAME, ZBUF (contexts 1 and 2), BITBLTBUF, TRXPOS, TRXREG, TRXDIR, HWREG, SIGNAL, FINISH, LABEL | missing |
| Primitives: point, line, line strip, triangle, triangle strip, triangle fan, sprite; Gouraud, texture (ST/UV), fog, alpha blending, antialiasing | missing |
| Local memory: 4 MiB in pages and blocks, the PSMCT32/24/16/16S, PSMT8/4/8H/4HL/4HH and PSMZ32/24/16/16S swizzles, CLUT (CSM1/CSM2), host-local and local-local transfers | missing |
| Display: the two read circuits, merge, interlace, video modes | missing |

## IOP

| Part | Status |
|---|---|
| R3000A CPU | lifted on main as a stub (MIPS I decode table and the `int` class, `cpus/mips` profile `r3000a`); the full profile with load delay is on branch `mips-ps` |
| IOP memory map: 2 MiB RAM, scratchpad, the register blocks | missing |
| IOP DMA (the PS1 channels plus SPU2 core 1, DEV9, SIF0/1/2, SIO2 in/out), INTC, the six root counters | missing |
| SIO2: pads and memory cards | missing |
| CDVD: the drive's N and S commands, reads from a decrypted image | missing |
| SPU2: two cores, 48 voices, ADSR, reverb, the 2 MiB sound RAM, core DMA | missing |
| DEV9 (network, hard disk), USB (OHCI), FireWire | missing |
| PS1 mode (the IOP as a PS1) | missing |

## Kernels (high level, no BIOS)

| Part | Status |
|---|---|
| EE kernel calls: threads, semaphores, event flags, alarms, interrupt and DMAC handlers, FlushCache, SifSetDma/SifSetReg, heap and TLB setup, LoadExecPS2, Exit | missing |
| IOP modules the BIOS holds (sysmem, loadcore, intrman, thbase, thsemap, thevent, thmsgbx, vblank, sifman, sifcmd, iomanX, fileio, timrman, dmacman, cdvdman, padman, mcman, libsd) as HLE; IRX files from the disc lifted | missing |
| SIF RPC (sifcmd, the fileio server stdout goes through) | missing |

## ps2autotests

| Group | Programs | Run | Result |
|---|---|---|---|
| `cpu/ee_fpu` | 9 | 7 | arithmetic, muldiv, sqrt, compare, convert: 901 of 901 lines; fcr: 53 of 53 lines; transfer: 8 of 20 lines (lwc1/swc1 not run); branch, branchdelay not run |
| `cpu/vu0_macro` | 2 | 2 | integer: 106 of 106; transfer: 22 of 30 lines (lqc2/sqc2 and the microprogram's TPC not run) |
| `vu/upper` | 1 | 1 | clip: the 14 basic cases (as VCLIPw in macro mode); the 14 multi-case lines need micro mode |
| `cpu/ee` | 6 | 0 | needs `ldst` and `branch` templates |
| `cpu/ee_simd` | 6 | 0 | the MMI templates exist; the replay (as for `ee_fpu`) is not written |
| `cpu/ee_cop0` | 1 | 0 | performance counters missing |
| `cpu/iop` | 7 | 0 | IRX programs: IOP guest missing |
| `vu/lower`, `vu/games` | 6 | 0 | micro mode missing |
| `dma` (dmac, spr, vif) | 11 | 0 | DMAC, VIF missing |
| `gs` | 2 | 0 | GS missing |
| `kernel/ee` | 10 | 0 | EE kernel missing |
| `kernel/iop` | 16 | 0 | IOP kernel missing |
| `memory/ee` | 1 | 0 | memory map missing |

The runs above replay each program's instruction sequences through the lifted templates on the IR interpreter (`cpus/mips/tests/r5900_fpu.rs`, `r5900_vu0.rs`, data in `cpus/mips/tests/data/ps2autotests`). Running the ELF files themselves is the first end-to-end target.

## First end-to-end target

`cpu/ee_fpu/arithmetic.elf` from ps2autotests: a 27,613-word EE program (one segment at 0x100000, entry 0x1000E0) whose 293 output lines a console printed. Its FPU results already match at the instruction level, so a difference in the end-to-end run is in the new parts, not the arithmetic. A static scan of the ELF shows what it needs (`alu.elf` and `vu0_macro/integer.elf` need the same):

1. The R5900's `ldst` (with LQ/SQ), `branch` and `system` templates, and COP0 with EI/DI (the program has 1,475 COP1, 58 MMI, 29 LQ/SQ and 15 COP0 words).
2. An EE guest: the ELF loader, code discovery from the entry, the EE memory map with kseg0/kseg1 and the scratchpad.
3. The EE kernel as HLE: about 25 calls from crt0 and libkernel (heap and thread setup, CreateThread/StartThread/ExitThread, CreateSema/SignalSema/WaitSema, the INTC and DMAC handler calls, FlushCache, the SIF DMA and SIF register calls, Exit).
4. Output: ps2sdk's printf writes through SIF RPC to the IOP's fileio server. relift answers that call on the EE side (an HLE SIF RPC server for fileio's write to stdout), with no IOP program running.

No GS, VU micro mode, DMAC transfer or IOP code runs in it. The same harness then runs the other `cpu/ee*` and `vu0_macro` programs, and the `kernel/ee` group once the kernel's threads are real.