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
| `heap.c` | `rl_j_init`, the heap region (a core reservation, `cfg->heap_base`, or host memory without the core), the first-fit free list over a bump region, heap accounting, global roots, the hash map |
| `class.c` | Class initialization (JLS 12.4.2), `rl_j_new`, `instanceof`/`checkcast`, virtual and interface dispatch, `Class` mirrors, `forName`, `newInstance`, identity hashes, `clone` |
| `exc.c` | Throwing, the exceptions jobj makes, catch matching, stack traces from the CPU layer's walker, resources |
| `string.c` | Modified UTF-8 in and out, string constants, the intern table |
| `array.c` | Array creation (one and many dimensions), checked reference stores, `System.arraycopy`, fill-array-data |
| `stub.c` | Single-threaded monitors, threads, posted tasks, clocks and the collector entry, until stages 2b-2 and 2b-3 replace them |
| `tests/test_jobj.c` | The tests over a synthetic class table (`make -C runtime jobj_tests`) |

## State

Stage 2b-1: everything but the collector, real monitors and Java threads. Allocation never collects: when the heap
limit is reached the OutOfMemoryError made at start is thrown. The single-threaded stubs in `stub.c` behave as Java
specifies for a program with one Java thread.
