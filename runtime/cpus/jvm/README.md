# runtime/cpus/jvm

The JVM CPU layer of the Java ME guest: the context and frame stack of a
Java thread (`include/relift/jvm/abi.h`), host calls into lifted methods
(`rl_jvm_invoke`), the conservative frame scan jobj's collector calls, the
start of a program (`rl_jvm_main`: jobj with the profile's heap limit, the
main class's initializer, `main(String[])`, the uncaught-exception report)
and the native methods of the class library (`natives.c`, `support.c`).
The object model is `runtime/cpus/jobj`; this layer adds no object model of
its own.

Threads are jobj's: `Thread.start` is `rl_j_thread_start`, whose new thread
runs `rl_jvm_thread_body` (the program's `rl_j_library.thread_run`) with a
frame stack of its own, on a host thread or, with
`--relift-set jobj.sched=deterministic`, as a fiber of jobj's deterministic
scheduler. `rl_jvm_main` returns only after every thread has ended, as a
Java VM does. Lifted code calls `rl_jvm_poll` at method entries and loop
back edges.

| File | Holds |
|---|---|
| `include/relift/jvm/abi.h` | The contract with emitted C: `rl_ctx`, the program image, Java floating point |
| `jvm.c` | Frame stacks, calls, the frame scan, the body of a started thread, `rl_jvm_main` |
| `natives.c` | One lifted-signature function per native method, one per row of `cpus/jvm/natives.tsv` |
| `natives_gen.h`, `natives_gen.c` | Generated from `cpus/jvm/natives.tsv` (`relift-jvm-natives` of cpus/jvm/gen): prototypes and the dispatch table |
| `support.c` | Class names, output, `Float.toString` and `Double.toString`, Java's `Math.min` and `max` |
