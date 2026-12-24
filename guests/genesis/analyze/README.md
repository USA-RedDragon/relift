# relift-genesis-analyze

The Mega Drive code discovery (`guests/genesis/README.md` lists what it resolves).

## Coverage against the oracle

Static discovery with no trace, measured against `sega-oracle --system md` (ares 0b928930), 3000 frames of `default-input-md.txt` with `--rand-from 1000 --seed 1 --rand-block 6`. Executed starts are the 68000 instruction addresses in `exec.tsv`; false code is a found start inside an executed instruction at another alignment, or inside the ROM source of a traced DMA. Both ROMs are MIT homebrew release builds, never committed.

| ROM | 68k found | 68k executed found | missed | false code | unresolved sites (executed) | Z80 image vs oracle dump | Z80 executed found |
|---|---:|---:|---:|---:|---:|---|---:|
| battle-4tris (monteslu/retro-homebrew-games build-9) | 16358 | 6856 of 6856 (100%) | 0 | 0 | 29 (1) | boot stub 8192 of 8192 | 8 of 8 |
| ayther-homebrew v0.1.0 | 14827 | 5637 of 6803 (82.9%) | 1166 | 0 | 31 (2) | driver 8192 of 8192 (dump 0005) | 1660 of 1666 |

Callees' writes through their pointer arguments are summarized per function and applied in each caller: into the caller's stack (out-parameters and arrays of locals), RAM, or on up through the caller's own pointer arguments. Object pointers in such arrays reach the calls through their fields, including fields of strided RAM records and fields copied by longs at another alignment.

The ayther misses left are calls through fields of RAM objects whose callback values are copied from ROM records reached only through other object fields, and two executed returns through pushed values the walk does not know (`$00ED04`, `$011774`); every one stays reported at its site. The battle-4tris site `$00DB2A` is a pushed return whose value is unknown on one path. The 6 Z80 misses are instructions whose bytes the driver rewrites at run time beyond the patched variants tried.
