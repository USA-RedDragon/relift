# cpus/x86/v30mz

The NEC V30MZ frontend (`relift-cpu-x86-v30mz`), the WonderSwan's CPU: the
decoder that takes an instruction's prefix bytes (segment overrides, LOCK,
REP and REPNE) and its opcode byte, and the lifter to `relift-ir`. Every
template is generated from our own Sail model: `sail/x86-16.sail`, the
16-bit x86 base (8086 and 80186 forms, segmented addressing, interrupts)
that other real-mode x86 CPUs share, and `sail/v30mz.sail`, the V30MZ
overlay (its cycle table and quirks), both ported from ares' V30MZ core (ISC, `NOTICE-ares`; `gen/README.md`); the generated
file is committed. It is a variant folder of `cpus/x86` with a build of its
own: it shares nothing with the i386 and x86-64 crate.

State is AX CX DX BX SP BP SI DI, ES CS SS DS, the PSW flags and REP. A
block address is `CS << 16 | IP` and covers the instruction from its first
prefix byte. Each memory access is a one-byte `IoLoad`/`IoStore` at the
20-bit address `segment * 16 + offset` (a word is two, the second at the
offset plus 1 within the segment), placed after the clocks ares counts
before it and followed by the intrinsic `BUS`, which adds the clocks of the
bus there (its width and wait states) in the per-CPU layer. Ports are
`Device` accesses at `PORTS` plus the port, with the intrinsic `PORT`.
Instructions whose taken path of a run-time condition makes bus accesses
(INTO, BOUND, a division error, a repeated string instruction with CX not
0) lift as two blocks, the taken half at the address plus `HALF`; a
repeated string instruction branches back to its first prefix after each
round, with REP set so the next round charges no prefix clocks. The 256
interrupt entries are blocks at `ENTRY` plus the vector. `HLT` calls the
per-CPU layer through the intrinsic `HALT`.

The V30MZ quirks are ares': D8 to DF take a second byte and wait, 9B waits,
0F and 63 to 67 and F1 do nothing, FE runs FF's word forms for its fields
2 to 6, AAM and AAD use their byte (AAM 0 takes INT 0), shift counts are
taken mod 32 and field 6 of C0/C1/D0-D3 writes 0, MUL and IMUL set P AC Z
S to fixed values, a division that does not fit takes INT 0 and leaves its
operands, PUSH SP pushes the decremented SP and POPA does not load SP.

```sh
cargo test -p relift-cpu-x86-v30mz
```

`census.tsv` counts the opcode bytes and interrupt entries (249 opcode
bytes and 256 entries, every one lifting); the tests lift every opcode with
every ModRM byte and run instructions of each kind on the IR interpreter.
`relift-check --oracle ares-v30mz` compares the templates with ares' core
on random states (`check/oracle/ares/README.md`): 10,400 instruction states
and 5,120 interrupt-entry states, all equal.
