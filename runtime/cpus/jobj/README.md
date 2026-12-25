# runtime/cpus/jobj

The Java object model that the lifted code of Java bytecode guests links against: the heap, objects, classes and
their initialization, strings and interning, arrays, exceptions, monitors, Java threads and the collector. The
contract is `include/relift/jobj.h`; its doc comments are the specification.

jobj is a CPU-layer library. It sees `runtime/core` only, names no guest OS, and uses only the core's thread, clock
and memory calls, so it builds for every host (WASI and iOS included).

## Consumers

| Layer | Guest | Uses |
|---|---|---|
| `runtime/cpus/dalvik` | Android | DEX lifted code: `new-instance`, field offsets, `invoke-virtual`/`invoke-interface`, `const-string`, arrays, `throw` and the try tables |
| `runtime/cpus/jvm` | Java ME | class-file lifted code, the CLDC library's natives (`System.arraycopy`, `Class.forName`, `getResourceAsStream`) |

Both resolve every reference at build time: classes are `const rl_j_class *` in the program's class table, instance
fields are byte offsets, statics sit behind `rl_j_class_init`, methods are direct calls, vtable slots or (interface,
slot) pairs.

## Layout

| File | Holds |
|---|---|
| `include/relift/jobj.h` | The public contract (approved by both guest lanes; change it only with both) |
| `jobj_int.h` | Private state, the lock word layout, helpers shared by the files below |
| `heap.c` | `rl_j_init`, the heap region (a core reservation, `cfg->heap_base`, or host memory without the core), the address-ordered first-fit free list over a bump region, the object-start bitmap, heap accounting, global roots, the hash map |
| `gc.c` | The collector (stop-the-world, non-moving mark-sweep), the environment registry and the safepoint handshake |
| `monitor.c` | Thin and inflated monitors, `wait`/`notify`/`notifyAll`, identity hashes, interrupts |
| `sync.c` | The lock and park layer every wait, monitor and handshake goes through, on core's `rl_mutex` and `rl_cond` |
| `class.c` | Class initialization (JLS 12.4.2), `rl_j_new`, `instanceof`/`checkcast`, virtual and interface dispatch, `Class` mirrors, `forName`, `newInstance`, `clone` |
| `exc.c` | Throwing, the exceptions jobj makes, catch matching, stack traces (sites and the CPU layer's walker), their printed form, resources |
| `string.c` | Modified UTF-8 in and out, string constants, the intern table |
| `array.c` | Array creation (one and many dimensions), checked reference stores, `System.arraycopy`, fill-array-data |
| `threads.c` | Java threads, `rl_j_attach`/`rl_j_detach`, the post queue, suspend, resume and stop of all threads, the clock |
| `sched.c` | The deterministic scheduler (`jobj.sched=deterministic`): fibers of one host thread, a virtual clock |
| `tests/test_jobj.c` | The tests over a synthetic class table (`make -C runtime jobj_tests`) |

## Collector

`rl_j_gc`, an allocation that does not fit and `rl_j_heap_reserve` run a full collection; the allocation or
reservation then tries once more and throws the OutOfMemoryError made at start when it still does not fit. The
collector never moves an object.

- Roots: the reference slots of every class's statics, every class's `Class` mirror, the program's string constants,
  global roots (`rl_j_root_add`), the preallocated OutOfMemoryError, and per thread its pending exception, its
  `Thread` object, the references jobj's own C code holds across an allocation, and what `cfg->scanner` reports from
  its lifted frames, and the words of its frame range (`rl_j_frame_range`). Both are conservative: a word counts only when it is the start of an allocated object
  (the object-start bitmap says so); interior pointers do not keep an object.
- Tracing is precise: `rl_j_class.refs` for instances, every element of an array whose element class is not
  primitive. A class with `RL_J_CLASS_WEAK` does not trace `lib->reference_referent`; referents nothing else reached
  are cleared after marking. An ExceptionInInitializerError keeps the cause recorded for it.
- The intern table is weak: a String only `String.intern` holds is dropped from the table and freed. String
  constants (`rl_j_string`) stay, the string cache holds them.
- The sweep frees unmarked objects, drops their side-table entries (stack traces, initializer causes, mirrors,
  monitor records), deflates idle monitors of live objects back into the lock word (keeping the hash), and rebuilds
  the free list in address order with neighbouring free space coalesced; free space that ends at the bump pointer
  lowers it instead. `rl_j_heap_free` and `rl_j_heap_total` stay exact, reserved bytes included.
- Handshake: a collection sets `e->poll` on every other registered thread and waits until each is at
  `rl_j_safepoint` or outside Java code (`rl_j_leave_java`); `rl_j_enter_java` waits while a collection runs.

## Stack traces

Every Throwable has a trace in jobj's side map, kept in host memory beside the object and freed by the sweep with it.
A trace is open from the time the exception is created until a handler takes it, and closed after.

- Sites: lifted code passes constant `rl_j_site` data (a `rl_j_method_info` and a position in the method's own code
  units). A site's line is the last pair of the method's line table at or before its position, -1 when the method has
  no table or the position lies before its first pair.
- `rl_j_throw_at` throws (NullPointerException for null) and appends its site to an open trace. `rl_j_unwind_site`
  appends to the pending exception's open trace; an exception jobj raised inside a call (checkcast, array stores,
  OutOfMemoryError, class initialization) starts empty, so the first unwind site is its origin. The preallocated
  OutOfMemoryError gets a new open, empty trace each time it is raised. On a closed trace (a rethrow) nothing changes.
