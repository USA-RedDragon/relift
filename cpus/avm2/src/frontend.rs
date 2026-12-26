//! The AVM2 [`Frontend`]: how lifted method bodies become C through
//! `relift-emit`, and the C ABI the runtime implements
//! (`runtime/guests/flash/include/rl_avm2.h`, written by [`header`]).
//!
//! A method is one C function `uint64_t f(rl_ctx *c, uint8_t *mem)` over a
//! context the runtime makes for each call. Slot `i` of the register
//! window ([`crate::lift::regs`]) is `c->w[i]`, a tag and a payload; the
//! domain memory's base and length are `c->dm_base` and `c->dm_len`. The
//! emit keeps every register in its home (`relift_emit::Options::
//! regs_in_context`): no slot is cached in a C local, so a primitive's
//! writes to the window are what the code after it reads, as the
//! primitive ABI requires (`cpus/avm2/README.md`). Every `rl_avm2_*`
//! primitive is the C call `rl_avm2_<op>(c, args...)` with its lift-time
//! arguments, giving its `uint32_t` status.
//!
//! [`prepare`] makes a body's blocks ready for the emitter: the guards of
//! slow paths become branches to the instruction's [`Site::Slow`] block
//! inside the same C function, [`Site::Unwind`] returns `RL_PENDING`, and
//! the domain-memory registers move to the register file the emit uses
//! for the whole ABC file (the largest window of its methods).

use std::collections::BTreeMap;
use std::fmt::Write as _;
use std::sync::OnceLock;

use relift_guest::{Frontend, Home, IntrinsicSig, LiftFailure};
use relift_ir::{
    BinOp, Block, CryptoOp, Exit, Flow, FpOp, FpRound, Inst, Konst, Next, Op, Reg, RegFile, Value,
    Width,
};

use crate::lift::{Site, TRAP_SLOW, regs};

/// The trap of [`Site::Unwind`] after [`prepare`]: the method returns
/// `RL_PENDING` with the exception still pending in the runtime.
pub const TRAP_UNWIND: u32 = 2;

/// The kind bits of the address of an instruction's block after
/// [`prepare`] split off its slow-path test: the instruction's address
/// with these set.
pub const BODY: u64 = 5 << 56;

