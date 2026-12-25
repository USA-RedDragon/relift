# relift-cpu-jvm

The JVM bytecode frontend of the Java ME guest: the decoder, the stack
pass and the lifter to `relift-ir` over templates generated from our own
MIT Sail model `sail/jvm.sail` (see `gen/README.md`). No interpreter:
every instruction the lifter is given becomes IR ahead of time. Scope is
Java ME: class files 45 to 49 as CLDC runs them.

Source: The Java Virtual Machine Specification, Java SE 25 Edition,
chapters 2, 4.7.4, 6 and 7, https://docs.oracle.com/javase/specs/jvms/se25/html/,
retrieved 2026-12-25 (read for behavior).

## What the model covers

- Decode of all 202 opcodes 0x00 to 0xc9 and the twelve wide forms
  (`iload_w` to `astore_w`, `iinc_w`, `ret_w`, named as javap names
  them), with tableswitch and lookupswitch padded from the start of the
  method's code, one case template per entry. 0xca to 0xff do not decode.
- Semantics in Sail of the stack machine: constants, loads and stores of
  locals, the stack instructions (pop, pop2, dup, dup_x1, dup_x2, dup2,
  dup2_x1, dup2_x2, swap) on 32-bit slots, which is exact for every
  category combination the JVMS allows, arithmetic, shifts, negations,
  conversions, comparisons, branches, switches, iinc and returns.
- The Java arithmetic comes from the shared `cpus/dalvik/sail/java.sail`
  (owned by the Android lane, loaded by path before `jvm.sail`):
  division by zero leaves through a guard (`TRAP_DIV_ZERO`), `INT_MIN /
  -1` is `INT_MIN`, shift counts are masked, float-to-integer conversions
  truncate, saturate and give 0 for NaN, NaN compares as fcmpl/fcmpg and
  dcmpl/dcmpg say, frem and drem call `rl_j_frem` and `rl_j_drem`.
- jsr (0xa8), ret (0xa9), jsr_w (0xc9) and invokedynamic (0xba) decode and
  refuse to lift (`LiftError::Refused`): a preverified CLDC class cannot
  hold them.

`opcodes.tsv` (written by `tests/census.rs`) lists every opcode and wide
form with its status: `lifted` (entirely IR), `resolved` (an object
operation in its resolved form), `refused`, and `prefix` (wide).

## Frame and stack depth

A method's frame is its own register file (`regs::frame(locals, stack)`):
`max_locals` 32-bit local slots `l0..`, then `max_stack` operand slots
`s0..`, then the 64-bit result register `res` that returns write. A long
or double takes two slots with the low half first. The operand depth at
each instruction is a lift-time fact: `stack::depths` walks the method
with each instruction's stack effect, as its template counts it, using
the descriptor slot sizes and constant kinds of the guest's `Pool`; it
checks underflow, `max_stack`, agreement where paths join, branch targets,
and the `StackMap` frames when given. `Pop32` and `Push32` then resolve to
fixed slots, so the IR is plain slot `Get` and `Set`.

## Object operations: resolved at build time

The Sail model hands object operations their raw operands (constant-pool
index, array type, dimension count) and stack values; the cut layer
(`src/lift/rt.rs`) asks the guest's `Resolver` and emits the resolved form.
The constant-pool index never reaches the runtime.

- class: a class id (C: `const rl_j_class *` from a per-program table);
- instance field: a byte offset; a null check (`TRAP_NULL`), then a plain
  load or store of the field's width (byte and short sign-extend, char and
  boolean zero-extend);
- static field: a slot address, after `rl_j_class_init(cls)` when the
  resolver says initialization may not have happened;
- method: an IR call (`Flow::Call`): direct for static, special, private
  or final methods; `rl_j_vcall_target(obj, slot)` for virtual ones;
  `rl_j_icall_target(obj, iface, slot)` for interface ones. The arguments
  are the caller's operand slots from `Call::args_at`; a method with a
  result returns to the continuation block (the address after the invoke
  with `CONT` set), which pushes `res`;
- string: an interned-string id for `rl_j_string`.

