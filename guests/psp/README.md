# PSP guest

What exists, in detail (the one-line state is in STATE.md):

relift-psp-formats reads decrypted EBOOT.PBP containers, PARAM.SFO, ELF and PRX modules (module info, exports and imports by NID, both relocation encodings with apply into a flat buffer), and UMD ISO 9660 images or extracted trees behind one API; ~PSP and ~SCE files are rejected by name. Compressed-relocation addends 0x08/0x18 and the X_HI16/X_J26/X_JAL26 part-2 types are reported as unsupported.

relift-psp (`guest/`) lifts one decrypted ELF or PRX module ahead of time: a PRX is relocated at 0x08804000 (an ET_EXEC keeps its addresses), discovery over the Allegrex integer profile starts from the entry, the exports, every `jal`/`jalr` return, code pointers in data, `lui`+low-half built addresses and jump tables, and every import stub becomes an HLE call site (`rl_psp_hle` with a stable `RL_PSP_HLE_*` id resolved at lift time from `hle::KNOWN`; an import not served stops with a report naming library and NID). The module's import table is emitted as `psp_imports.c`. `Program::load` returns a stop report naming the file for ~PSP/~SCE input.

Runtime: `runtime/cpus/allegrex` (context, dispatch, run loop) and `runtime/guests/psp` (scratchpad, VRAM and RAM as plain memory at physical addresses, the 0x1FFFFFFF mask folding kernel and uncached mirrors; HLE: sceKernelExitGame, sceKernelExitGameWithStatus, sceIoWrite on fd 1/2, sceKernelStdout/Stderr, sceKernelCreateCallback, sceKernelRegisterExitCallback; sceKernelSleepThread(CB) stops, since there is one thread).

Verified: `tests/run.rs` lifts `tests/data/hello.prx` (own MIT fixture, pspdev psp-gcc 15.2), builds it with zig cc and the runtime, and checks stdout byte for byte and exit status 7.

Not yet: FPU and VFPU (the profile decodes them as reserved), threads and the scheduler, callbacks run by the runtime, sceIo files, Kprintf, display/ctrl/GE/audio, PRX modules loaded at run time (bound by hash like Switch NROs), PBP input in `Program::load`, the relift CLI, the ctx_layout check of `RL_ALLEGREX_SLOTS` against the profile's register file (cpus/mips/tests is another lane's).

## Library choices

| Need | Choice | License |
| --- | --- | --- |
| Generic ELF32 headers, program and section headers (read-only) | `object` 0.40.0 (`elf`, `read_core`, `std`) | MIT OR Apache-2.0 |
| ISO 9660 | Own small reader in `formats/src/iso.rs` (both-endian directory records, same layout logic as the PS1 disc reader in `relift/src/ps1/disc.rs`); no ISO crate fitted a seekable-reader plus extracted-tree API | MIT (this repository) |
| PSP module info, export and import stub tables, relocation sections `0x700000A0` and program header `0x700000A1`, PBP, SFO, `~PSP`/`~SCE` detection | Hand-written from public facts: pspsdk headers (BSD), PSP developer wiki, prxtool (AFL-2.0, facts only) | n/a |

No emulator source was read; PPSSPP (GPL) was never consulted.