/// Every runtime primitive the lifted code calls, with the names of its
/// lift-time arguments, in the order of `cpus/avm2/README.md`. Each
/// returns a `uint32_t` status.
pub const PRIMITIVES: &[(&str, &[&str])] = &[
    ("rl_avm2_getproperty", &["d", "obj", "mn", "rt", "n"]),
    ("rl_avm2_getsuper", &["d", "obj", "mn", "rt", "n"]),
    ("rl_avm2_deleteproperty", &["d", "obj", "mn", "rt", "n"]),
    ("rl_avm2_getdescendants", &["d", "obj", "mn", "rt", "n"]),
    ("rl_avm2_setproperty", &["obj", "mn", "rt", "n", "value"]),
    ("rl_avm2_initproperty", &["obj", "mn", "rt", "n", "value"]),
    ("rl_avm2_setsuper", &["obj", "mn", "rt", "n", "value"]),
    (
        "rl_avm2_callproperty",
        &["d", "obj", "mn", "rt", "n", "args", "argc"],
    ),
    (
        "rl_avm2_callproplex",
        &["d", "obj", "mn", "rt", "n", "args", "argc"],
    ),
    (
        "rl_avm2_callsuper",
        &["d", "obj", "mn", "rt", "n", "args", "argc"],
    ),
    (
        "rl_avm2_constructprop",
        &["d", "obj", "mn", "rt", "n", "args", "argc"],
    ),
    (
        "rl_avm2_callpropvoid",
        &["obj", "mn", "rt", "n", "args", "argc"],
    ),
    (
        "rl_avm2_callsupervoid",
        &["obj", "mn", "rt", "n", "args", "argc"],
    ),
    (
        "rl_avm2_findpropstrict",
        &["d", "mn", "rt", "n", "s0", "sd"],
    ),
    ("rl_avm2_findproperty", &["d", "mn", "rt", "n", "s0", "sd"]),
    ("rl_avm2_finddef", &["d", "mn"]),
    ("rl_avm2_getlex", &["d", "mn", "s0", "sd"]),
    (
        "rl_avm2_call",
        &["d", "function", "receiver", "args", "argc"],
    ),
    ("rl_avm2_construct", &["d", "ctor", "args", "argc"]),
    ("rl_avm2_constructsuper", &["receiver", "args", "argc"]),
    (
        "rl_avm2_callmethod",
        &["d", "receiver", "disp", "args", "argc"],
    ),
    (
        "rl_avm2_callstatic",
        &["d", "receiver", "method", "args", "argc", "s0", "sd"],
    ),
    ("rl_avm2_applytype", &["d", "base", "args", "argc"]),
    ("rl_avm2_newobject", &["d", "first", "count"]),
    ("rl_avm2_newarray", &["d", "first", "count"]),
    ("rl_avm2_newfunction", &["d", "method", "s0", "sd"]),
    ("rl_avm2_newclass", &["d", "base", "class", "s0", "sd"]),
    ("rl_avm2_newcatch", &["d", "exception"]),
    ("rl_avm2_newactivation", &["d"]),
    ("rl_avm2_pushnamespace", &["d", "ns"]),
    ("rl_avm2_getouterscope", &["d", "i"]),
    ("rl_avm2_getglobalscope", &["d", "s0", "sd"]),
    ("rl_avm2_getslot", &["d", "obj", "i"]),
    ("rl_avm2_setslot", &["obj", "i", "value"]),
    ("rl_avm2_getglobalslot", &["d", "i", "s0", "sd"]),
    ("rl_avm2_setglobalslot", &["i", "value", "s0", "sd"]),
    ("rl_avm2_hasnext2", &["d", "objlocal", "idxlocal"]),
    ("rl_avm2_hasnext", &["d", "obj", "idx"]),
    ("rl_avm2_nextname", &["d", "obj", "idx"]),
    ("rl_avm2_nextvalue", &["d", "obj", "idx"]),
    ("rl_avm2_in", &["d", "name", "obj"]),
    ("rl_avm2_instanceof", &["d", "value", "type"]),
    ("rl_avm2_istypelate", &["d", "value", "class"]),
    ("rl_avm2_astypelate", &["d", "value", "class"]),
    ("rl_avm2_coerce", &["d", "value", "mn"]),
    ("rl_avm2_astype", &["d", "value", "mn"]),
    ("rl_avm2_istype", &["d", "value", "mn"]),
    ("rl_avm2_typeof", &["d", "value"]),
    ("rl_avm2_esc_xelem", &["d", "value"]),
    ("rl_avm2_esc_xattr", &["d", "value"]),
    ("rl_avm2_checkfilter", &["d", "value"]),
    ("rl_avm2_dxns", &["string"]),
    ("rl_avm2_dxnslate", &["value"]),
    ("rl_avm2_throw", &["value"]),
    ("rl_avm2_catch_match", &["handler"]),
    ("rl_avm2_take_exception", &["slot"]),
    ("rl_avm2_pushstring", &["d", "string"]),
    ("rl_avm2_add", &["a", "b"]),
    ("rl_avm2_subtract", &["a", "b"]),
    ("rl_avm2_multiply", &["a", "b"]),
    ("rl_avm2_divide", &["a", "b"]),
    ("rl_avm2_modulo", &["a", "b"]),
    ("rl_avm2_add_i", &["a", "b"]),
    ("rl_avm2_subtract_i", &["a", "b"]),
    ("rl_avm2_multiply_i", &["a", "b"]),
    ("rl_avm2_bitand", &["a", "b"]),
    ("rl_avm2_bitor", &["a", "b"]),
    ("rl_avm2_bitxor", &["a", "b"]),
    ("rl_avm2_lshift", &["a", "b"]),
    ("rl_avm2_rshift", &["a", "b"]),
    ("rl_avm2_urshift", &["a", "b"]),
    ("rl_avm2_equals", &["a", "b"]),
    ("rl_avm2_strictequals", &["a", "b"]),
    ("rl_avm2_lessthan", &["a", "b"]),
    ("rl_avm2_lessequals", &["a", "b"]),
    ("rl_avm2_greaterthan", &["a", "b"]),
    ("rl_avm2_greaterequals", &["a", "b"]),
    ("rl_avm2_negate", &["a"]),
    ("rl_avm2_increment", &["a"]),
    ("rl_avm2_decrement", &["a"]),
    ("rl_avm2_negate_i", &["a"]),
    ("rl_avm2_increment_i", &["a"]),
    ("rl_avm2_decrement_i", &["a"]),
    ("rl_avm2_bitnot", &["a"]),
    ("rl_avm2_not", &["a"]),
    ("rl_avm2_sxi1", &["a"]),
    ("rl_avm2_sxi8", &["a"]),
    ("rl_avm2_sxi16", &["a"]),
    ("rl_avm2_convert_i", &["a"]),
    ("rl_avm2_coerce_i", &["a"]),
    ("rl_avm2_convert_u", &["a"]),
    ("rl_avm2_coerce_u", &["a"]),
    ("rl_avm2_convert_d", &["a"]),
    ("rl_avm2_coerce_d", &["a"]),
    ("rl_avm2_convert_b", &["a"]),
    ("rl_avm2_coerce_b", &["a"]),
    ("rl_avm2_convert_s", &["d", "a"]),
    ("rl_avm2_coerce_s", &["d", "a"]),
    ("rl_avm2_convert_o", &["d", "a"]),
    ("rl_avm2_pushscope", &["scopeslot", "a"]),
    ("rl_avm2_pushwith", &["scopeslot", "a"]),
    ("rl_avm2_inclocal", &["local"]),
    ("rl_avm2_declocal", &["local"]),
    ("rl_avm2_inclocal_i", &["local"]),
    ("rl_avm2_declocal_i", &["local"]),
    ("rl_avm2_li8", &["addr"]),
    ("rl_avm2_li16", &["addr"]),
    ("rl_avm2_li32", &["addr"]),
    ("rl_avm2_lf32", &["addr"]),
    ("rl_avm2_lf64", &["addr"]),
    ("rl_avm2_si8", &["value", "addr"]),
    ("rl_avm2_si16", &["value", "addr"]),
    ("rl_avm2_si32", &["value", "addr"]),
    ("rl_avm2_sf32", &["value", "addr"]),
    ("rl_avm2_sf64", &["value", "addr"]),
    ("rl_avm2_iflt", &["a", "b"]),
    ("rl_avm2_ifle", &["a", "b"]),
    ("rl_avm2_ifgt", &["a", "b"]),
    ("rl_avm2_ifge", &["a", "b"]),
    ("rl_avm2_ifnlt", &["a", "b"]),
    ("rl_avm2_ifnle", &["a", "b"]),
    ("rl_avm2_ifngt", &["a", "b"]),
    ("rl_avm2_ifnge", &["a", "b"]),
    ("rl_avm2_ifeq", &["a", "b"]),
    ("rl_avm2_ifne", &["a", "b"]),
    ("rl_avm2_ifstricteq", &["a", "b"]),
    ("rl_avm2_ifstrictne", &["a", "b"]),
    ("rl_avm2_iftrue", &["a"]),
    ("rl_avm2_iffalse", &["a"]),
    ("rl_avm2_lookupswitch", &["index"]),
];