A reference the resolver cannot resolve lifts to
`rl_j_throw_linkage(e, kind, name)` and a throw: the resolver's `Link` gives
the kind (`linkage::NO_CLASS` to `linkage::INSTANTIATION`, numbered as
`enum rl_j_linkage`) and the id of the name in the program's name table.

Every runtime call the lifter emits is in `PRIMS` in `src/lift/rt.rs`, with
the names and argument orders of the approved `jobj.h` (Android lane,
becoming `runtime/cpus/jobj/include/relift/jobj.h`); that table is the one
place that changes with them. In the IR a class is its id and the frontend
writes it as `rl_j_classes[id]`, a linkage name as `rl_j_link_names[id]`.
Field and element addresses are offsets into the heap region (`mem` in
the frontend's C), as references are.

| call | arguments | result | from |
| --- | --- | --- | --- |
| `rl_j_new` | e, cls | ref | new |
| `rl_j_class_init` | e, cls, behind the inline `rl_j_class_ready(cls)` | - | new, getstatic, putstatic, invokestatic when the resolver says initialization may not have happened |
| `rl_j_checkcast` | e, r, cls | - | checkcast |
| `rl_j_instanceof` | r, cls (no env) | int | instanceof |
| `rl_j_array_new` | e, cls, length | ref | newarray, anewarray |
| `rl_j_array_new_multi` | e, cls, dims, lengths (an `int32_t` array) | ref | multianewarray |
| `rl_j_array_length` | e, a | int | arraylength |
| `rl_j_element` | e, a, i, size | element address, then a plain load or store | every array load and store but aastore |
| `rl_j_astore_ref` | e, a, i, v | - | aastore (ArrayStoreException check) |
| `rl_j_throw` | e, r | - | athrow |
| `rl_j_monitor_enter` | e, r | - | monitorenter |
| `rl_j_monitor_exit` | e, r | - | monitorexit |
| `rl_j_string` | e, id | ref | ldc of a String |
| `rl_j_class_object` | e, cls | ref | ldc of a Class |
| `rl_j_vcall_target` | e, r, slot | code address | invokevirtual |
| `rl_j_icall_target` | e, r, iface, slot | code address | invokeinterface |
| `rl_j_throw_linkage` | e, kind, name (`"pkg/Cls.name:desc"`) | - | an unresolved reference |
| `rl_j_pending` | none: the inline `e->exc != 0` | bool | after every call that can throw |
| `rl_j_throw_arith` | e | - (trap) | idiv, irem, ldiv, lrem by zero |
| `rl_j_throw_npe` | e | - (trap) | getfield, putfield of null |
| `rl_j_frem` | x, y (C `fmodf`) | 32 | frem |
| `rl_j_drem` | x, y (C `fmod`) | 64 | drem |

After any call that can throw, the block reads the pending exception
(`rl_j_pending`) and leaves for the instruction's address with `PENDING`
set, which the frontend lifts as a throw; catch handlers
(`rl_j_exception_is`, `rl_j_exception_take`) come with the method lifter
that reads the exception table. The traps: `TRAP_DIV_ZERO` is
`rl_j_throw_arith(e)`, `TRAP_NULL` is `rl_j_throw_npe(e)`; `TRAP_THROW`
(athrow, linkage errors, the pending path) leaves with the exception
pending.

## Addresses

The instruction at byte `i` of a method has the address of the method's
code plus `i`. The `Jvm` frontend lifts one method at its address with its
depths and resolver.

## Oracles

- Decode: `gen/tests/javap.rs` compares the offset, mnemonic and operands of
  every instruction of every method of the fixture classes (our own Java,
  `tests/fixtures/java`, compiled by `tests/fixtures/build.sh` with JDK 8
  javac `-source 1.3 -target 1.1` and `1.4`) with `javap -c` (run when
  `RELIFT_JAVAP` is set). swap, which javac never emits, and the refused
  opcodes are covered by hand-assembled code in `tests/lift.rs`.
- Semantics: `tests/semantics.rs` runs each public static method of
  `ops.Ops` and `ops.Objs` block by block on the IR interpreter, with
  calls, objects, fields and arrays through a test runtime and a fake
  resolver, and compares bit for bit with what OpenJDK 21 computed for
  the same edge inputs (`cases.jsonl`, written by `Oracle.java`); any NaN
  matches any NaN.
