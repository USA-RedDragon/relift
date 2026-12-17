# Own-source Linux CPU boundary checks

These fixtures use no game code, interpreter, network service or downloaded input.
Run builds through the project's build-slot wrapper, honour quiet windows, and
use a private build directory. Only the C runtime is built; no Cargo is needed.

```sh
python3 runtime/guests/linux/tests/bench/runtime_cpu.py \
  --build-dir "$PRIVATE_BUILD" --check
python3 runtime/guests/linux/tests/bench/runtime_cpu.py \
  --build-dir "$PRIVATE_BUILD"
python3 runtime/guests/linux/tests/bench/signal_x64.py \
  --relift "$APPROVED_RELIFT" --build-dir "$PRIVATE_BUILD"
```

`runtime_cpu.py` requires a native Linux host, clang, GNU-compatible linker
`--wrap`, and a non-LTO build. It reuses the Makefile's actual compile/link
commands to avoid maintaining a divergent runtime object list. `--check` wraps
`rl_thread_current` and requires one TLS lookup per signal queue scan, plus one
for delivery's resume-bias update. Missing test names or unexpected test totals
fail the script, even when the test runner itself exits successfully.

The uninstrumented run reports thread CPU nanoseconds per operation for:

- Linux/A64 `getpid` through `rl_svc`, including post-syscall signal delivery;
- syscall dispatch alone;
- an empty signal scan;
- repeated store/load of one warm mapped guest address (throughput, not RAM latency);
- hot guest dispatch lookup plus an indirect host call.

Each metric has five one-million-operation rounds. The final checksum verifies
all returned PID values, all memory values, and dispatch-call execution count.
A compiler memory barrier separates the guest store and load. Check optimized
code when changing this probe: a barrier only after the pair can eliminate the
load while preserving the checksum. Pin alternating baseline/candidate pairs;
never treat a boundary timing ratio as whole-program speed.

`signal_x64.S` is a syscall-only Linux executable. It installs a SIGUSR1 handler,
blocks the signal, queues it with `kill`, checks it has not run, and unblocks it.
The handler increments guest memory and deliberately clobbers r12. The fixture
requires `rt_sigreturn` to restore r12, then prints exactly `signal-ok\n` and
exits 7. `signal_x64.py` checks both native and statically lifted executions.
Its x64 guest avoids the separate ARM64 runtime-code Rust dependency.

## Measured investigation

The initial native C probe found an empty signal scan around 90 ns versus about
101 ns for the entire trivial syscall, 4 ns dispatch, and 1 ns hot lookup/call.
A wrapped regression confirmed 65 TLS reads per empty scan. The exact local
thread-pointer hoist reduces that count to one without skipping atomic queue
loads, changing masks, or caching dispositions.

A pinned four-pair exploratory repeat measured syscall medians 109.0205 ns
before versus 27.483 ns after, and empty scans 98.8835 versus 16.697 ns. These
are **not accepted quiet-window performance results**: the later authorized
7.2-second build-freeze retry still had load 7.87, above the required <4. It
was released immediately. No production/application speedup is claimed.
