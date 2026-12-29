# relift-java

The Java ME guest's build-time linker. A closed program (the MIDlet suite's
classes and the class library's) is linked into the tables of the shared
Java object model (`runtime/cpus/jobj`): the class table (program, library,
every array class the code names, the primitive classes), instance layouts
(an 8-byte header, fields packed by size, the offsets of reference fields),
vtables, itables, statics and the string table. `resolve` implements
cpus/jvm's `Resolver` over it; a reference that does not resolve lifts to
`rl_j_throw_linkage`.

Every method with bytecode is lifted by cpus/jvm. A method that does not
lift stops the build with an error naming `pkg/Cls.name(desc)`: there is
no interpreter and no fallback. Native methods bind to the functions of
`runtime/cpus/jvm/natives.c` through `natives.tsv` (see Natives); a native
the runtime lacks stops the build too.

## Calling convention

Every method is a C function with the lifted signature over a frame of
`slots` 32-bit words at `c->fp` (the program's largest `max_locals +
max_stack`): locals first, the operand stack after them. A call writes its
arguments to the frame `slots` words above, calls, and reads the result
from `c->res`. A method that throws returns with the exception in
`e->exc`; the caller's next block (`PENDING_AT`) goes to the first handler
whose catch class the exception is an instance of (`rl_j_instanceof`, which
neither allocates nor throws) or returns in turn. Guards of cpus/jvm
(division by zero, a null field access) split their instruction so that
the throw happens before any effect. Every method entry and every jump
back to an earlier instruction checks `e->poll` (`rl_jvm_poll`) and stops
at a safepoint when jobj asks: for a collection, a thread switch of the
deterministic scheduler, a suspend or a stop. jobj's blocking calls
(monitor enter, wait, sleep, join) leave Java code themselves.

## Natives

`cpus/jvm/natives.tsv` (`relift_cpu_jvm::natives`, shared with the Android
guest) is the one list of the native methods the runtime implements:
class, name, descriptor and C symbol. The build binds every `native`
method of the program by it and stops with `native method ... has no
implementation` for one it lacks. `relift-jvm-natives` (cpus/jvm/gen) writes
`runtime/cpus/jvm/natives_gen.{h,c}` (prototypes and the dispatch table)
from it; `scripts/ci/generated.sh` regenerates them and fails when the
committed files differ. The bodies are in `runtime/cpus/jvm/natives.c`.

## Library

`library/src` is a small MIT bootstrap of `java.lang` and `java.io`
(Object, String, StringBuffer, System and PrintStream writing to stdout,
Throwable and the exceptions jobj throws, the boxes, Math basics) with the
CLDC API shapes, compiled by `library/build.sh` (JDK 8 javac, `-source 1.3
-target 1.1`, against itself) into `runtime/cpus/jvm/classes` for inclusion
in the CLI's runtime pack. It is scaffolding: stage 4 replaces it with the
CLDC classes of Harmony's libcore.

## Oracle

`tests/fixtures/java` are our own programs; `tests/fixtures/build.sh`
compiles them against the bootstrap library and records what the host JVM
prints (`tests/fixtures/expected`). `tests/fixtures.rs` builds each with
the runtime's JVM layer and requires its stdout to be byte-identical.
