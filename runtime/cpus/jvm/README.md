# runtime/cpus/jvm

The JVM CPU layer of the Java ME guest: the context and frame stack of a
Java thread (`include/relift/jvm/abi.h`), host calls into lifted methods
(`rl_jvm_invoke`), the conservative frame scan jobj's collector calls, the
start of a program (`rl_jvm_main`: jobj with the profile's heap limit, the
main class's initializer, `main(String[])`, the uncaught-exception report)
and the native methods of the class library (`natives.c`, `support.c`).
The object model is `runtime/cpus/jobj`; this layer adds no object model of
its own.

| File | Holds |
|---|---|
| `include/relift/jvm/abi.h` | The contract with emitted C: `rl_ctx`, the program image, Java floating point |
| `jvm.c` | Frames, calls, the frame scan, `rl_jvm_main` |
| `natives.c` | One lifted-signature function per native method, named by `guests/java/guest/src/natives.rs` |
| `support.c` | Class names, output, `Float.toString` and `Double.toString`, Java's `Math.min` and `max` |
