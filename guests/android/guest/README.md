# relift-android

The Android guest's whole-DEX build. A closed program (the app's DEX
classes and the class library's, one world) is linked by `core/jlink`, every
method with code is lifted by `cpus/dalvik` with no interpreter and no
fallback, and the result is C emitted by `relift-emit` plus `program.c` with
the program's tables. The C links with `runtime/cpus/jvm`, `runtime/cpus/jobj`
and `runtime/core`. Not wired into `relift build` yet.

## Structure

| Module | Holds |
|---|---|
| `input.rs` | DEX class definition to `relift_jlink::ClassInput`: access flags to `Access` (`ACC_DECLARED_SYNCHRONIZED` counts as synchronized), `static_values` to `FieldInput.init`, the strings of `const-string` and the array types the code names, frame = `registers_size` |
| `link.rs` | `Program`: the jlink program with the DEX files kept for the lifter; DEX names `Lpkg/Cls;->name(desc)` |
| `resolve.rs` | References of one class's code against the program: type ids to classes, field ids to instance offsets and static slots (with the class to initialize first unless it is the current class or a superclass), method ids to call targets by invoke kind, string ids to the string table. An unresolved reference throws its linkage error at run time (`rl_j_throw_linkage`) |
| `lift.rs` | Whole-method lift (below) |
| `frontend.rs` | The emitter's frontend over the frame ABI of `relift/jvm/abi.h` |
| `cgen.rs` | `program.c`: jlink's tables (`relift_jlink::c`), one `rl_j_method_info` per lifted method, the `rl_jvm_image` |

## Calling convention

Every method, lifted or native, is a C function over a frame of `slots`
32-bit words (the largest `registers_size` of the program). A call writes the
argument words (the receiver first, a long or double as two words, low half
first) to the callee's frame from word 0, `slots` words above the caller's.
The callee's entry block moves them to its top `ins` registers, where the DEX
calling convention puts them. The result comes back in `c->res`, which is
also the register `move-result` reads. This is the frame ABI of the Java ME
guest, so `runtime/cpus/jvm` (`rl_jvm_main`, `rl_jvm_invoke`, the natives)
runs Android programs unchanged.

Addresses: method `m` has code at `(m + 1) << 20`, the instruction at code
unit `i` at that plus `2 * i`. The guest's other blocks (entry, catch
dispatch, handler entry, throw paths, steps of instructions made of several
blocks) sit at the instruction's address with a kind in bits 44 and up.

## What lifts

- The register machine, from cpus/dalvik's templates as they are: moves,
  constants, branches, `packed-switch` and `sparse-switch` over their
  payloads, comparisons, conversions, arithmetic, returns, `move-result`.
  Division by zero splits at the template's guard into a throw of
  `ArithmeticException`.
- The object model, resolved here: `const-string`, `const-class`,
  `monitor-enter`/`-exit`, `check-cast`, `instance-of`, `array-length`,
  `new-instance`, `new-array`, `filled-new-array` (and `/range`),
  `fill-array-data` (the payload becomes constant data for
  `rl_j_array_fill`), `throw`, `aget`/`aput`, `iget`/`iput` and
  `sget`/`sput` in every width with inline null and bounds checks, every
  invoke (static, direct and super to a direct call, virtual to the vtable
  slot unless the target is final or private, interface to the itable; a
  direct call on an object checks it for null first and throws
  `NullPointerException` there, as the virtual paths do), and
  `move-exception`.
- Safepoints: the method's entry and every block that jumps back to an
  earlier instruction check `e->poll` (`rl_jvm_poll`), so a loop stops when
  jobj asks for a collection, a switch of the deterministic scheduler, a
  suspend or a stop. Threads start through `rl_jvm_thread_body`, as the
  Java ME guest's do.
- Exceptions: a call that left an exception pending goes to the
  instruction's pending block (`rl_j_unwind_site`), then to the catch
  dispatch of the code item's try that covers it: typed clauses in handler
  order, then the catch-all, else the method's unwind. `throw` uses
  `rl_j_throw_at`; the inline checks throw and record their site. A
  handler's entry takes the exception with `rl_j_catch_site` into `res`.
  Sites are positions in code units of `rl_j_method_info`, whose line table
  comes from the method's `debug_info`.

Not lifted (each stops the build naming the method): `invoke-polymorphic`,
`invoke-custom`, `const-method-handle`, `const-method-type`,
`filled-new-array` of long or double, undefined opcodes.

## Stops

- A method that does not lift stops the build: `Lpkg/Cls;->name(desc): why`.
- A native method binds by name to `runtime/cpus/jvm/natives.c`
  (through `cpus/jvm/natives.tsv`, shared with the Java ME guest); a missing one stops the build: `native method
  Lpkg/Cls;->name(desc) has no implementation`.
- Constructing a dynamic class loader (`dalvik.system.DexClassLoader`,
  `InMemoryDexClassLoader`, `PathClassLoader`, `BaseDexClassLoader`,
  `DelegateLastClassLoader`) stops the build with a `stop report:` line
  naming the caller.

## Oracle

`tests/fixtures.rs` builds the Java guest's fixture programs
(`guests/java/guest/tests/fixtures/java`) with its MIT bootstrap library
(`guests/java/guest/library/src`), compiled by JDK 8 javac with the Java
fixtures' flags plus `-g` and by d8 (`--min-api 21 --debug`) to
`tests/fixtures/dex` (`tests/fixtures/build.sh`). Each is built to C,
compiled with `RELIFT_JAVA_CC` (default clang) and the runtime, and run; its
stdout must equal the host JVM's, the Java guest's
`tests/fixtures/expected`, byte for byte. The fixtures that start threads
(Monitors, Threads) run a second time under jobj's deterministic scheduler
(`--relift-set jobj.sched=deterministic`) and must print the same.