/// The value helper the lifted code calls besides the primitives:
/// ECMAScript `%` on two doubles' bits (C `fmod`), defined in the header.
pub const FMOD: &str = "rl_es_fmod";

/// The arguments of primitive `name`, if it is one.
pub fn primitive(name: &str) -> Option<&'static [&'static str]> {
    PRIMITIVES
        .iter()
        .find(|(n, _)| *n == name)
        .map(|(_, args)| *args)
}

/// The frontend of the methods of one ABC file, whose largest register
/// window has `slots` slots.
#[derive(Clone, Copy, Debug)]
pub struct Avm2 {
    slots: u32,
}

impl Avm2 {
    /// The frontend for windows of up to `slots` slots (at most
    /// [`regs::MAX_SLOTS`]).
    pub fn new(slots: u32) -> Avm2 {
        Avm2 { slots }
    }

    /// The slots of the register file.
    pub fn slots(&self) -> u32 {
        self.slots
    }
}

fn effect(op: &Op) -> bool {
    match op {
        Op::Intrinsic(call) => !call.is_pure(),
        Op::Set(..)
        | Op::Load { .. }
        | Op::Store { .. }
        | Op::LoadExclusive { .. }
        | Op::StoreExclusive { .. }
        | Op::ClearExclusive
        | Op::Fence(_)
        | Op::Guard(..)
        | Op::Tick(_)
        | Op::TickIf(..)
        | Op::IoLoad { .. }
        | Op::IoStore { .. }
        | Op::Sync => true,
        _ => false,
    }
}

