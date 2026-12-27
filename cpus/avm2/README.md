# cpus/avm2: the primitive ABI

The AVM2 lifter (`src/lift`, templates generated from `sail/avm2.sail`)
computes in Sail what is arithmetic on known tags and pure data movement,
and calls one runtime primitive, `rl_avm2_<op>`, for everything that touches
the object model or may run AS3 code. This file is the contract between the
lifted code and the runtime that will implement the primitives. The runtime
is not written yet (stage 3 of the guest plan); the plan is to reuse Ruffle's
AVM2 object model (MIT or Apache-2.0) as far as it fits, wrapping the
`Activation::op_*` method that implements each opcode.

## The register window

A method's state is its register window (`src/lift/regs.rs`): slot `i` is
local `i` for `i < num_locals`, stack depth `d` is slot `num_locals + d`,
local scope depth `s` is slot `num_locals + max_stack + s`. Each slot is two
registers, an 8-bit tag (Ruffle's `Value` discriminants, `sail/es.sail`) and
a 64-bit payload (an int, a double's bits, or a runtime handle). A scope slot
pushed by `pushwith` has bit 7 of its tag set (the with flag); the runtime
masks it off to read the value and uses it to build a `Scope::new_with`.

The runtime reads and writes slots by number. A primitive's call is the only
effect of its block: no slot is written in the block before or after it, so
a primitive's writes to the window are what the next block sees. (For the C
emitter this means the window must be in memory, not cached in C locals,
across an `rl_avm2_*` call; the emit stage owns that.)

## Status and exception routing

Every primitive returns a 32-bit status:

| status | meaning |
|---|---|
| `RL_OK` (0) | the instruction completed; its result is in its slot |
| `RL_PENDING` (1) | it raised: the exception is pending in the runtime |
| `RL_TAKEN + i` (2 + i) | a branch's slow primitive completed with the branch taken (lookupswitch: case `i`; `RL_OK` is the default) |

On `RL_PENDING` the block goes to the exception dispatch of its
instruction's offset. Every block of a method has an address (`Site`): the
instruction at byte `o` is at `base + o`; the other sites encode a kind in
bits 56 and up. Kinds 1 through 4 stay below bit 63, so these addresses
cannot collide with the emitter's alternative keys:

| site | what it does |
|---|---|
| `Insn(o)` | the instruction |
| `Slow(o)` (kind 4, `SLOW = 4 << KIND`) | the instruction's slow path: calls its primitive, nothing else |
| `Dispatch { key, step }` | step `step` of the handlers covering offset `key`: `rl_avm2_catch_match(handler)`, on a match to `Catch(target)`, else to the next step or `Unwind` |
| `Catch(t)` | `rl_avm2_take_exception(num_locals)`, then `Insn(t)` |
| `Unwind` | returns from the method with the exception still pending |

The handlers covering an instruction are the exception-table entries whose
`from <= o < to` and whose handler the verifier reached, in table order (as
Ruffle's `handle_err` and avmplus scan them). Instructions with the same list
share one chain of dispatch blocks; an instruction no handler covers raises
straight to `Unwind`. A handler is entered with stack height 1 (the
exception in stack slot 0) and scope height 0, as the verifier gives it, so
no scope slot needs clearing. `throw` calls `rl_avm2_throw` and always goes
to the dispatch.

A slow path is a guard (`TRAP_SLOW`) at the top of the instruction's block,
before any of its effects; the runtime (or the emitted code) continues at the
instruction's `Slow` block, which calls the primitive with the same
arguments and then routes on the status like any other call. Domain memory
out of bounds is a slow path too: its primitive throws RangeError 1506.
There is no interpreter: every block, slow ones and dispatch included, is
lifted from the verifier's reachable set (`lift_body`).

The caller of a method that returned through `Unwind` sees the exception
pending and routes it with its own call's status, so an exception crosses
lifted frames without any unwinding machinery.

## The primitives

Arguments are lift-time constants (32 bits each). Notation: `d` the slot the
result goes to, `obj` the object's slot, `mn` a multiname pool index, `rt`
the first slot of the multiname's runtime parts (namespace first, then name)
and `n` their count (0 to 2), `args`/`argc` the first argument slot and the
count, `s0`/`sd` the slot of local scope 0 and the local scope height (for
primitives that search or capture the scope chain). Ruffle names are methods
of `core/src/avm2/activation.rs` unless noted.

### Object model

| primitive | arguments | what it does | Ruffle |
|---|---|---|---|
| `rl_avm2_getproperty` | `d, obj, mn, rt, n` | `obj[mn]` | `op_get_property_static` (no runtime parts), `_fast` (MultinameL, valid dynamic name), `_slow` (else); Ruffle's verifier picks one from the multiname, the runtime picks the same way |
| `rl_avm2_getsuper` | `d, obj, mn, rt, n` | super property | `op_get_super` |
| `rl_avm2_deleteproperty` | `d, obj, mn, rt, n` | delete, Boolean result | `op_delete_property` |
| `rl_avm2_getdescendants` | `d, obj, mn, rt, n` | XML `..` | `op_get_descendants` |
| `rl_avm2_setproperty` | `obj, mn, rt, n, value` | `obj[mn] = value` | `op_set_property_static` / `_fast` / `_slow` (as getproperty) |
| `rl_avm2_initproperty` | `obj, mn, rt, n, value` | initialise (const) | `op_init_property` |
| `rl_avm2_setsuper` | `obj, mn, rt, n, value` | super setter | `op_set_super` |
| `rl_avm2_callproperty` | `d, obj, mn, rt, n, args, argc` | `obj.mn(args)` | `op_call_property` |
| `rl_avm2_callproplex` | `d, obj, mn, rt, n, args, argc` | call with null receiver | `op_call_prop_lex` |
| `rl_avm2_callsuper` | `d, obj, mn, rt, n, args, argc` | `super.mn(args)` | `op_call_super` |
| `rl_avm2_constructprop` | `d, obj, mn, rt, n, args, argc` | `new obj.mn(args)` | `op_construct_prop` |
| `rl_avm2_callpropvoid` | `obj, mn, rt, n, args, argc` | call, result dropped | `op_call_prop_void` |
| `rl_avm2_callsupervoid` | `obj, mn, rt, n, args, argc` | super call, result dropped | `op_call_super` then a pop (Ruffle's verifier splits it) |
| `rl_avm2_findpropstrict` | `d, mn, rt, n, s0, sd` | scope-chain search, ReferenceError when absent | `op_find_prop_strict` |
| `rl_avm2_findproperty` | `d, mn, rt, n, s0, sd` | scope-chain search, global when absent | `op_find_property` |
| `rl_avm2_finddef` | `d, mn` | the script defining `mn` | `op_find_def` |
| `rl_avm2_getlex` | `d, mn, s0, sd` | find then get | `op_find_prop_strict` + `op_get_property_static` (Ruffle's verifier splits it) |
| `rl_avm2_call` | `d, function, receiver, args, argc` | `function.call(receiver, args)` | `op_call` |
| `rl_avm2_construct` | `d, ctor, args, argc` | `new ctor(args)` | `op_construct` |
| `rl_avm2_constructsuper` | `receiver, args, argc` | super constructor | `op_construct_super` |
| `rl_avm2_callmethod` | `d, receiver, disp, args, argc` | call by dispatch id | `op_call_method` (Ruffle's verifier refuses the opcode: VerifyError 1051/1072) |
| `rl_avm2_callstatic` | `d, receiver, method, args, argc, s0, sd` | call method index | `op_call_static` (verifier resolves the `Method`) |
| `rl_avm2_applytype` | `d, base, args, argc` | `Vector.<T>` | `op_apply_type` |
| `rl_avm2_newobject` | `d, first, count` | object from `count` name/value pairs at `first..` | `op_new_object` |
| `rl_avm2_newarray` | `d, first, count` | array of `count` elements | `op_new_array` |
| `rl_avm2_newfunction` | `d, method, s0, sd` | closure over the scope chain | `op_new_function` (`create_scopechain`) |
| `rl_avm2_newclass` | `d, base, class, s0, sd` | class object; `d` is `base`'s slot | `op_new_class` |
| `rl_avm2_newcatch` | `d, exception` | catch scope object | `op_newcatch(method, index)` |
| `rl_avm2_newactivation` | `d` | activation object | `op_new_activation(activation_class)` |
| `rl_avm2_pushnamespace` | `d, ns` | namespace object | `op_push_namespace` |
| `rl_avm2_getouterscope` | `d, i` | outer scope `i` | `op_get_outer_scope` |
| `rl_avm2_getglobalscope` | `d, s0, sd` | outer scope 0, or local scope 0 without outer scopes | `global_scope()` (Ruffle's verifier turns it into `GetOuterScope`/`GetScopeObject` 0) |
| `rl_avm2_getslot` | `d, obj, i` | slot `i` (1-based) | `op_get_slot` (Ruffle stores `i - 1`) |
| `rl_avm2_setslot` | `obj, i, value` | slot `i` | `op_set_slot` (optimizer: `_coerce_i`, `_no_coerce`) |
| `rl_avm2_getglobalslot` | `d, i, s0, sd` | global object's slot `i` | `GetOuterScope`/`GetScopeObject` 0 + `op_get_slot` (verifier splits it) |
| `rl_avm2_setglobalslot` | `i, value, s0, sd` | global object's slot `i` | `op_set_global_slot` |
| `rl_avm2_hasnext2` | `d, objlocal, idxlocal` | enumeration step, updates both locals (window slots) | `op_has_next_2` |
| `rl_avm2_hasnext` | `d, obj, idx` | next index | `op_has_next` |
| `rl_avm2_nextname` | `d, obj, idx` | enumerated name | `op_next_name` |
| `rl_avm2_nextvalue` | `d, obj, idx` | enumerated value | `op_next_value` |
| `rl_avm2_in` | `d, name, obj` | `name in obj` | `op_in` |
| `rl_avm2_instanceof` | `d, value, type` | `instanceof` | `op_instance_of` |
| `rl_avm2_istypelate` | `d, value, class` | `is` | `op_is_type_late` |
| `rl_avm2_astypelate` | `d, value, class` | `as` | `op_as_type_late` |
| `rl_avm2_coerce` | `d, value, mn` | coerce to type `mn` | `op_coerce(class)` (class from `verify.rs` `lookup_class`) |
| `rl_avm2_astype` | `d, value, mn` | `as` type `mn` | `op_as_type(class)` |
| `rl_avm2_istype` | `d, value, mn` | `is` type `mn` | `op_is_type(class)` |
| `rl_avm2_typeof` | `d, value` | `typeof` | `op_type_of` |
| `rl_avm2_esc_xelem` | `d, value` | XML element escape | `op_esc_elem` |
| `rl_avm2_esc_xattr` | `d, value` | XML attribute escape | `op_esc_xattr` |
| `rl_avm2_checkfilter` | `d, value` | TypeError 1123 unless XML or XMLList | `op_check_filter` |
| `rl_avm2_dxns` | `string` | default XML namespace | `op_dxns` |
| `rl_avm2_dxnslate` | `value` | default XML namespace from a value | `op_dxns_late` |
| `rl_avm2_throw` | `value` | makes `value` the pending exception; always `RL_PENDING` | `op_throw` |
| `rl_avm2_catch_match` | `handler` | 1 when the pending exception matches entry `handler`'s type (type 0: any), else 0 | the match in `handle_err` (`is_of_type(target_class)`) |
| `rl_avm2_take_exception` | `slot` | moves the pending exception to `slot` and clears it | `handle_err`'s `push_stack(error)` after `set_stack_pointer(num_locals)`; `clear_scope` is the lift-time scope height 0 |

### Slow paths of Sail instructions

Called from a `Slow` block when the operands are not of the tags the Sail
semantics compute on (or, for `pushscope`, `pushwith` and `convert_o`, are
undefined or null, which throws TypeError 1009). Arguments are the operand
slots, deepest first; the result replaces the deepest operand.

| primitive | arguments | Ruffle |
|---|---|---|
| `rl_avm2_pushstring` | `d, string` | `op_push_string` (always called: strings are runtime handles) |
| `rl_avm2_add`, `_subtract`, `_multiply`, `_divide`, `_modulo`, `_add_i`, `_subtract_i`, `_multiply_i`, `_bitand`, `_bitor`, `_bitxor`, `_lshift`, `_rshift`, `_urshift` | `a, b` | `op_add`, `op_subtract`, ... `op_urshift` |
| `rl_avm2_equals`, `_strictequals`, `_lessthan`, `_lessequals`, `_greaterthan`, `_greaterequals` | `a, b` | `op_equals`, `op_strict_equals`, `op_less_than`, ... |
| `rl_avm2_negate`, `_increment`, `_decrement`, `_negate_i`, `_increment_i`, `_decrement_i`, `_bitnot`, `_not`, `_sxi1`, `_sxi8`, `_sxi16` | `a` | `op_negate`, ... `op_sxi16` |
| `rl_avm2_convert_i`, `_coerce_i`, `_convert_u`, `_coerce_u`, `_convert_d`, `_coerce_d`, `_convert_b`, `_coerce_b` | `a` | `op_coerce_i`, `op_coerce_u`, `op_coerce_d`, `op_coerce_b` (Ruffle's verifier maps convert to coerce) |
| `rl_avm2_convert_s`, `_coerce_s`, `_convert_o` | `d, a` | `op_convert_s`, `op_coerce_s`, `op_convert_o` |
| `rl_avm2_pushscope`, `_pushwith` | `scopeslot, a` | `op_push_scope`, `op_push_with` (only the null check: the scope slot write is Sail) |
| `rl_avm2_inclocal`, `_declocal`, `_inclocal_i`, `_declocal_i` | `local` | `op_inclocal`, ... |
| `rl_avm2_li8`, `_li16`, `_li32`, `_lf32`, `_lf64` | `addr` | `op_li8`, ... (RangeError 1506 out of bounds) |
| `rl_avm2_si8`, `_si16`, `_si32`, `_sf32`, `_sf64` | `value, addr` | `op_si8`, ... |
| `rl_avm2_iflt`, `_ifle`, `_ifgt`, `_ifge`, `_ifnlt`, `_ifnle`, `_ifngt`, `_ifnge`, `_ifeq`, `_ifne`, `_ifstricteq`, `_ifstrictne` | `a, b` | the comparison op then `IfTrue`/`IfFalse` (Ruffle's verifier splits them); status `RL_TAKEN` when taken |
| `rl_avm2_iftrue`, `_iffalse` | `a` | `check_if_true` in `run_actions`; status `RL_TAKEN` when taken |
| `rl_avm2_lookupswitch` | `index` | `lookup_switch`; status `RL_TAKEN + case` or `RL_OK` |

128 primitives are declared in `sail/avm2.sail`; with `rl_avm2_catch_match`
and `rl_avm2_take_exception` the lifter emits 130. `tests/semantics.rs`
prints the ones playerglobal uses (`RELIFT_AVM2_CORPUS`).

Pure Sail, no primitive: `popscope` (the scope height is a lift-time
constant), `getscopeobject` (a scope slot copied to the stack, with flag
cleared), the `pushscope`/`pushwith` slot write, `coerce_a`, `coerce_o`,
`convert_o` and `convert_s`/`coerce_s` on their fast tags, `label`, `nop`,
`bkpt`, `bkptline`, `debug`, `debugline`, `debugfile`, `timestamp` (no-ops
without a debugger, as in Ruffle).

## What the runtime stage needs from Ruffle

- Visibility: every `Activation::op_*` method above is private (`fn op_...`
  in `impl Activation`), so wrapping them needs a vendored patch making them
  `pub` (or `pub(crate)` with the wrapper inside the crate). So is Ruffle's
  `Op` enum (`mod op`, private in `avm2.rs`), `Activation::handle_err` and
  `verify.rs`'s `lookup_class`, which resolves the type multiname of
  `coerce`, `astype`, `istype` and an exception entry's type. Already public:
  `push_stack`, `pop_stack`, `local_register`, `set_local_register`,
  `create_scopechain`, `find_definition`, `global_scope`, `is_interpreter`.
  The wrapper copies the input slots onto the `StackFrame`, calls the op and
  copies the result back.
- Ops that read the method or the pc: `handle_err` uses the pc to pick the
  handlers (replaced by the lift-time dispatch); `op_newcatch` reads the
  method's verified exception list by index; `op_new_activation` takes the
  activation class Ruffle's verifier builds from the method (and refuses
  without `NEED_ACTIVATION`); `op_call_super`, `op_get_super`, `op_set_super`
  read the activation's `bound_superclass_object`; `op_get_property_fast`
  and `op_set_property_fast` read `is_interpreter()`. No op implementation
  looks at the next instruction: the fusions that do (`CoerceSwapPop`,
  `CallNative`, `GetScriptGlobals`, `ConstructSlot`, `SetSlotNoCoerce`,
  `ReturnValue`'s return type) are Ruffle's optimizer and verifier, which
  the lifted code does not run.
- Ruffle's verifier resolves at translation time what the primitives get as
  indexes (multinames, classes, methods, the getproperty variant); the
  runtime resolves them on first call and may cache per call site.
- Not yet in the lifted code: `returnvalue`'s coercion to the declared
  return type (Ruffle's `return_value`) and the script timeout check on
  backward branches (`timeout_check`).
