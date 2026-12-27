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
rustc --edition=2024 --crate-type=lib --crate-name relift_cpu_teak src/lib.rs -o "$OUT/libteak.rlib"
rustc --edition=2024 gen/compare.rs --extern relift_cpu_teak="$OUT/libteak.rlib" -o "$OUT/compare"
"$OUT/compare" < "$OUT/expected"
```

This compares the selected form, visitor name, word count and undefined holes for every first word. It does not verify execution or operand semantics.

## Control instructions

Regenerate the control templates from the repository root:

```sh
cargo run -p relift-cpu-teak-gen -- control > cpus/teak/src/lift/control.rs
TEAKRA=/path/to/the/pinned/checkout bash cpus/teak/gen/differential.sh
```

The second command is an offline Linux x86-64 check using Clang, C++20 and the cached Cargo dependencies. It tests NOP, the eight control loads, interrupt enables, signed EXT/SV immediate loads, PRPAGE, Viterbi clears product clears and two-word R6/REPC/STEPI0/STEPJ0 loads. `control.cpp` runs Teakra for one instruction with no pending interrupts or repeats, for every word in those forms and eight deterministic random initial states per word. Branches use all 64 absolute forms and four relative offsets at all 16 conditions. The flag slot packs FZ, FM, FN, FC0, FV, FE, FLM, FVL, FR, IU0 and IU1 from bit zero up. Separately, `emit.rs` lifts the same words to IR and emits one C function per word. The harness uses the emitter test convention of borrowing ARM64 ABI slots as storage only. It compares all 28 register slots and the next PC. SV page, SP to R6 and R7-relative REPC transfers additionally check exactly one bus access, its word address, direction and data against ordinary Teakra RAM. Teakra is never linked to the generated functions or the guest runtime.
