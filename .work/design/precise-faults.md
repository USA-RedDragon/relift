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

### B. Compiler location maps: DWARF location lists [measured]

The compiler can say where each C local lives at each host pc: DWARF
location lists (`-g`), or LLVM stack maps. Lifted C keeps each guest
register in one C local (`r0`..`r15`, flags, vectors), so a location list
per local at the faulting pc would give the registers without replay.

Measured on two lifted Mono shards (clang -O2, x86-64, `llvm-dwarfdump
--statistics`):

| shard | flags | compile | peak memory | object | variables | bytes of scope covered |
|---|---|---|---|---|---|---|
| 0001 | `-gline-tables-only` (today) | 38.3 s | 373 MB | 1.41 MB | | |
| 0001 | `-g` | 59.7 s | 630 MB | 4.97 MB | 75,248 | 55.1% |
| 0040 | `-gline-tables-only` | 20.7 s | 355 MB | 1.47 MB | | |
| 0040 | `-g` | 27.6 s | 548 MB | 4.41 MB | 63,651 | 56.3% |

Code size is identical (`-g` does not change codegen). The cost is 1.3-1.6x
compile time, 1.5-1.7x memory and 3-3.5x object size; the coverage is the
deciding number: at -O2 only 55-56% of variables' scopes have a location,
and 18,372-18,990 variables per shard have none at all. A value the
optimizer folded, rematerializes or keeps only in a flag has no location
at the fault. So DWARF location lists cannot recover the guest state
exactly; they could only serve as a fast path with replay behind it.

LLVM stack maps (`llvm.experimental.stackmap`) are exact at the points they
are placed, but need LLVM IR (not C through clang) and a call-like
intrinsic at every access, which constrains the optimizer the way the
guards' slow paths do. For the C path they are not better than the
guards. For the Cranelift tier (guest-jit.md 2.9) relift owns the code
generator, and Cranelift's value labels give exact locations at chosen
points with no such constraint: there, B is the right design.

### C. Re-execution from the last synchronization point (proposed for lifted C)

Lifted functions already have synchronization points where the full guest
state is in `rl_ctx`. Precisely: the state is in `rl_ctx` **only where the
emitter stores it**, so the sync points are exactly:

- function entry in trampoline mode (registers loaded from `rl_ctx`, so
  `rl_ctx` holds them);
- after each call, trap and guard slow path, which store the live
  registers before the call;
- the dispatch-switch entries of trampoline functions (return addresses
  and table targets enter with the context up to date, core/emit
  `trampoline_entries` [read]).