fn nothing() -> Inst {
    Inst {
        op: Op::Const(Konst::new(0)),
        width: Some(Width::W1),
    }
}

/// Moves the domain-memory registers of a window of `slots` slots to the
/// file of `into` slots.
fn widen(b: &mut Block, slots: u32, into: u32) {
    if slots == into {
        return;
    }
    let map = |r: Reg| {
        if r == regs::domain_base(slots) {
            regs::domain_base(into)
        } else if r == regs::domain_len(slots) {
            regs::domain_len(into)
        } else {
            r
        }
    };
    for i in &mut b.insts {
        match &mut i.op {
            Op::Get(r) => *r = map(*r),
            Op::Set(r, _) => *r = map(*r),
            _ => {}
        }
    }
    b.regs = regs::window(into);
}

/// Splits a block that opens with slow-path guards into a test block at
/// its address, which goes to the instruction's slow block when any guard
/// holds, and the rest at the address with [`BODY`] set.
fn split(b: Block) -> Result<Vec<Block>, &'static str> {
    let mut conds = Vec::new();
    let mut last = None;
    for (i, inst) in b.insts.iter().enumerate() {
        if let Op::Guard(c, code) = inst.op {
            if code != TRAP_SLOW {
                return Err("a guard of another kind than the slow path");
            }
            conds.push(c);
            last = Some(i);
        }
    }
    let Some(last) = last else {
        return Ok(vec![b]);
    };
    if b.insts[..last]
        .iter()
        .any(|i| effect(&i.op) && !matches!(i.op, Op::Guard(..)))
    {
        return Err("an effect before a slow-path guard");
    }
    let unguard = |insts: &mut [Inst]| {
        for i in insts {
            if matches!(i.op, Op::Guard(..)) {
                *i = nothing();
            }
        }
    };
    let mut test = b.insts[..=last].to_vec();
    unguard(&mut test);
    let mut cond = conds[0];
    for c in &conds[1..] {
        test.push(Inst {
            op: Op::Bin(BinOp::Or, cond, *c),
            width: Some(Width::W1),
        });
        cond = Value(test.len() as u32 - 1);
    }
    let pc = b.pc;
    let mut body = b;
    unguard(&mut body.insts);
    let head = Block {
        regs: body.regs,
        addr_width: body.addr_width,
        pc,
        len: body.len,
        insts: test,
        exit: Exit {
            next: Next::Select {
                cond,
                taken: pc | crate::SLOW,
                not_taken: pc | BODY,
            },
            flow: Flow::Jump,
        },
        bank: None,
    };
    body.pc = pc | BODY;
    body.len = 0;
    Ok(vec![head, body])
}

