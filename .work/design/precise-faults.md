# Precise guest faults from host faults in lifted code (lane windows-m4, 2026-12-05)

For Jacob's review before any code. Base: branch windows-m4 on main
4f826d920. [read] = read in the source at that base; [measured] = this
lane's runs; [plan] = proposal; [estimate] = arithmetic to be measured.

## 1. The problem

A guest memory access in lifted C is a plain host load or store
(`rl_ld64(mem, a)` is `memcpy(&v, mem + a, 8)`,
runtime/cpus/x64/include/relift/x64/abi.h:177 [read]). When it faults, the
host CPU stops inside a C function whose guest registers live in host
registers and stack slots chosen by clang. Today:

- The runtime's fault hooks (runtime/core/fault.c) take faults it caused on
  purpose: code-watch write faults, the GPU watch, guest page permissions it
  emulates. Each hook fixes the cause and the instruction is retried, which
  is exact because nothing about guest state needs to be known. [read]
- Any other fault in lifted code is a crash report (docs/abi.md 11, "The
  crash handler"), with the guest pc of the *function* (function map), not
  the instruction, and no guest registers (abi.md 11 "Still to come": "at a
  fault the live guest registers are host locals"). [read]
- So relift cannot deliver a guest's own fault to the guest: a SIGSEGV to a
  Linux guest handler, an access violation to a Windows guest's vectored
  handler or `__except`, a data abort to a Switch game's handler.

Guest-visible faults are made exact today only by IR guards in front of
the access (the x86 canonical-address check, alignment checks on Arm): a
guard branches to a slow path that stores the live registers to `rl_ctx`
and raises the guest exception with exact state (`rl_x64_guard_trap`,
cpus/x86/rt/src/lift/rt.rs `fault`, core/emit `SHARED_GUARDS`). [read]

Why this matters now:

1. **Mono's null-reference exceptions.** Mono compiles `obj.field` as a
   plain load through the object pointer; a null object faults, Mono's
   vectored handler reads `CONTEXT.Rip` and the registers, maps the pc to
   its method, and redirects to a throw. The faulting load is in *Mono's
   JIT output* (run-time code, guest-jit.md) or in *lifted Mono runtime
   code* (`mono_object_*` helpers), and both must hand the handler the
   guest context at the faulting guest instruction. Today the lifted case
   crashes and the JIT case has no translator yet. Every managed game hits
   this in normal play (C# code relies on NullReferenceException).
2. **Size.** The canonical-address guards are 30-40% of Linux x64 code and
   a large share of Windows code [measured on old shards, being remeasured:
   design notes in guest-jit.md 4 and this lane's reports]. On an x86-64
   host, a non-canonical guest address faults on the host by itself (#GP),
   so with precise recovery the guards can go.
3. **Other guests.** Switch games use guest faults rarely, but the Linux
   x86 guest runs programs that install SIGSEGV handlers (JVMs, Go,
   language runtimes, GC write barriers by page protection).

## 2. What precise recovery must produce

At a host fault at host pc `h` in lifted code, the runtime must know:

- `G(h)`: the guest pc of the instruction whose access faulted;
- for every guest register (GPRs, flags, vector registers, the FP control
  state), where its value at the start of that instruction lives: a host
  register, a host stack slot (frame-relative), a constant, or `rl_ctx`
  (already stored);
- that no guest-visible effect of the instruction happened before the
  faulting access (x86: an instruction faults before it writes anything;
  a template's stores come after its loads, and `fault after a store` is
  already refused at lift time, cpus/x86/rt/src/lift/rt.rs [read]).

Then the runtime builds the guest context, delivers the guest fault, and
either (a) resumes at the guest pc the guest's handler chose, through the
dispatch table (a "redirect", RL_PEND_REDIRECT, docs/abi.md 5.4 [read]),
abandoning the host frames above, or (b) re-runs the instruction when the
handler fixed the cause (page made accessible): the same, with the target
being `G(h)`.

Both are exits from the faulting C function, never a return into it: no
host frame is resumed mid-function with changed registers. That keeps the
scheme compiler-agnostic and is what makes it affordable.

## 3. Options

### A. Register stores before every access (no metadata)

The emitter stores every live guest register to `rl_ctx` before every
access that may fault. Exact and trivial, and the cost is the reason
guards exist: it is far worse than the guard (stores on every access, and
it pins clang). Rejected.

### B. Compiler-produced location maps (stack maps)

LLVM's `llvm.experimental.stackmap` / `patchpoint`, or the statepoint
machinery, records per call site where named values live. It needs LLVM IR
(not C via clang without a custom pass), works per call site not per load,
and ties relift to one compiler's internals. Rejected for the C path; it is
the natural form for the Cranelift JIT tier (guest-jit.md 2.9), where
relift owns the code generator: Cranelift's `UserStackMap`/value labels
give register locations at chosen points.

### C. Re-execution from the last synchronization point (proposed)

Lifted functions already have synchronization points where the full guest
state is in `rl_ctx`: function entry (trampoline mode loads all registers
from `rl_ctx`), after every call/trap/guard slow path that stores it, and
the dispatch-switch entries of trampoline functions (every call return
address and branch target is an entry with the context up to date,
core/emit `trampoline_entries` [read]).

At a fault in lifted code:

1. Find the lifted function and its entry from the function map
   (`rl_fn_info`, already exact for pcs in the lifted-code section, abi.md
   11 [read]).
2. Find the last synchronization point the thread passed: a per-thread
   `rl_ctx.sync_pc` word the emitter writes at each one (one store of a
   constant; most already store `c->pc` for the dispatch switch). The
   guest state at that point is exactly `rl_ctx`.
3. Re-run the guest code from `sync_pc` up to the faulting instruction in
   the **IR interpreter** (core/rtcode, the same templates and IR, already
   linked for run-time code), against the real guest memory. Its memory
   accesses go through a checking accessor; the first one that faults is
   the guest's fault, at an exact guest pc with exact registers, because
   the interpreter's state *is* the guest state.
4. Deliver the guest fault with that context; resume per section 2.

Why this is exact: lifted code and the interpreter implement the same IR
(the property guest-jit.md 3 tests). Between a sync point and the fault
there are no calls, traps or guards (each of those is itself a sync
point), so the replayed path is straight-line guest code with branches,
all of whose inputs are the guest state at the sync point and guest
memory.

The one hazard: guest memory the lifted code already *wrote* between the
sync point and the fault. Replaying a store writes the same value again
(idempotent), but a replayed **load** after a lifted **store** to the
same address sees the stored value, which is also what the lifted code
saw. Replaying `x = load(a); store(a, x+1); fault` from the sync point
would load the incremented value and store `x+2`. So: replay must not
re-run stores the lifted code already completed. Handled by giving the
emitter a rule: every guest store is followed, at the next sync point or
earlier, by an update of `sync_pc` (stores are sync points, a store of a
constant per guest store), or by marking read-modify-write sequences.
Cost to measure: guest stores are ~20-35% of accesses [measured: Mono
1501 stores / 3590 accesses in one shard].

Variant C2 (cheaper): `sync_pc` only at existing sync points, and the
fault path re-runs from there only when no guest store happened in
between, which the emitter records per instruction as one bit in a
side table (host pc range -> "a store precedes in this region"). In
regions with a prior store, fall back to option D for that region.

### D. A per-instruction line map plus register location table

The listing approach abi.md 11 already plans for the crash map: the
emitter writes `#line` directives (one guest instruction per line), clang
emits the host pc -> line table (`-gline-tables-only`, already the lifted
code's flags [read]), and relift turns it into `rl_line_entry` after
linking. That gives `G(h)` exactly. Register locations need DWARF
location lists (`-g`, i.e. full variable tracking), which multiplies
compile time and memory (the reason lifted code builds without it,
relift/src/build.rs:2255 [read]). So D alone gives the pc but not the
registers; combined with C it gives the replay a precise end point.

## 4. Proposal

C with D's line map for the end point:

- **Emitter:** a `c->sync_pc = <guest pc>;` store at each sync point that
  doesn't already store `c->pc`, and after each guest store (C) or a
  store-region bit (C2, measured first). `#line` directives per guest
  instruction (planned for crash maps anyway).
- **Build:** the line table becomes `rl_line_entry` per unit (planned).
- **Runtime, core:** `rl_fault_precise(f, host_ctx)`: function map ->
  `sync_pc` -> rtcode replay to the faulting instruction (bounded by the
  line map's `G(h)`; if the replay reaches `G(h)` without faulting, the
  fault was not a guest access, so it is a crash report as today) ->
  guest context.
- **Runtime, guests:** each guest layer turns the context into its
  delivery: Linux `rt_sigframe` + SIGSEGV handler (runtime/guests/linux/
  signal.c), Windows an `EXCEPTION_RECORD` + `CONTEXT` dispatched over
  guest frames (windows-guest.md 5), Switch a `svcBreak`-style report or
  the game's handler.
- **Per host OS:** the fault entry exists for POSIX signals and Windows
  vectored handlers (fault.c [read]); both hand `host_ctx` (2efe39b87
  added it on POSIX; Windows needs the `CONTEXT*` filled in, one line).
  macOS arm64's SIGBUS-for-PROT_NONE is already handled. Android is POSIX.
  iOS: the same (no code generation involved).
- **Per host CPU:** nothing CPU-specific beyond what the guest frontend
  already provides: the replay is IR. The host pc only selects the
  function.
- **JIT tier:** compiled run-time code (guest-jit.md) uses Cranelift's own
  location data at its sync points; the interpreter tier is already
  precise.

Then: drop the canonical-address guards on x86-64 hosts (the host faults
for the same addresses), keep them on arm64 hosts (an arm64 host with
48-bit VA faults on some non-canonical x86 addresses but not all: top-byte
ignore and different VA sizes), and drop alignment guards wherever the
host faults on the same accesses.

## 5. Costs [estimate, to be measured before code]

| Item | Size | Time |
|---|---|---|
| `sync_pc` store per sync point | 1 store (7-11 B x86-64) per call/guard site; most already exist as `c->pc` stores | ~0 (stores to a hot line) |
| `sync_pc` per guest store (C) | 7-11 B per store; ~1500 per 7000-instruction shard = ~2 B/instruction | a store per guest store |
| store-region bits (C2) | 1 bit per host instruction range; ~1 KB per shard | none at run time |
| line map | 8 B per guest instruction (host offset, line), ~10 MB for Mono's 1.24M instructions | none at run time |
| canonical guards removed | the measured guard share of code (remeasure) | one compare and branch per access |
| fault path | none until a fault | replay of at most one basic-block run: microseconds, vs a Windows exception dispatch of ~2-10 us anyway |

The size trade is C's ~2 B/instruction plus the line map against the
guards' share; the remeasure on the new shards decides it.

## 6. Tests [plan]

- A corpus program per guest (Linux x86-64, Windows x64, arm64 Linux): a
  handler that catches a null load, a null store, a store after a load to
  the same address (the replay hazard), a fault in a loop's nth iteration,
  and a fault in a function with all registers live; the handler prints
  the faulting pc and registers. Output equal to native.
- Lifted vs replayed: for every corpus function, fault injection at each
  access (a test mode that makes the nth access fault) compares the
  replay's context with the interpreter's own run to that access.
- Mono: t1.cs's 25 NullReferenceExceptions caught, checksum equal to
  native.

## 7. Questions for Jacob

- C (replay with store sync points) or C2 (store-region bits with a
  fallback), decided by measurement?
- Is the line map (planned in abi.md 11) acceptable as a required build
  output for every guest, at ~8 B per guest instruction?
- Drop the canonical guards only on x86-64 hosts, as a build option, or
  remove them from the templates and rely on recovery everywhere a host
  faults the same way?
