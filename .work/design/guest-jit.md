# Guest JIT: code written at run time, translated at run time (lane windows-m4, 2026-12-05)

Base gate/x86-big 6c19e6e89. Claims marked [read] were read in the source
at the base; [measured] come from this lane's runs; [plan] are proposals.
CPU-generic and guest-generic: Windows (Unity's Mono) is the first user, not
the scope.

## 0. Direction (Jacob, 2026-12-05) [settled]

- relift supports guest JIT properly. A guest's JIT stays as the program
  ships it (Mono's JIT, V8, LuaJIT, a game's own dynarec); relift does not
  switch it to an interpreter mode or AOT it.
- The runtime detects execution of guest code that is not in the binary,
  translates it at run time with relift's own lifter (the same Sail-generated
  templates and IR as the build), and caches the result keyed by the code
  bytes, invalidated on write.
- Host tiers: desktop and Android compile translated code to host code in
  process; iOS (and any host that forbids run-time code generation) runs the
  same IR through the interpreter. That interpreter is the only exception to
  "no interpreted guest instructions", and only for code written at run time.
- Exactness: identical guest semantics to lifted code, tested by running the
  same guest code lifted and translated and comparing.

This replaces 016 section 6 ("later: in-process code generator") with a
committed plan and extends 016's detection to every guest, including the
flat-address Windows guest.

## 1. What exists [read]

| Piece | Where | State |
|---|---|---|
| Code page table: FILE / RUN / none, generation, pristine, watch by host write protection, lock-free fault hook, checked mode after 16 faults, kernel-write hook | runtime/core/codewatch.c over `rl_vm` | on main; used by the Linux guest |
| Linux registration (load segments FILE; mmap/mprotect/mremap exec RUN) | runtime/guests/linux/code.c | on main |
| IR interpreter engine for run-time code: traces of up to 64 instructions, generation-checked cache keyed by pc, checked-page byte compare, traps, guards, safe points | core/rtcode (`relift-rtcode`) | on main, rlib only |
| Per-program staticlib linking rtcode with the program's frontend, glue generated from `Frontend::home` and `Frontend::intrinsic` | cpus/rtcode + relift/src/rtcode.rs (2efe39b87, c09d1c48f, 148b53ca7) | only on branches fe, fe-2, fe-3, g82-x86full: not on main or the gate |
| x86-64 frontend `impl Frontend for X64` | cpus/x86/src/frontend64.rs | on the gate |
| Windows: a dispatch miss to a committed executable page outside every module is `call_host`, i.e. the page is CALLED NATIVELY | runtime/guests/windows/calls.c `rl_win_miss` | on the gate |
| Windows safety net: execute fault at a guest module address runs it lifted | calls.c `safety_net` | on the gate |
| Cranelift 0.137.4 in the workspace | Cargo.toml (through wasmtime 50.0.4) | allowed in tests only: `TEST_ONLY` in relift/tests/workspace_charter.rs |
| Fault classification: `in_guest` = address inside `rl_vm`'s map; nvn_watch's `device_write` treats a write from a pc outside every loaded object as a software GPU device's JIT ("relift compiles nothing at run time") | runtime/core/fault.c, runtime/guests/switch/nvn/nvn_watch.c:237 | on main |

So today: on Linux guests, JIT output runs in the IR interpreter (slow,
exact); on the Windows guest on an x86-64 host, JIT output runs natively,
outside relift (fast, but no translation, impossible on an arm64 host, and
not iOS-safe). Neither meets the direction.

## 2. The mechanism

### 2.1 Layers

| Layer | Crate / file | Knows |
|---|---|---|
| Code pages and write detection | runtime/core/codewatch.c, generalised (2.2) | pages, generations; no CPU, no guest |
| Translation and cache | core/rtcode (exists) gains a content-keyed cache and a tier interface | the IR; no CPU, no guest, no host ISA |
| In-process backend | core/rtjit (new): `relift_ir::Block`s to Cranelift IR to host code | the IR and the host ISA (through Cranelift) |
| Per-program library | cpus/rtcode (land it from the fe branches), the program's frontend plus glue, with or without rtjit by target | one guest CPU |
| Guest hooks | runtime/guests/<guest>/: what makes memory executable, what flushes, what frees | one guest OS |