/// Makes the blocks of a body at `base` lifted with a window of `slots`
/// slots ([`crate::lift_body`]) ready for the emit with [`Avm2::new`]`(
/// into)`: slow-path guards become branches inside the function
/// ([`BODY`]), [`Site::Unwind`] returns `RL_PENDING` through
/// [`TRAP_UNWIND`], and the domain-memory registers move to the file of
/// `into` slots.
///
/// # Errors
///
/// A block whose guards do not open it, or that the IR checks refuse
/// after the rewrite.
pub fn prepare(
    blocks: BTreeMap<u64, Block>,
    slots: u32,
    into: u32,
    base: u64,
) -> Result<BTreeMap<u64, Block>, String> {
    let unwind = Site::Unwind.address(base);
    let mut out = BTreeMap::new();
    for (pc, mut b) in blocks {
        widen(&mut b, slots, into);
        if pc == unwind {
            b.exit = Exit {
                next: Next::Const(pc),
                flow: Flow::Trap(TRAP_UNWIND),
            };
        }
        for b in split(b).map_err(|e| format!("block {pc:#x}: {e}"))? {
            b.verify()
                .map_err(|e| format!("block {:#x}: {e:?}", b.pc))?;
            out.insert(b.pc, b);
        }
    }
    Ok(out)
}

/// The targets of a block's computed exit: every constant its value
/// selects from.
pub fn dynamic_targets(b: &Block) -> Vec<u64> {
    let Next::Dynamic(v) = b.exit.next else {
        return Vec::new();
    };
    let mut out = Vec::new();
    let mut work = vec![v];
    while let Some(v) = work.pop() {
        match &b.insts[v.index()].op {
            Op::Select(_, x, y) => {
                work.push(*x);
                work.push(*y);
            }
            Op::Const(k) => out.push(k.get() as u64),
            _ => {}
        }
    }
    out.sort_unstable();
    out.dedup();
    out
}

fn intrinsics() -> &'static [IntrinsicSig] {
    static LIST: OnceLock<Vec<IntrinsicSig>> = OnceLock::new();
    LIST.get_or_init(|| {
        let mut v: Vec<IntrinsicSig> = PRIMITIVES
            .iter()
            .map(|(name, args)| IntrinsicSig {
                name,
                args: args.len(),
                result: *name != "rl_avm2_take_exception",
            })
            .collect();
        v.push(IntrinsicSig {
            name: FMOD,
            args: 2,
            result: true,
        });
        v
    })
}

fn fp_name(op: FpOp, from: Width, to: Width) -> Option<String> {
    let (f, t) = (from.bits(), to.bits());
    let float = |w: u32| w == 32 || w == 64;
    let int = |w: u32| matches!(w, 8 | 16 | 32 | 64);
    Some(match op {
        FpOp::Add if float(f) => format!("f{f}_add"),
        FpOp::Sub if float(f) => format!("f{f}_sub"),
        FpOp::Mul if float(f) => format!("f{f}_mul"),
        FpOp::Div if float(f) => format!("f{f}_div"),
        FpOp::RoundInt(FpRound::Zero) if float(f) => format!("f{f}_trunc"),
        FpOp::ToSInt(FpRound::Zero) if float(f) && int(t) => format!("f{f}_s{t}"),
        FpOp::FromSInt if int(f) && float(t) => format!("s{f}_f{t}"),
        FpOp::FromUInt if int(f) && float(t) => format!("u{f}_f{t}"),
        FpOp::Convert if float(f) && float(t) && f != t => format!("f{f}_f{t}"),
        _ => return None,
    })
}

impl Frontend for Avm2 {
    fn granule(&self) -> u64 {
        1
    }

