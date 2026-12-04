# IA-32 lifting templates from Sail

`src/lift/generated/` in `cpus/x86` holds one Rust function per opcode of
the one-byte, `0F`, `0F 38` and `0F 3A` maps and of the VEX `0F`, `0F 38`
and `0F 3A` maps (`v0f*.rs`), one file per map, generated
from the MIT Sail x86 model [sail-x86](https://github.com/shina-lab/sail-x86)
(commit `1829cb6ecc5f924b0fd920582953a2402357a12a`, `NOTICE-sail-x86`) by
this crate on the shared Sail frontend `core/sail`. Neither the generator
nor Sail is needed to build. `missing.txt` lists the opcodes without a
template and why.

The templates live in crates under `cpus/x86/templates`. Split arms that
the model gives the same code share one arm, and statement runs that
recur across templates (flags, effective addresses, vector lanes) are
helpers in `templates/32-shared` and `templates/64-shared`
(`src/outline.rs`); a helper makes the same builder calls in the same
order, so the lifted IR does not change.

`relift.sail` is relift's overlay: the decode entry, `eq_anything`, and the
`$relift patch` lines of the CPU profile. `src/cut.rs` is the cut line:
the fixed configuration (32-bit compatibility-mode user code at CPL 3,
flat segments but FS and GS), the decoder functions the template word and
the instruction bytes answer, register and memory access, branches,
faults and the undefined values. The CPU profile, the features, control
registers and the measured values of every undefined result, is
`cpus/x86/src/profile.rs`, shared with the runtime's CPUID.

`src/lift/generated64/` holds the same maps for 64-bit mode (`cur_mode`
LongMode, CS.L = 1): the REX bits come from the template word (bits 36:32),
there are sixteen registers (`cpus/x86/src/regs64.rs`) and a stack of
64-bit slots; `missing64.txt` lists its gaps. `regen.sh` writes both sets;
the `gen64`, `try64`, `missing64`, `survey64` and `kat64` commands work on
the 64-bit set.

Regenerate from the repository root:

    cpus/arm64/gen/fetch-sail.sh "$DIR"
    cpus/x86/gen/fetch-model.sh "$DIR/sail-x86"
    cpus/x86/gen/regen.sh "$DIR/lib" "$DIR/sail-x86/model"

`try` prints the templates of named opcodes (`01`, `0faf`, `0f38f0`, and
`v0f38f2` for a VEX one) or
why one fails; `survey` lists every failure.

## Known answers

`tests/kat/<class>.txt` are vectors of this machine's CPU, the profile's
(an AMD Zen 4): `kat/runner.c` is an i386 Linux program that runs one
instruction per record natively.

    zig cc -target x86-linux-musl -O2 -static -o kat-runner cpus/x86/gen/kat/runner.c
    relift-cpu-x86-gen kat "$DIR/lib" "$DIR/sail-x86/model" ./kat-runner cpus/x86/tests/kat

`cpus/x86/tests/kat.rs` lifts each vector's instruction and runs it in the
reference interpreter against them.

The 64-bit mode vectors, `tests/kat64/<class>.txt`, come from
`kat/runner64.c`, an x86-64 Linux program, over sixteen 64-bit registers;
each form is taken with no REX prefix, REX.W, REX.W R B, REX.R B and an
empty REX, and memory operands are RIP-relative, `[r12 + r9 * 2]` and
`[disp32]`:

    zig cc -target x86_64-linux-musl -O2 -static -o kat-runner64 cpus/x86/gen/kat/runner64.c
    relift-cpu-x86-gen kat64 "$DIR/lib" "$DIR/sail-x86/model" ./kat-runner64 cpus/x86/tests/kat64

`cpus/x86/tests/kat64.rs` and `relift/tests/emit_x64.rs` check them.

The MMX, SSE and x87 vectors are `tests/kat-fp/<class>.txt`, from
`kat/runner-fp.c`, which also loads and stores the x87, MMX and SSE state
(FXRSTOR, FXSAVE, FNSTENV); the line format is in `src/kat_fp.rs`.

    zig cc -target x86-linux-musl -O2 -static -o kat-runner-fp cpus/x86/gen/kat/runner-fp.c
    relift-cpu-x86-gen kat-fp "$DIR/lib" "$DIR/sail-x86/model" ./kat-runner-fp cpus/x86/tests/kat-fp

`cpus/x86/tests/kat_fp.rs` runs them in the reference interpreter and
`relift/tests/emit_x86_fp.rs` as emitted C.

The x87 transcendentals run on the host's own x87 instruction, whose results
differ between Intel and AMD, so `tests/kat-fp-intel/x87-trans.txt` holds that
class recorded on an Intel CPU (a Rocket Lake), which `emit_x86_fp.rs` uses on
Intel hosts. To record on another machine, run the runner there over ssh and
name its CPU for the header:

    RELIFT_KAT_CPU="11th Gen Intel(R) Core(TM) i9-11900KF @ 3.50GHz" \
      relift-cpu-x86-gen kat-fp "$DIR/lib" "$DIR/sail-x86/model" ./runner-over-ssh.sh OUT
