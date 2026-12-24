# cpus/tlcs900h

The Toshiba TLCS-900/H frontend (`relift-cpu-tlcs900h`): the decoder that
picks an instruction's template (the base page, a source-memory, register or
destination-memory page by operand size, and on the memory pages the
addressing mode of the first byte) and the lifter to `relift-ir`. Every
template is generated from our own Sail model `sail/tlcs900h.sail`
(`gen/README.md`); the generated file is committed.

State is the live register bank (`xwa` to `xhl`, the bank RFP selects), the
four stored banks, XIX XIY XIZ XSP, SR (IFF, RFP, the flags) with F', the
micro-DMA registers DMAS, DMAD and DMAM 0 to 3 and INTNEST. Each memory
access is an `IoLoad`/`IoStore` of the operand's width (1, 2 or 4 bytes,
little-endian) on the 24-bit bus, placed after the clocks ares counts before
it, so a device sees the cycle of every access. An instruction on a memory
page runs two templates in one block: its addressing mode's (keyed by the
first byte), which gives the operand address, then its opcode's. A
conditional `CALL` or `RET` lifts as two blocks (the taken half at the
address plus `HALF`); `SWI` is an instruction and the 64 interrupt entries
(vector `4n`, through the table at 0xFFFF00) are blocks at `ENTRY` plus `n`.
`LDIR`, `LDDR`, `CPIR` and `CPDR` branch back to themselves while they
repeat. `HALT` calls the per-CPU layer through the intrinsic `HALT` names,
and the instructions that set IFF call `IFF`. Micro-DMA itself is the
runtime's. An opcode the model leaves undefined fails to lift.

```sh
cargo test -p relift-cpu-tlcs900h
```

`census.tsv` counts the defined opcodes of each page (1469 of the 1929
opcode bytes, every one lifting); the tests lift every template with every
addressing mode and run instructions of each kind on the IR interpreter. No
oracle has checked the model yet.