    fn regs(&self) -> RegFile {
        regs::window(self.slots)
    }

    fn stack_pointer(&self) -> Option<Reg> {
        None
    }

    fn preserved(&self) -> Vec<Reg> {
        Vec::new()
    }

    fn lift(&self, _bytes: &[u8], _pc: u64) -> Result<Block, LiftFailure> {
        Err(LiftFailure {
            insn: 0,
            message: "AVM2 bodies are verified and lifted whole (relift_cpu_avm2::lift_body)"
                .into(),
        })
    }

    fn abi_headers(&self) -> &'static [&'static str] {
        &[HEADER_NAME]
    }

    fn home(&self, reg: Reg) -> Home {
        let i = u32::from(reg.0);
        Home::Field(if reg == regs::domain_base(self.slots) {
            "c->dm_base".into()
        } else if reg == regs::domain_len(self.slots) {
            "c->dm_len".into()
        } else if i.is_multiple_of(2) {
            format!("c->w[{}].tag", i / 2)
        } else {
            format!("c->w[{}].payload", i / 2)
        })
    }

    fn intrinsic(&self, name: &str, args: &[String]) -> Option<String> {
        if name == FMOD && args.len() == 2 {
            return Some(format!("rl_es_fmod({}, {})", args[0], args[1]));
        }
        let params = primitive(name)?;
        if params.len() != args.len() {
            return None;
        }
        let mut all = vec!["c".to_string()];
        all.extend(args.iter().map(|a| format!("(uint32_t)({a})")));
        Some(format!("{name}({})", all.join(", ")))
    }

    fn intrinsic_list(&self) -> &'static [IntrinsicSig] {
        intrinsics()
    }

    fn trap(&self, code: u32) -> String {
        match code {
            TRAP_UNWIND => "RL_PENDING".into(),
            _ => format!("(int)rl_avm2_undefined(c, UINT64_C(0), UINT64_C({code:#x}))"),
        }
    }

    fn undefined(&self, pc: u64, insn: u64) -> String {
        format!("(int)rl_avm2_undefined(c, UINT64_C({pc:#x}), UINT64_C({insn:#x}))")
    }

    fn monitor(&self) -> &'static str {
        "0"
    }

    fn fp(
        &self,
        op: FpOp,
        from: Width,
        to: Width,
        args: &[String],
        _reg: &dyn Fn(Reg) -> String,
    ) -> Option<String> {
        let name = fp_name(op, from, to)?;
        Some(format!("rl_avm2_{name}({})", args.join(", ")))
    }

    fn crypto(&self, _op: CryptoOp, _arg: &str) -> Option<String> {
        None
    }

    fn fp_state(&self) -> Vec<Reg> {
        Vec::new()
    }

    fn guard_state(&self, _code: u32) -> Option<Reg> {
        None
    }

    fn guard_slow(&self, _code: u32, _pc: u64, _insn: u64) -> Option<String> {
        None
    }
}

/// The name the lifted C includes the ABI header by.
pub const HEADER_NAME: &str = "rl_avm2.h";

const HEAD: &str = r#"/**
 * @file rl_avm2.h
 * @brief The C ABI between relift-emitted AVM2 methods and the Flash
 * runtime that implements the primitives (cpus/avm2/README.md). Generated
 * by relift_cpu_avm2::frontend::header(); cpus/avm2/tests/abi.rs checks the
 * committed copy.
 *
 * A lifted method is an rl_fn, uint64_t f(rl_ctx *c, uint8_t *mem), run
 * on a context the runtime makes for the call: w points at the method's
 * register window (slot i is local i below num_locals, then the operand
 * stack, then the local scope stack), slots is its length. The method reads
 * and writes the window only through c->w, never caching a slot across a
 * primitive call. It returns RL_OK with the result in slot 0 (returnvalue;
 * returnvoid leaves undefined there), or RL_PENDING with an exception
 * pending in the runtime. A domain-memory access reads or writes the bytes
 * at mem + dm_base + address; dm_len is the domain memory's length.
 *
 * Every primitive takes the context and its lift-time arguments (slot
 * numbers, pool indexes, counts) and returns a status: RL_OK, RL_PENDING,
 * or RL_AVM2_TAKEN + i for a branch's slow primitive that took the branch
 * (lookupswitch: case i).
 */