### 2.2 Detection: "code not in the binary is about to run"

A guest fetch from a page relift did not lift must never reach the host CPU.
Two entries, both already present in some form:

1. **Lifted (or translated) code jumps there.** Every computed call, jump and
   return through the dispatch table misses for a target outside the lifted
   ranges. The miss classifies the page (016 3.1): FILE and pristine is
   missed binary code (release: stop with report; dev: hot-load); RUN, or
   FILE not pristine, is run-time code: enter the run-time tier. On Windows
   `rl_win_miss` today hands such a target to `call_host`; it must
   classify instead: a system DLL's code (a loaded module that is not the
   program's) is a system call, a RUN page is run-time code.
2. **Host code calls there** (the OS starting a thread, a callback the JIT
   handed to a system function, a signal or exception handler). Executable
   guest memory is never executable on the host (2.3), so the host's fetch
   faults; the fault hook (Windows: the safety net's vectored handler;
   POSIX: the SIGSEGV hook) recognises a RUN page and runs the code in the
   tier with the faulting context as the guest registers, returning to the
   caller as the safety net does for lifted modules.

On guests with a flat address space (Windows: guest address == host address)
the code table covers the whole user address space with the existing
two-level chunks (a first-level array of 2^47 / (4 KiB * 1024) = 32768
pointers, 256 KiB), allocated per chunk on first registration.

### 2.3 What the guest marks executable, and W^X on the host

Guest hooks register and unregister RUN pages; nothing else in the design is
guest-specific.

| Guest event | Linux | Windows | Switch / others |
|---|---|---|---|
| Map executable | mmap PROT_EXEC (exists) | VirtualAlloc(Ex), NtAllocateVirtualMemory, MapViewOfFile with an EXECUTE protection | svcMapProcessCodeMemory, svcSetProcessMemoryPermission |
| Change to/from executable | mprotect (exists) | VirtualProtect(Ex), NtProtectVirtualMemory | svcSetProcessMemoryPermission |
| Free | munmap (exists) | VirtualFree, NtFreeVirtualMemory, UnmapViewOfFile | unmap svcs |
| Flush hint | `IC IVAU`, cacheflush | FlushInstructionCache | `IC IVAU` |
| Query | /proc/self/maps reads | VirtualQuery returns the guest's protection | svcQueryMemory |

The host page never gets execute permission: the override passes the same
protection minus execute (PAGE_EXECUTE_READWRITE becomes PAGE_READWRITE,
PAGE_EXECUTE_READ becomes PAGE_READONLY) and records the guest's view so
VirtualQuery and the guest's later VirtualProtect return values are the
guest's (Mono and V8 read them back). On Windows these are runtime overrides
listed in the overrides annotation file (windows-guest.md 3.4), never spread
through the runtime.

The flush hint is a cheap fast path, not the correctness mechanism: it bumps
the generation of the named range so the next entry rechecks without
waiting for a write fault. Correctness comes from write detection (2.4),
because x86 JITs (Mono on amd64: `mono_arch_flush_icache` is empty) never
flush.

### 2.4 Writes, generations and the content-keyed cache

- Write detection is 016 3.2 unchanged: a RUN page is write-protected on the
  host from the first time code is taken from it; the first guest store
  faults, the hook bumps the page generation, unprotects, and the store
  retries. Translated stores of the interpreter tier check the table inline.
- **Content key [new].** A translation is keyed by `(guest pc, hash of the
  bytes it was made from)` (xxh3-64 of each instruction range plus its page
  generations). On entry the fast check is the page generations (one load
  per page, as today). When a generation moved, the translation is not
  thrown away: its bytes are re-read and rehashed once; equal bytes stamp it
  with the new generations and keep it. This is what a JIT needs: Mono writes
  method after method into the same code chunk and patches call sites in
  place, so every write fault bumps the page, but most translations on it
  are of bytes that did not change. Without the content key every Mono
  method compile would throw away every translation on its page.
