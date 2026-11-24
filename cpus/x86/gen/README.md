# IA-32 lifting templates from Sail

`src/lift/generated/` in `cpus/x86` holds one Rust function per opcode of
the one-byte, `0F`, `0F 38` and `0F 3A` maps, one file per map, generated
from the MIT Sail x86 model [sail-x86](https://github.com/shina-lab/sail-x86)
(commit `1829cb6ecc5f924b0fd920582953a2402357a12a`, `NOTICE-sail-x86`) by
this crate on the shared Sail frontend `core/sail`. Neither the generator
nor Sail is needed to build. `missing.txt` lists the opcodes without a
template and why.

`relift.sail` is relift's overlay: the decode entry, `eq_anything`, and the
`$relift patch` lines of the CPU profile. `src/cut.rs` is the cut line:
the fixed configuration (32-bit compatibility-mode user code at CPL 3,
flat segments but FS and GS), the decoder functions the template word and
the instruction bytes answer, register and memory access, branches,
faults and the undefined values. The CPU profile, the features, control
registers and the measured values of every undefined result, is
`cpus/x86/src/profile.rs`, shared with the runtime's CPUID.

Regenerate from the repository root:

    cpus/arm64/gen/fetch-sail.sh "$DIR"
    cpus/x86/gen/fetch-model.sh "$DIR/sail-x86"
    cpus/x86/gen/regen.sh "$DIR/lib" "$DIR/sail-x86/model"

`try` prints the templates of named opcodes (`01`, `0faf`, `0f38f0`) or
why one fails; `survey` lists every failure.

## Known answers

`tests/kat/<class>.txt` are vectors of this machine's CPU, the profile's
(an AMD Zen 4): `kat/runner.c` is an i386 Linux program that runs one
instruction per record natively.

    zig cc -target x86-linux-musl -O2 -static -o kat-runner cpus/x86/gen/kat/runner.c
    relift-cpu-x86-gen kat "$DIR/lib" "$DIR/sail-x86/model" ./kat-runner cpus/x86/tests/kat

`cpus/x86/tests/kat.rs` lifts each vector's instruction and runs it in the
reference interpreter against them.