#ifndef RL_AVM2_H
#define RL_AVM2_H

#include <relift/memory_le.h>

#include <math.h>
#include <stdint.h>
#include <string.h>

/** @brief The status of a branch's slow primitive that took the branch; RL_AVM2_TAKEN + i for lookupswitch case i. */
#define RL_AVM2_TAKEN 2u

/** @brief One window slot: Ruffle's Value discriminant (bit 7 is the with flag of a scope slot) and its payload (an int, a double's bits or a runtime handle). */
typedef struct rl_avm2_slot {
    uint8_t tag;
    uint64_t payload;
} rl_avm2_slot;

/** @brief The context of one call of a lifted method. */
struct rl_ctx {
    /** @brief The core's block (rl_ctx_common). */
    rl_pending pend;
    RL_PTR(struct rl_thread *, thread);
    RL_PTR(rl_fn *, disp_table);
    uint64_t disp_lo;
    uint64_t disp_count;
    /** @brief The register window. */
    RL_PTR(rl_avm2_slot *, w);
    /** @brief Its length in slots. */
    uint32_t slots;
    /** @brief The domain memory's length in bytes. */
    uint32_t dm_len;
    /** @brief The domain memory's base, added to mem. */
    uint64_t dm_base;
    /** @brief Target of a computed transfer. */
    uint64_t pc;
    /** @brief The runtime's own state for the call. */
    RL_PTR(void *, host);
};

/** @brief The dispatch entries lifted code names are this layer's own symbols. */
#define rl_dispatch_miss rl_avm2_dispatch_miss
#define rl_dispatch_jump_miss rl_avm2_dispatch_miss

/** @brief Reports a computed transfer to an address no block of the method has (c->pend.pc the site); returns RL_PENDING. */
RL_RUNTIME_API uint64_t rl_avm2_dispatch_miss(rl_ctx *c, uint8_t *mem);

/** @brief Every computed transfer stays inside its method, whose C switches to the target: none goes through dispatch. */
static inline rl_fn rl_jump_find(rl_ctx *c, uint64_t target) { (void)c; (void)target; return NULL; }
static inline rl_fn rl_indirect(rl_ctx *c, uint64_t target) { (void)c; (void)target; return rl_dispatch_miss; }

/** @brief One method of an ABC file's table: its index in the ABC's method list, its window length, whether it is a stop entry (the method did not verify or lift; fn reports it), and the function. */
typedef struct rl_avm2_method {
    uint32_t method;
    uint32_t slots;
    uint32_t stop;
    rl_fn fn;
} rl_avm2_method;

/** @brief The methods of one ABC file, keyed by the SHA-256 of its exact bytes (a DoAbc or DoAbc2 tag's data after flags and name), sorted by method index. */
typedef struct rl_avm2_table {
    uint8_t sha256[32];
    uint32_t count;
    const rl_avm2_method *methods;
} rl_avm2_table;

/** @brief Reports that method `method` of the ABC file with hash `sha256` was not lifted, for `reason`, and makes that a pending stop; returns RL_PENDING. */
RL_RUNTIME_API uint64_t rl_avm2_stop(rl_ctx *c, const uint8_t *sha256, uint32_t method, const char *reason);
/** @brief Reports a block the emitter could not write (guest address pc, raw unit insn); returns RL_PENDING. */
RL_RUNTIME_API uint32_t rl_avm2_undefined(rl_ctx *c, uint64_t pc, uint64_t insn);