- **Same bytes at another address**: translations with no pc-relative
  operands (the frontend reports this per block) are also findable by hash
  alone, so code freed and written again elsewhere (a JIT's code GC, a
  re-JIT) reuses host code. A pc-relative block keys by pc too.
- **Checked mode** (016): a page that faults more than N times stops being
  watched; translations from it compare their bytes on each entry. For
  compiled translations this is a memcmp of the block's bytes before the
  jump into host code; counted, so a page living there shows in stats.
- **Granularity**: a fault names the written address. The hook records the
  dirtied byte range per page (min/max since the last generation, two
  atomics), so the recheck rehashes only translations overlapping it; the
  others take the new generation without reading bytes.

### 2.5 Free and reuse

Unmapping or making non-executable a range (VirtualFree, munmap, mprotect
without exec) sets its pages to none and bumps their generations. Compiled
code for it is unlinked from the dispatch table at once and freed through an
epoch (2.8): a thread may still be inside it.

### 2.6 Self-modifying code inside a running translation

- The interpreter tier ends the trace after a store that changed a watched
  page (exists in rtcode).
- A compiled translation keeps running after a store into its own page
  unless told. The fault hook knows the host pc of the store; a side table
  (host pc range to translation, kept for every compiled block) maps it to
  the translation. If the written range overlaps the bytes of the running
  translation after the store's instruction, the hook sets the thread's
  `rl_ctx.jit_exit` byte; every compiled store that can hit a code page (not
  provably a stack or constant-data store) is followed by a test of that
  byte, which leaves the translation at the next guest instruction with
  exact state. On x86 that is the architectural rule (a store to the next
  instruction is seen); on Arm the guest's own ISB is the boundary and the
  check is still correct.
- Lifted code that writes into its own bytes keeps 016 3.3 (entry guard,
  report, recorded for the next build).

### 2.7 Cross-modifying threads

Thread A writes code that thread B is running (Mono patches a call site or a
trampoline with one aligned 8-byte store while other threads run it).
Hardware rules: x86 requires the executing thread to serialise to be sure of
seeing new bytes but in practice a single aligned store becomes visible
atomically; Arm requires IC IVAU plus ISB on the executing side. relift's
rule: the writer's fault bumps the generation (lock-free); B finishes the
translation it is in and sees the new bytes at its next translation entry
(every block entry checks generations). B never runs half-old, half-new
bytes inside one instruction, because a translation decodes each
instruction from one snapshot. This is within both architectures' rules.
The patched call-site case also costs nothing extra: the patched block is
re-translated once (content key misses), the rest of the page is kept.

### 2.8 Tiers and their switch

- **Tier 0, interpreter**: core/rtcode's engine as on main. Every host has
  it; iOS has only it. First execution of any run-time code goes here.
- **Tier 1, compiled**: a translation entered K times (start K = 50,
  measured on Mono later) is queued to a compiler thread, which builds a
  superblock region (the trace plus its direct successors in the same
  generation-clean pages, up to a size cap) from the same `Block`s and
  compiles it. The cache entry then holds a host function with the lifted
  signature `uint64_t f(rl_ctx *, uint8_t *mem)`, so compiled run-time code,
  lifted code and the dispatcher share one calling convention and one
  context layout. A compiled region's exits go through the dispatch table
  (lifted or run-time targets alike); chaining to another compiled region
  patches a jump in the RW-mapped data side of the code buffer (indirect
  through a slot, never a write into executable memory).
- Run-time translations are entered from the dispatch miss path; their
  dispatch slots (granule slots in `rl_ctx.disp`) point at the compiled
  function only while the generation matches; an invalidation clears them.

### 2.9 The in-process backend: Cranelift [plan, with evidence]

