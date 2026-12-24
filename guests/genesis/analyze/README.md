# relift-genesis-analyze

The Mega Drive code discovery (`guests/genesis/README.md` lists what it resolves).

## Coverage against the oracle

Static discovery with no trace, measured against `sega-oracle --system md` (ares 0b928930), 3000 frames of `default-input-md.txt` with `--rand-from 1000 --seed 1 --rand-block 6`. Executed starts are the 68000 instruction addresses in `exec.tsv`; false code is a found start inside an executed instruction at another alignment, or inside the ROM source of a traced DMA. Both ROMs are MIT homebrew release builds, never committed.

| ROM | 68k found | 68k executed found | missed | false code | unresolved sites (executed) | Z80 image vs oracle dump | Z80 executed found |
|---|---:|---:|---:|---:|---:|---|---:|
| battle-4tris (monteslu/retro-homebrew-games build-9) | 16358 | 6856 of 6856 (100%) | 0 | 0 | 28 (0) | boot stub 8192 of 8192 | 8 of 8 |
| ayther-homebrew v0.1.0 | 13567 | 5201 of 6803 (76.4%) | 1602 | 0 | 33 (5) | driver 8192 of 8192 (dump 0005) | 1660 of 1666 |

The ayther misses are one class, stack out-parameters: a caller passes the address of a stack-local array (`pea -$40(a6)`), the callee fills it with object pointers, and the caller later calls through fields of those objects (`movea.l -$40(a6,d0.l),a0`; `jsr (a0)` through `$1e(a0)`, `$22(a0)`, `$2a(a0)`). The walk forgets the locals the callee may write, so the five executed sites `$000604`, `$0008DE`, `$000F14`, `$000F20` and `$00283C` stay unresolved and every function reached only through them is missed. The fix is a callee summary of its writes through pointer arguments. The 6 Z80 misses are instructions whose bytes the driver rewrites at run time beyond the patched variants tried.
