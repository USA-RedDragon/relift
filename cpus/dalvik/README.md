# relift-cpu-dalvik

The Dalvik bytecode frontend of the Android guest: the decoder and the
lifter to `relift-ir` over templates generated from our own MIT Sail model
`sail/dalvik.sail` (see `gen/README.md`). No interpreter: every
instruction the lifter is given becomes IR ahead of time, and an opcode the
bytecode does not define (0x3e to 0x43, 0x73, 0x79, 0x7a, 0xe3 to 0xf9)
fails to decode and lift.

Sources: https://source.android.com/docs/core/runtime/dalvik-bytecode and
https://source.android.com/docs/core/runtime/instruction-formats, retrieved
2026-12-24 (Apache-2.0 documentation, read for behavior).

## What the model covers

- Decode of every format: 10x, 12x, 11n, 11x, 10t, 20t, 20bc, 22x, 21t,
  21s, 21h, 21c, 23x, 22b, 22t, 22s, 22c, 22cs, 30t, 32x, 31i, 31t, 31c,
  35c, 35ms, 35mi, 3rc, 3rms, 3rmi, 45cc, 4rcc and 51l, and of the three
  payloads. No opcode of the current bytecode uses 20bc, 22cs, 35ms, 35mi,
  3rms or 3rmi; the model decodes them (`Format20bc` and the rest) for the
  optimized forms older runtimes wrote.
- Semantics in Sail of the register machine: nop, the moves and
  move-result, the returns, the consts, goto, packed-switch and
  sparse-switch (one case template per payload entry), the float, double
  and long comparisons, if-test and if-testz, every unary operation and
  conversion, and every binary operation (23x, 2addr, lit16, lit8) on int,
  long, float and double.
- Java's rules: integer division and remainder by zero leave through a
  guard (`TRAP_DIV_ZERO`; the runtime throws `ArithmeticException` in `rl_j_throw_arith`);
  `INT_MIN / -1` is `INT_MIN`; shift counts are masked to 5 or 6 bits;
  float-to-integer conversions round toward zero, saturate and give 0 for
  NaN (`FpOp::ToSInt`); NaN compares as the cmpl or cmpg bias says.
  `rem-float` and `rem-double` call `rl_j_frem` and `rl_j_drem`, which
  are C `fmodf` and `fmod` (Java's `%` on floats is the IEEE fmod with
  truncation, not IEEE remainder).
- The object model is a declared interface: const-string, const-class,
  const-method-handle and const-method-type, monitor-enter and -exit,
  check-cast, instance-of, array-length, new-instance, new-array,
  filled-new-array and its range form, fill-array-data, throw, aget and
  aput, iget and iput, sget and sput (with the variant), every invoke,
  invoke-polymorphic and invoke-custom, and move-exception are decoded in
  full and call the runtime primitive named after them (`rl_dvk_<op>`)
  with the decoded operands. Stage 2b of the Android guest implements them.
  Primitives every Java bytecode needs are `rl_j_*`: `rl_j_new`,
  `rl_j_array_new`, `rl_j_monitor_enter`, `rl_j_monitor_exit`,
  `rl_j_throw`, `rl_j_instanceof`, `rl_j_checkcast`, `rl_j_throw_arith`,
  `rl_j_frem`, `rl_j_drem`. Dalvik's own glue (register frames, payloads,
  field and array forms, invokes, const-string and the method handle and
  type constants) stays `rl_dvk_*`.

## The shared Java arithmetic: `sail/java.sail`

The arithmetic of the Java language lives in `sail/java.sail`, which
`dalvik.sail` includes and the generator loads first: int and long
division and remainder (`INT_MIN / -1`, division by zero to
`rl_j_throw_arith`), shift masking, the long operations, the float and
double comparisons with the NaN bias of cmpl and cmpg, the saturating
float-to-integer conversions with NaN to 0, i2b, i2c and i2s, negation,
and float remainder (`rl_j_frem`, `rl_j_drem`). Its functions are named
`Java*`, take their operands as bits and give their results as bits; it
names no Dalvik register, frame or format, so another Java bytecode model
loads the same file by path. Its consumers: this model, and the Java ME
lane's `cpus/jvm` generator (planned). A change there changes both
templates; regenerate both.

`opcodes.tsv` (written by `tests/census.rs`) lists all 256 opcodes and the three payloads with their
status (`lifted`, `primitive`, `payload`, `undefined`).

## Registers

A method's frame is its own register file (`regs::frame(n)`): `n` 32-bit
slots `v0` to `vN-1`, then a 64-bit `res`, the result register
move-result reads and the invokes and returns write. A wide value is the
pair `vN`, `vN+1` with the low half in `vN`, as the bytecode defines it, so
`move-wide` and the long and double operations read and write two slots.
This is the wasm guest's register window: slots the C emitter homes in the
context (`c->v[i]`, `c->res`) and keeps in C locals inside a function, and
one register file per frame size, made once. Register numbers are always
lift-time values (they are fields of the instruction), so every access is
a plain slot `Get` or `Set`.

## Addresses

The instruction at code unit `i` of a method has the address of the
method's code plus `2 * i`; branches and switch targets are computed from
it. Stage 2c (the lifter of whole methods) assigns method code addresses;
the tests here use a base per method.

## Oracles

- Decode: `gen/tests/dexdump.rs` compares the position, length, name,
  registers, literal, branch offset and constant-pool indices of every
  instruction of the Android formats fixtures and of
  `tests/fixtures/ops.dex` with `dexdump -d` (run when `RELIFT_DEXDUMP`
  is set).
- Semantics: `tests/semantics.rs` runs the lifted blocks of each method of
  `tests/fixtures/java/ops/Ops.java` (built to `ops.dex` by
  `tests/fixtures/build.sh` with javac and d8) on the IR interpreter and
  compares bit for bit with the result the host JVM (OpenJDK 21) gave for
  the same inputs (`cases.jsonl`, written by `Oracle.java` from edge
  values: 0, -1, MIN, MAX, NaN, +-0.0, +-Inf, subnormals). Java language
  semantics are Dalvik's for these operations; a NaN result matches any
  NaN, since Java leaves the NaN payload open. Confirmation on ART on a
  device waits for the Android test device.