| | Cranelift | LLVM ORC | Own template JIT |
|---|---|---|---|
| In tree today | 0.137.4 already in Cargo.lock (wasmtime, tests only) [read] | not in tree; C++, about 60 MB of libraries per host to ship and cross-build for Android | nothing; one backend per host ISA to write |
| Hosts | x86-64 and aarch64 on Linux, Windows, macOS (Apple aarch64 ABI), Android (all relift desktop/Android hosts); riscv64, s390x | all | only what we write: x86-64 and aarch64 at least |
| Compile cost | built for JIT use in wasmtime: tens of microseconds per small function | 10-100x slower per function at -O1/-O2 | lowest |
| Code quality | register allocation (regalloc2), GVN, no loop opts; well below clang -O2 but far above an interpreter | best | lowest: per-instruction templates, little allocation |
| Exactness risk | each IR op lowered once, checked against `relift_ir::interp` like core/emit-wasm | same, through C or LLVM IR | highest: two hand lowerings per op |
| Licence | Apache-2.0 WITH LLVM-exception: fine for MIT shipping, attribution in NOTICE | Apache-2.0 WITH LLVM-exception | ours |
| W^X | we own the buffer (no cranelift-jit needed): emit with cranelift-codegen into an RW mapping, then flip to RX (macOS: MAP_JIT + pthread_jit_write_protect_np) | same | same |

Recommendation: Cranelift through `cranelift-codegen` and
`cranelift-frontend` only (no `cranelift-jit` or `cranelift-module`; relift
owns memory, relocations and unwind registration). Needs Jacob's yes to
move `cranelift-codegen` off the charter's `TEST_ONLY` list for the
`relift-rtjit` crate, behind a cargo feature of the per-program library
that is off for iOS targets. The numbers to confirm in the spike: compile
time per translated instruction and run time per guest instruction for
interpreter, Cranelift and lifted C on the same code (section 4).

Lowering: from `relift_ir::Block` to Cranelift IR, one function per region;
guest registers as Cranelift variables loaded from and stored to the context
at exits, with the C emitter's dataflow (core/emit/src/state.rs) deciding
what to store; memory through the same accessors as lifted C (flat on
Windows, `mem + addr` elsewhere); intrinsics as calls to the runtime's C
functions the lifted C calls (the glue already lists them per frontend);
FP through the same IR `FpOp` meaning, guarded by the FPCR/MXCSR guard as
lifted code is.

### 2.10 What the rest of the runtime must know: relift's own JIT ranges

Every piece that today assumes "relift compiles nothing at run time" needs a
registry: `rl_jit_ranges` (runtime/core/jitmem.c), a lock-free sorted array
of host code ranges with, per range, the translation (guest pc map). Users:

- **Fault hooks.** `fault.c` decides `in_guest` by the faulting *address*;
  a fault whose *pc* is in a JIT range is a guest instruction (the same as a
  pc in lifted code). nvn_watch's `device_write` must test `rl_jit_owned(pc)`
  first: a write from relift's JIT is a guest CPU write, not a software GPU
  device's (today it would be miscounted as lavapipe's).
- **Guest fault delivery.** A fault in compiled run-time code is the guest's
  fault at the guest pc of the instruction (pc map) with exact guest
  registers (stored by the region's fault landing pad, as lifted code's).
- **Host unwinding.** Windows needs `RtlAddGrowableFunctionTable` for each
  code buffer or the OS dispatcher misreads frames above a fault in it; Linux
  and Android `__register_frame` for crash backtraces; macOS the same.
- **Debug and profile.** gdbstub symbolises a JIT pc to its guest pc;
  crash reports name the guest pc and "run-time code"; perf gets
  `perf-<pid>.map` lines (dev builds) so profiles name translations.
- **GC and thread inspection.** GetThreadContext / SuspendThread on guest
  threads must return the guest context (windows-guest.md 3.4), wherever the
  thread is (lifted, interpreted, compiled). This matters to Mono's bdwgc,
  which scans suspended threads' registers for roots.

### 2.11 Guest JIT runtimes that inspect their own code

Mono (and most JITs) read back their own frames and code: stack walks over
the real guest stack (unchanged: translated code keeps guest RSP and the
guest stack exact), `mono_jit_info_table_find` by guest IP (fine: return
addresses on the stack are guest addresses), and null-reference handling by
fault: JIT code loads through null, Mono's vectored handler reads
`CONTEXT.Rip` and redirects to a throw. That needs 2.10's fault delivery to
give Mono a CONTEXT with the guest RIP and registers, then resume at the
guest RIP Mono writes back (the safety net's redirect path, section 5 of
windows-guest.md). This is the first non-trivial path the spike exercises.