Between sync points, registers the emitter proved dead are *not* stored
(core/emit `drop_dead_sets` and `live_out` [read]): at a sync point `rl_ctx`
holds every register live after it, and the replay recomputes the others
from those. A register dead at the sync point and read later is
impossible (dead means no later read before a write). So `rl_ctx` at the
last sync point plus guest memory determine the state at every later
instruction up to the next sync point. [read: core/emit/src/func.rs
`live_out` comment: "every register counts as live wherever the C stores
the context"]

At a fault in lifted code:

1. Find the lifted function from the function map (`rl_fn_info`, exact for
   pcs in the lifted-code section, abi.md 11 [read]).
2. Find the last sync point the thread passed: a per-thread `sync_pc` word
   the emitter writes at each sync point (most already store `c->pc`).
3. Re-run from `sync_pc` to the faulting instruction in the IR
   interpreter (core/rtcode, same templates and IR), against guest memory;
   the first access that faults is the guest's fault, with exact
   registers.
4. Deliver the guest fault; resume through the dispatch table (section 2).
   Host frames of the faulting function are abandoned, never resumed.

#### Hole 1: stores already done (replay must not repeat them)

`x = load(a); store(a, x+1); fault` replayed from the sync point loads the
incremented value and stores `x+2`. Two remedies:

- **C (stores as sync points):** every guest store is followed by a
  `sync_pc` update, and the registers live after the store are already in
  host registers, not `rl_ctx`, so this alone is not enough: the store
  would also have to be a full sync point (store live registers). That is
  the guard's cost again. Rejected as stated.
- **C' (undo log):** the replay runs against a **shadow** of memory: the
  replay's loads read guest memory as of the sync point, which the lifted
  code changed only through its own stores since. The emitter logs each
  guest store between sync points as (address, old value) into a small
  per-thread ring (one load and two stores per guest store, no register
  state). At a fault, the runtime undoes the ring back to the sync point,
  replays (which redoes the stores with the same values, since the replay
  is the same code from the same state), and stops at the fault. Exact for
  single-threaded memory. Cost: per guest store a load of the old value
  and two stores to the ring; Mono shards have 1,500 stores per 7,000
  instructions, so about 1.3 extra memory operations per instruction on
  average, far below a guard's forced liveness (measured below).

#### Hole 2: other threads

Undo-and-replay is exact only if no other thread wrote the same memory
between the sync point and the fault. Another thread's store in that
window would be undone (wrong: it is not ours) or seen by the replay where
the lifted code saw the earlier value. Rules:

- The undo ring holds only this thread's stores; undo restores the old
  value only if memory still holds the value this thread stored
  (compare-and-swap); if not, another thread wrote it, and the replay
  reads the current value, which the lifted code may not have seen.
- So the replay is exact when no other thread wrote any address this
  thread's code between sync point and fault *read*. That cannot be known
  cheaply. Therefore: the replay runs with the other guest threads
  **stopped** (the runtime already stops all guest threads for the gdb
  stub and snapshots), and the window between a sync point and the next is
  short (no calls, no loops without a preemption check, which is itself a
  sync point). A racing write inside that window is a data race in the
  guest program (no synchronizing operation lies between two sync points,
  see hole 3), whose outcome the architecture leaves to timing, so the
  replay's choice (the other thread's write happened just before) is one
  the hardware could also produce.

#### Hole 3: atomics and MMIO

- **Atomics** (x86 `lock` prefixes, `xchg` with memory, Arm exclusives and
  LSE): an atomic is visible to other threads at once and cannot be
  undone. The emitter makes every atomic a sync point (store live
  registers before it, as a call), so a replay never crosses one. The cost
  is only where atomics are (rare outside locks).
- **Fences and other synchronizing instructions** (`mfence`, `lfence` on
  the Windows guest seldom; Arm DMB/DSB): sync points too, which is what
  makes hole 2's argument hold.
- **MMIO and device pages** (the console guests: GPU registers, NDS/GBA
  I/O; on Windows none, guest memory is plain memory): a device access has
  side effects and must not be replayed. The IR marks them (`IoLoad`,
  `IoStore`); the emitter makes each one a sync point. Guests whose I/O is
  through runtime calls already have the call as the sync point.

#### Size (measured on five Mono shards, 29,639 instructions)

| variant | host bytes per guest instruction |
|---|---|
| today: guards with full-state slow paths | 91 |
| guards kept, status flags not stored in slow paths | 62 |
| no guards | 26 |

Lazy flags, a cheaper step that needs no replay: the slow path stores the
last flag-setting operation and its operands (one tag and two values)
instead of the six materialized flags, and the runtime computes the flags
from them when the guest reads them after a fault. The measured upper bound
of that saving is the second row: 29 bytes per instruction (91 to 62), less
whatever the operands cost to keep live, which is often nothing (they are
the values the instruction just used). It is independent of C' and can come
first.

So the guards' cost is mostly the state they force live: the status flags
are 29 of the 65 bytes per instruction the guards add (45%), and GPRs kept
live for the slow path most of the rest. With C', the guard and its forced
liveness go; what is added is the undo log (about 3 operations per guest
store) and sync points at atomics, fences and device accesses.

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

C' (undo log + replay) for lifted C, B (Cranelift value labels) for the
JIT tier, and D's line map for the end point:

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

- Lazy flags first (smaller, no replay), measured on the same shards before
  C'?

- C (replay with store sync points) or C2 (store-region bits with a
  fallback), decided by measurement?
- Is the line map (planned in abi.md 11) acceptable as a required build
  output for every guest, at ~8 B per guest instruction?
- Drop the canonical guards only on x86-64 hosts, as a build option, or
  remove them from the templates and rely on recovery everywhere a host
  faults the same way?
