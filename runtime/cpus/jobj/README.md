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
| `sync.c` | The lock and park layer every wait, monitor and handshake goes through (a stopgap, see below) |
| `class.c` | Class initialization (JLS 12.4.2), `rl_j_new`, `instanceof`/`checkcast`, virtual and interface dispatch, `Class` mirrors, `forName`, `newInstance`, `clone` |
| `exc.c` | Throwing, the exceptions jobj makes, catch matching, stack traces from the CPU layer's walker, resources |
| `string.c` | Modified UTF-8 in and out, string constants, the intern table |
| `array.c` | Array creation (one and many dimensions), checked reference stores, `System.arraycopy`, fill-array-data |
| `stub.c` | Single-threaded Java threads, sleeps and joins, posted tasks and clocks, until stage 2b-3 replaces them |
| `tests/test_jobj.c` | The tests over a synthetic class table (`make -C runtime jobj_tests`) |

## Collector

`rl_j_gc`, an allocation that does not fit and `rl_j_heap_reserve` run a full collection; the allocation or
reservation then tries once more and throws the OutOfMemoryError made at start when it still does not fit. The
collector never moves an object.

- Roots: the reference slots of every class's statics, every class's `Class` mirror, the program's string constants,
  global roots (`rl_j_root_add`), the preallocated OutOfMemoryError, and per thread its pending exception, its
  `Thread` object, the references jobj's own C code holds across an allocation, and what `cfg->scanner` reports from
  its lifted frames. The scanner is conservative: a word counts only when it is the start of an allocated object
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

## Monitors

The lock word holds a thin lock (owner's lock id and recursion count) until contention, `wait`, `notify`,
`notifyAll`, recursion past 16384 or an identity hash inflates it to a monitor record (the record keeps the hash). Only
the collector deflates a record, with every other thread stopped. Blocking parks the thread outside Java code, so a
collection does not wait for it. An untimed wait with no other thread registered returns at once (a spurious
wakeup, which Java allows), since nothing could notify it.

The lock and park layer in `sync.c` (lock, unlock, park with a deadline, unpark one or all) is a single-thread
stopgap built on C11 atomics, `rl_host_yield` and `rl_sleep_ns`, until runtime/core has a mutex and condition
variable; stage 2b-3 replaces its bodies with that API and nothing else changes.

## State

Stage 2b-2: everything but Java threads and the deterministic scheduler. The single-threaded stubs in `stub.c` behave
as Java specifies for a program with one Java thread.
