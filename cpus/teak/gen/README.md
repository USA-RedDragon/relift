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