- `rl_j_catch_site` takes the exception. It appends its own site only when the trace is empty or its newest frame is
  another method: every activation records its own site before a handler runs (its throw, or the call that returned
  pending), so that frame already names the handler's method at the Java line, and one activation is one frame
  (recursion stays right: the outer activation recorded its call). It then appends the walker's frames less the
  innermost (the handler's own method) and closes the trace.
- `rl_j_fill_stack_trace` (Throwable.fillInStackTrace) replaces the trace with the walker's frames and closes it;
  without a walker it leaves the trace open and empty. Exceptions jobj makes itself are not filled at creation; their
  sites build them.
- A trace keeps at most 1024 frames (the Java default); an unwind or a walker frame past that, or one host memory
  cannot hold, is dropped without throwing.
- The walker may name frames below the top with line -1: portable C has no return addresses, so a CPU layer names its
  frames by storing the method's `rl_j_method_info` once per call into a reserved frame slot. That store belongs to the
  CPU layer and is always on, with no build option.
- Printing (the default uncaught-exception log): the Throwable's `toString` line (class name, then `: message` when it
  has one), then one `\tat ` line per frame in OpenJDK's `StackTraceElement.toString` form without the module part:
  `pkg.Cls.method(File.java:12)`, `pkg.Cls.method(File.java)` when the line is unknown, `pkg.Cls.method(Unknown
  Source)` when the file is, and `(Native Method)` for line -2.

## Frame range

`rl_j_frame_range(e, lo, top)` gives the collector e's frame storage: it scans every 4-byte-aligned 32-bit word from
`lo` up to `*top`, read at collection time while e is stopped at a safepoint or outside Java code, conservatively
(only object starts count). Slots above the live top are dead frames and are not scanned. `lo` NULL clears it; a range
whose top lies below `lo` is ignored (a warning once in a build with `RL_CHECKS`). `cfg->scanner` still runs when both
are set.

## Monitors

The lock word holds a thin lock (owner's lock id and recursion count) until contention, `wait`, `notify`,
`notifyAll`, recursion past 16384 or an identity hash inflates it to a monitor record (the record keeps the hash). Only
the collector deflates a record, with every other thread stopped. Blocking parks the thread outside Java code, so a
collection does not wait for it. An untimed wait with no other thread registered returns at once (a spurious
wakeup, which Java allows), since nothing could notify it.

A thread rl_j_stop_all ends returns from a blocked monitor enter without the monitor, and a thread that ends releases
every monitor it still holds.

## Threads

- `rl_j_thread_start` gives the thread its own environment and runs `lib->thread_run` on a host thread from
  `cfg->backend->spawn`, else on a core thread (`rl_thread_alloc`, `rl_thread_spawn`; the thread's `guest` is the
  environment, its context is `e->cpu`). The Thread object's `lib->thread_handle` field holds jobj's handle. An
  exception `run()` leaves goes to `cfg->uncaught` (default: its stack trace in the log) and ends only that thread.
  An ended thread's memory and host thread are freed by the next start, attach, detach, join or stop (`jobj_reap`).
- Every live environment takes part in the safepoint handshake. A thread blocked in sleep, join, wait, a monitor
  enter or another thread's class initializer is outside Java code meanwhile.
- `rl_j_attach` registers the calling host thread with a new Thread object; `rl_j_detach` ends it as if `run()`
  returned. Attaching an attached thread returns its environment.
- Posted tasks run on the main thread from `rl_j_run_posted`, and while the main thread sleeps; an `Object.wait` of
  the main thread returns early (a spurious wakeup) once for each task that comes due.
- `rl_j_suspend_all` holds every other thread at its next safepoint or when it re-enters Java code; it nests.
  `rl_j_stop_all` makes every other thread unwind with a throwable no catch clause matches, from its next safepoint
  or at once from sleep, join, wait or a monitor enter, and waits for every started thread to end. The main thread
  and attached threads unwind the same way, but their host threads are not jobj's, so it does not wait for them.

## Deterministic mode

The setting `jobj.sched` (`free` by default, or `deterministic`) is read by `rl_j_init`. Deterministic: every Java
thread is a fiber (core/fiber.h) of the host thread that called `rl_j_init`, exactly one runs, and it switches only at
safepoints (every 64th, or at once for a runnable thread of higher priority), when it blocks, yields, starts a thread
or ends. The run queue is priority, then first come. The clock is virtual: `rl_j_time_ms` is `jobj.epoch_ms`
(default 0) plus the virtual time, which advances only when no thread can run, to the earliest sleep or wait deadline
or queued `rl_j_post` time, whichever is first, so an idle program does not skip past a replayed input.

Host threads cannot attach (`rl_j_attach` returns NULL); they reach Java code through `rl_j_post`. Native code that
blocks the host thread between `rl_j_leave_java` and `rl_j_enter_java` blocks every Java thread, and the virtual clock
stands still meanwhile. A deterministic run is repeatable only when its host threads post at fixed virtual times.
