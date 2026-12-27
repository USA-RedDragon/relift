# TeakLite II instruction forms

`teak.sail` adapts the encodings in [Teakra's decoder.h](https://github.com/wwylele/teakra/blob/3d697a18df504f4677b65129d9ab14c7c597e3eb/src/decoder.h) and operand.h (MIT, see LICENSE.teakra). Each constructor number is the zero-based matcher position at that revision, not an architectural opcode. The suffix identifies the visitor, including overloads. Field suffixes are low bit positions, with 16 denoting a second word. The extended mapping concatenates the opcode first, then the extension. Rejected operand values are excluded by enumerating the legal values of that field. Ignored bits remain variable.

From the repository root:

```sh
cargo run -p relift-cpu-teak-gen > cpus/teak/src/generated.rs
cargo test -p relift-cpu-teak -p relift-cpu-teak-gen
```

For an independent check, set `TEAKRA` to a checkout of the revision above. Run from `cpus/teak` with a temporary output directory `OUT`. The oracle is a build-time test only. It neither runs guest code nor links into relift.

```sh
set -eu
test "$(git -C "$TEAKRA" rev-parse HEAD)" = 3d697a18df504f4677b65129d9ab14c7c597e3eb
c++ -std=c++20 -I"$TEAKRA/src" -I"$TEAKRA/include" gen/oracle.cpp -o "$OUT/oracle"
"$OUT/oracle" > "$OUT/expected"
rustc --edition=2024 --crate-type=lib --crate-name relift_ir ../../core/ir/src/lib.rs -o "$OUT/librelift_ir.rlib"
rustc --edition=2024 --crate-type=lib --crate-name relift_cpu_teak src/lib.rs --extern relift_ir="$OUT/librelift_ir.rlib" -o "$OUT/libteak.rlib"
rustc --edition=2024 gen/compare.rs -L dependency="$OUT" --extern relift_cpu_teak="$OUT/libteak.rlib" -o "$OUT/compare"
"$OUT/compare" < "$OUT/expected"
```

This compares the selected form, visitor name, word count and undefined holes for every first word. It does not verify execution or operand semantics.

## Control instructions

Regenerate the control templates from the repository root:

```sh
cargo run -p relift-cpu-teak-gen -- control > cpus/teak/src/lift/control.rs
TEAKRA=/path/to/the/pinned/checkout bash cpus/teak/gen/differential.sh
```

The second command is an offline Linux x86-64 check using Clang, C++20 and the cached Cargo dependencies. `emit.rs` lifts cases to IR and emits C functions and an input list. `control.cpp` runs Teakra separately for one instruction per case, with no pending interrupt and selected active repeat and nested loop cases. The C harness borrows the ARM64 emitter test ABI for dispatch only. It compares 102 register slots, the next PC, and each bus access including direction, count, address and value. The flag slot packs FZ, FM, FN, FC0, FV, FE, FLM, FVL, FR, IU0 and IU1 from bit zero up. Teakra never links to lifted functions or the guest runtime.

The differential covers 145,872 initial states. This includes 2,880 arithmetic opcodes with eight states each (random registers plus accumulator boundary cases). For page addresses and short literals the sample uses zero, the signed boundary pair and all ones. All other arithmetic operand selectors are included, except the named stops below. Separate Rust tests check lifting and IR verification for every arithmetic opcode. Branches use every absolute selector and four relative offsets for all 16 predicates. The other classes include all control loads, interrupt enables, EXT/SV, PRPAGE, Viterbi and product clears, two-word register loads, and SV/REPC/SP data transfers. The bus comparison uses ordinary RAM, not device registers.

Stack and program transfers add 927 opcodes. The oracle records data and program accesses separately, excluding the instruction fetch. Jump operands are restricted to valid 18-bit targets. `teak_program_write` must invalidate affected bindings before the next dispatch. The register, data, pair and exchange move checks use 3,765 opcodes across 97 forms, sampling page and literal boundaries and four register/step combinations for the large move groups. Register modification, shifts, normalization and bit tests cover 3,859 opcodes, sampling four page offsets and testing extended status bit indices 16 and 31 as well as the original low-nibble samples. For indices 32 or larger the reference shift is undefined; `named_stop_words` rejects these as `teak.tstb.index`. All 891 comparison, Viterbi, division and codebook search opcodes are checked, including the MIXP and hidden codebook registers. The product and paired-address class adds 1,158 opcodes with eight states each. It samples each of the 130 forms, all defined multiplication register selectors, all multiply operations, and random AR and ARP configurations. Rust tests verify every defined opcode in the class. The pinned oracle throws on offset minus one with modulo enabled. The differential avoids that state; lifted code signals it through `teak_check_minus_modulo` before accessing memory. The host must stop on a nonzero argument.

The samples include bank exchange, context save and restore, stack return addresses, repeat setup and the loop sequencer. They are single-instruction comparisons, not proofs of delay slots or device timing.

## Operand stops

- `teak.trap`, `teak.delayed-return`: no pinned execution reference.
- `teak.repeat.pc-bus`: PC as repeat count source.

- `teak.stack-program.pc-bus`: PC cannot be read as a stack operand or written through a bus transfer.
- `teak.stack.reserved-status`: invalid stack register selection.

- `teak.move.dvm`: both DVM transfers reach an unreachable case in the pinned oracle.
- `teak.move.pc-bus`: unsupported PC register reads and writes. A register copy from PC uses the next program address.
- `teak.move.reserved-ar`, `teak.move.reserved-stt`, `teak.move.reserved-status`: undefined address and status register selectors.

The pinned oracle does not define the following combinations. They reject lifting before any effects:

- `teak.arithmetic.pc-bus`: PC as ALM, ALB, MUL, TSTB or EXP register operand.
- `teak.alm.undefined-wide-source`: P, A0 or A1 outside OR, AND, XOR, ADD, CMP and SUB.
- `teak.alb.full-accumulator`: A0 or A1 instead of a high/low half.
- `teak.alb.reserved-stt`: selector 3 in the STT/MOD group.
- `teak.swap.reserved`: swap selectors 14 and 15.