## 3. Exactness tests [plan]

- **Lifted vs translated, same bytes**: a test harness takes corpus
  functions the build lifted, copies their bytes to a RUN page at the same
  address in a second run (or at an offset for pc-independent code), and runs
  both: lifted C, tier 0, tier 1. Registers, flags, memory and output must be
  equal. Per CPU frontend, over the whole template set with random inputs
  (the core/emit-wasm harness shape).
- **Corpus programs per guest** (expected output from the native run):
  `jit_rewrite` (exists for arm64 Linux in 016's plan): write, protect RX,
  call, rewrite, call; RWX rewrite without protect change; code read(2)
  from a file. `jit_patch`: patch an 8-byte call target in place while a
  second thread loops through it (cross-modifying). `jit_free`: free a
  code page, map other code at the same address, call. `smc_next`: x86 store
  to the next instruction in the same block. `jit_fault`: null load in JIT
  code caught by the program's own handler, which resumes elsewhere.
- **Mono**: a tiny embedder (C, `mono_jit_init_version` plus
  `mono_jit_exec`) with Unity's mono-2.0-bdwgc.dll and a C# program
  covering calls, virtual calls, generics, exceptions (including null
  reference), threads, GC under allocation; output equal to the native run
  under Wine and in the Windows VM.
- **Counters** on the stats line: run-time instructions interpreted,
  regions compiled, compile time, recheck hashes, kept vs retranslated,
  checked-mode pages; interpreted instructions on pristine FILE pages must
  stay 0.

## 4. Spike plan (this lane) [plan]

Each step is under 10 minutes of machine time and ends in a number or a
log line.

1. **Measure the target** [native, no relift change]: the tiny Mono embedder
   under Wine: methods JIT'd, code bytes, write faults per code page if
   protected (a counting VirtualProtect shim inside the embedder), patch
   count. Same for The Farmer Was Replaced through Mono's own
   `--stats` option via `mono_jit_parse_options` called by the embedder
   (the game itself takes no options; under relift the runtime is the
   embedder's host and can pass them).
2. **Today's behaviour, lifted**: lift the embedder plus mono-2.0-bdwgc.dll
   with the gate's Windows guest; confirm JIT output runs natively through
   `call_host` (count) and the program's output matches native. This is the
   baseline the mechanism replaces.
3. **Detection on Windows**: VirtualAlloc/VirtualProtect/VirtualFree
   overrides strip execute and register RUN pages in a flat codewatch;
   `rl_win_miss` classifies RUN pages; the safety net serves execute faults
   on RUN pages. Expected first result: every JIT'd method entry reaches the
   run-time tier (counted), none runs natively.
4. **Tier 0 on x86-64**: the rtcode engine with the X64 frontend linked into
   the Windows build (land cpus/rtcode from the fe branches first, rebased).
   The embedder's output equals native. Expected cost: interpreter speed,
   about 50-100x slower than native on managed loops.
5. **Tier 1**: core/rtjit with Cranelift for the frontend's IR ops the Mono
   output uses; the same output, then time per guest instruction vs tier 0
   and vs lifted C.
6. **The Farmer Was Replaced**: lifted UnityPlayer.dll, mono, plugins; boots
   under Wine with `-batchmode -nographics` [measured natively: Unity 6000.0.43f1
   boots this way under Wine 11.19 with no window, log 715100 lines],
   then with D3D11 through wined3d or DXVK (windows-m4-plan.md 4.A).

## 4a. Build steps for the compiled tier (lane win, 2026-12-06) [plan]

Jacob 2026-12-06: run-time code is compiled on desktop and Android, never
interpreted as a stopgap; tier 0 is iOS's only (section 0). So no step below
sends JIT output to the interpreter on a host that can compile, and the
host keeps running Mono's output natively (`call_host`, today's behaviour)
until step 5 replaces that path whole. Sizes are new or changed lines,
tests included.

| Step | What | Where | Size | Done when |
|---|---|---|---|---|
| 1 | Run-time code regions: VirtualAlloc, VirtualProtect, VirtualFree (roles in callbacks.txt) record each region the guest makes executable, with the guest's protection; `rl_win_miss` classifies a target in one as run-time code and counts it (stats line); host protection unchanged | runtime/guests/windows/code.c, calls.c, table.rs | 250 | corpus `jitcall` and `vehorder` report their run-time code entries exactly (expected/<name>.rt); Mono t1 reports its count |
| 2 | Lowering `relift_ir::Block` to Cranelift: integer and flag ops, loads and stores through the flat accessors, branches, exits through dispatch (`rl_jump_find`), intrinsic calls through the runtime's C functions; one function per region with the lifted signature | core/rtjit/src/lower.rs | 1500, in 4 commits by op class (ALU and flags, memory and atomics, control and exits, FP and vector `FpOp`) | each op class equal to `relift_ir::interp` over the X64 template set with random inputs (the emit-wasm harness shape) |
| 3 | Code memory: a buffer mapped writable, filled, then made executable (never both; macOS MAP_JIT with the per-thread write switch), `rl_jit_ranges` registry, Windows `RtlAddGrowableFunctionTable`, perf map lines in dev builds | runtime/core/jitmem.c | 400 | a unit test maps, fills, flips and calls a generated function; release-guard still finds no writable and executable segment; the iOS build links none of it (charter test) |
| 4 | Regions and the content-keyed cache: a region is the block at the entry plus its direct successors on the same clean pages (cap 64 blocks); key (pc, xxh3 of the bytes), generation check on entry, rehash once when a generation moved | core/rtcode | 500 | cache tests: patched call site re-translates one block, rest of the page kept; freed and rewritten page translated again |
| 5 | Windows switch-over: the per-program engine library (X64 frontend plus rtjit, feature off for iOS) linked into Windows builds; the region view of step 1 strips host execute (guest view kept for VirtualQuery and VirtualProtect's old protection); `rl_win_miss` and the safety net enter compiled code for run-time code; a code page is write-protected once code is taken from it and a write bumps its generation | runtime/guests/windows, relift/src windows build | 500 | corpus `jitcall`, `vehorder` and new `jit_rewrite`, `jit_patch`, `jit_free`, `smc_next` equal to native with 0 host executions of guest-written code; safety-net count of `jitcall` 2 -> 0 |
| 6 | Faults in compiled code: pc map per region, guest CONTEXT with the guest RIP to the guest's handlers, resume at the RIP the handler writes (Mono's null reference) | runtime/guests/windows, core/rtjit | 300 | corpus `jit_fault`; Mono t1 checksum 48dc1fbc719e7b91 with its 25 NullReferenceExceptions |
| 7 | Measure t1 on allyx (timing.lock, cpus 4-11, 3 runs): safety-net faults 814k -> 0 is the expected cut (about 1.3-1.8 s of the 3.47 s) | | | times with checksum |

What the compiled tier does not touch [measured 2026-12-06,
runtime/tools/win_profdiff.py on the t1 profiles]: lifted Mono itself runs
8.8x native cycles (1507 M against 171 M), the same functions natively and
lifted, 2-11x for the JIT's large functions and 36-93x for small ones called
per allocation (`ves_icall_object_new_specific` and the functions it calls).
In the C every x86 call is a `musttail` jump with the return address pushed
on the guest stack, and every `ret` is `RL_JUMP`: a dispatch-table lookup of
the return address, with all live registers and flags stored to `rl_ctx` and
loaded again at the continuation's entry (`rl_e_ld64` alone: 101 M cycles,
6.7% of lifted Mono). Making call and return host calls with a
return-address check would cut most of that, and every Windows guest needs
it. It is a separate lane from this table.

## 5. Open questions for Jacob

- Cranelift as a shipped dependency of `relift-rtjit` (off on iOS): the
  charter lists it test-only today.
- Tier-up threshold and a background compiler thread per process (one
  thread, low priority) vs compiling on the faulting thread.
- Should compiled run-time code persist across runs (a cache file keyed by
  content hash, like the shader table)? Mono's output differs run to run
  (heap addresses baked in), so the hit rate is unknown until measured;
  not part of the first version.
