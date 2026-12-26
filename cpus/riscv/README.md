# relift-cpu-riscv

The RISC-V frontend: the decode table and lifting templates generated from
the official Sail RISC-V model (riscv/sail-riscv 0.17.1, BSD-2-Clause, see
`NOTICE-sail-riscv`) by `gen` (see `gen/README.md`), on the shared Sail
frontend `core/sail`. No decoder or semantics are written by hand.

Profiles (`Profile`): `rv64i_m` and `rv32i_m`, RV64I and RV32I with M,
Zicsr and Zifencei on a user-mode hart (a hart with U and S modes, Sv39 or
Sv32 paging and the counters, as Linux runs programs). One table serves
both; each row names its profiles. `census.tsv` counts the rows of each
profile and how many have a template.

Registers (`src/regs.rs`): `x0` to `x31` of XLEN bits, `x0` reading 0 and
never written. The PC is the block's exit. Memory is little-endian.

Lifting (`src/lift`): a block is one instruction. Loads and stores are
plain IR accesses of the address the model computes (the host maps guest
memory). An exception the model raises on every path ends the block with
`Flow::Trap(cause)`: ECALL (cause 8, resuming at the next instruction),
EBREAK (3) and the illegal instruction exception (2). One raised only for
some register values (a JALR target that is not 4-byte aligned) is a guard
with code `rt::EXC_GUARD + cause`. FENCE and FENCE.TSO are IR fences,
FENCE.I the intrinsic `riscv_fence_i`, and the CSRs are the runtime's
(`riscv_csr_read`, `riscv_csr_write`); a user-mode hart has `cycle`,
`time` and `instret` (and their high halves on RV32), and any other CSR
access is the model's illegal instruction exception.

## The privileged model

The model's privileged architecture is loaded whole: the generator reads
every model file, so the machine and supervisor CSRs, `mstatus`, the trap
logic and the instructions MRET, SRET, WFI and SFENCE.VMA stay reachable.
In the user profiles they are what the model makes of them at `User`
privilege: MRET, SRET, WFI and SFENCE.VMA and CSR accesses to machine and
supervisor CSRs raise the illegal instruction exception, generated from
the model, in the `privileged` and `csr` template classes.

An M-mode profile (an RV32IMC firmware hart such as the ESP32-C3's) is a
new `Profile` on the same generator: its entry in `gen/src/profile.rs`
with `privilege: "Machine"` and its extensions, an overlay
`gen/<module>.sail`, and cuts in `gen/src/cut.rs` for what a firmware
runtime owns (the machine CSRs it keeps as state, `mstatus` effects of
MRET, WFI as an intrinsic, the trap vector). The compressed instructions
come from the model's `encdec_compressed` mapping as a 16-bit decode group.

## Next classes

A (`amo`, from `extensions/A`), F and D (`fp`, from `extensions/FD`, with
the IR's IEEE operations through a cut of the model's softfloat interface)
and C (`encdec_compressed`) are added as more classes in
`gen/src/profile.rs`; each constructor lists its class there, and rows of
constructors no class takes are not written.

## Tests

`tests/lift.rs` has known answers per class on the IR interpreter;
`tests/census.rs` keeps `census.tsv` current; `tests/qemu/rv.py` runs random
cases of every `int`, `mul`, `ldst`, `branch` and fence encoding under the
unmodified `qemu-riscv64` and `qemu-riscv32` and compares the lifted IR's
registers, memory and next PC (`cargo run --example step`), with a
negative control.