static inline double rl_avm2_d(uint64_t b) { double f; memcpy(&f, &b, 8); return f; }
static inline uint64_t rl_avm2_db(double f) { uint64_t b; memcpy(&b, &f, 8); return b; }
static inline float rl_avm2_s(uint32_t b) { float f; memcpy(&f, &b, 4); return f; }
static inline uint32_t rl_avm2_sb(float f) { uint32_t b; memcpy(&b, &f, 4); return b; }

/** @brief ECMAScript % on two doubles' bits: C fmod (ECMA-262 11.5.3). */
static inline uint64_t rl_es_fmod(uint64_t a, uint64_t b) { return rl_avm2_db(fmod(rl_avm2_d(a), rl_avm2_d(b))); }
"#;

const TAIL: &str = "\n#endif\n";

fn fp_helpers(t: &mut String) {
    t.push_str("\n/** @brief The IEEE operations of the IR (FpOp): round to nearest even, truncating conversions saturate and give 0 for NaN. */\n");
    for (f, ty, to, from) in [
        (32, "uint32_t", "rl_avm2_sb", "rl_avm2_s"),
        (64, "uint64_t", "rl_avm2_db", "rl_avm2_d"),
    ] {
        for (op, c) in [("add", '+'), ("sub", '-'), ("mul", '*'), ("div", '/')] {
            let _ = writeln!(
                t,
                "static inline {ty} rl_avm2_f{f}_{op}({ty} a, {ty} b) {{ return {to}({from}(a) {c} {from}(b)); }}"
            );
        }
        let trunc = if f == 32 { "truncf" } else { "trunc" };
        let _ = writeln!(
            t,
            "static inline {ty} rl_avm2_f{f}_trunc({ty} a) {{ return {to}({trunc}({from}(a))); }}"
        );
        for n in [8u32, 16, 32, 64] {
            let (lo, hi) = (
                format!("-{}.0", 1u128 << (n - 1)),
                format!("{}.0", 1u128 << (n - 1)),
            );
            let _ = writeln!(
                t,
                "static inline uint{n}_t rl_avm2_f{f}_s{n}({ty} a) {{ double x = (double){from}(a); if (x != x) return 0; if (x >= {hi}) return (uint{n}_t)INT{n}_MAX; if (x < {lo}) return (uint{n}_t)INT{n}_MIN; return (uint{n}_t)(int{n}_t)x; }}"
            );
            let _ = writeln!(
                t,
                "static inline {ty} rl_avm2_s{n}_f{f}(uint{n}_t a) {{ return {to}(({})(int{n}_t)a); }}",
                if f == 32 { "float" } else { "double" }
            );
            let _ = writeln!(
                t,
                "static inline {ty} rl_avm2_u{n}_f{f}(uint{n}_t a) {{ return {to}(({})a); }}",
                if f == 32 { "float" } else { "double" }
            );
        }
    }
    t.push_str("static inline uint64_t rl_avm2_f32_f64(uint32_t a) { return rl_avm2_db((double)rl_avm2_s(a)); }\n");
    t.push_str("static inline uint32_t rl_avm2_f64_f32(uint64_t a) { return rl_avm2_sb((float)rl_avm2_d(a)); }\n");
}

/// The text of the ABI header (`runtime/guests/flash/include/rl_avm2.h`):
/// the context, the method table and a prototype for every primitive of
/// [`PRIMITIVES`].
pub fn header() -> String {
    let mut t = String::from(HEAD);
    fp_helpers(&mut t);
    t.push_str("\n/** @brief The primitives (cpus/avm2/README.md): each returns a status. */\n");
    for (name, args) in PRIMITIVES {
        let mut params = vec!["rl_ctx *c".to_string()];
        params.extend(args.iter().map(|a| format!("uint32_t {a}")));
        let _ = writeln!(t, "RL_RUNTIME_API uint32_t {name}({});", params.join(", "));
    }
    t.push_str(TAIL);
    t
}
