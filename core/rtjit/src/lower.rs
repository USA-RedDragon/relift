//! Lowering a trace of IR blocks (one block per guest instruction, as the
//! run-time code engine decodes them) to one Cranelift function.
//!
//! The function is `uint64_t f(Env *env)`: it runs the
//! trace's instructions from the beginning on the guest registers at `env.regs`
//! (one `u128` slot per register-file slot, the engine's state) and guest
//! memory at `env.mem` plus the guest address, and returns why it stopped
//! ([`Stop`]). Every operation means what `relift_ir::interp` says it means:
//!
//! - a value of width `w` lives in the smallest Cranelift integer type that
//!   holds it, with every bit above `w` zero, as the interpreter keeps it;
//! - an instruction's register writes are stored when the instruction
//!   reaches its exit, after its last memory access, so a fault or a guard
//!   leaves the registers as they were before it (stores before the fault
//!   have happened, as in the interpreter);
//! - operations whose exact meaning is long (division, floating point, lane
//!   operations, cipher steps, intrinsics) call the reference functions
//!   through `env.call` ([`slow`]), so they cannot differ;
//! - after an instruction that may write memory the function compares the
//!   code write counter at `env.epoch` with `env.epoch0` and returns
//!   [`Stop::Check`] when code may have changed, so the engine checks the
//!   trace's bytes as the interpreter does after every such instruction.
//!
//! The code of each instruction carries the instruction's index as its
//! source location ([`Compiled::map`]), so a host fault inside the code
//! names the guest instruction it happened in.

use std::collections::BTreeMap;

use cranelift_codegen::ir::condcodes::IntCC;
use cranelift_codegen::ir::immediates::Offset32;
use cranelift_codegen::ir::types::{I8, I16, I32, I64, I128};
use cranelift_codegen::ir::{
    AbiParam, AtomicRmwOp, Function, InstBuilder, MemFlagsData, Signature, SourceLoc,
    StackSlotData, StackSlotKind, Type, UserFuncName, Value as CValue,
};
use cranelift_frontend::{FunctionBuilder, FunctionBuilderContext};
use relift_ir::{
    AtomicOp, BinOp, Block, CmpOp, Endian, ExtKind, Flow, Next, Op, Order, UnOp, Value, Width,
};

use crate::backend::{Backend, Error};

/// How a run of a compiled trace ended: the kind in the high 32 bits of the
/// function's result, the instruction's index in the low 32.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Stop {
    /// Instruction `i` reached its exit and execution leaves the trace
    /// there (a transfer, or the trace's last instruction): `env.next`
    /// holds the next program counter.
    End(u32),
    /// A guard of instruction `i` failed (`env.code` holds its code); the
    /// instruction wrote nothing.
    Guard(u32),
    /// Instruction `i` reached its exit, may have written memory, and the
    /// code write counter moved: `env.next` holds the next program counter.
    Check(u32),
    /// `env.call` failed for instruction `i` (an intrinsic the host does
    /// not know); the instruction wrote no register.
    Error(u32),
}

const K_END: u64 = 0;
const K_GUARD: u64 = 1;
const K_CHECK: u64 = 2;
const K_ERROR: u64 = 3;

impl Stop {
    /// The stop a compiled function's result means.
    pub fn from_raw(r: u64) -> Stop {
        let i = r as u32;
        match r >> 32 {
            K_END => Stop::End(i),
            K_GUARD => Stop::Guard(i),
            K_CHECK => Stop::Check(i),
            _ => Stop::Error(i),
        }
    }
}

/// The helper a compiled trace calls for operations it does not lower:
/// `call(env, insn, op, args, out)` evaluates operation `op` of instruction
/// `insn` on `args` (its operands in [`Op::operands`] order, each a `u128`)
/// into `*out`; 0, or nonzero when it cannot.
pub type Helper = *const core::ffi::c_void;

/// What a compiled trace runs on (offsets are part of the code).
#[repr(C)]
#[derive(Debug)]
pub struct Env {
    /// The guest registers, one `u128` per register-file slot.
    pub regs: *mut u128,
    /// Added to every guest address (0 for a guest whose addresses are the
    /// host's).
    pub mem: u64,
    /// The code write counter.
    pub epoch: *const u64,
    /// Its value when the engine last found the trace current.
    pub epoch0: u64,
    /// Out: the next program counter.
    pub next: u64,
    /// Out: the code of a failed guard.
    pub code: u32,
    /// Reserved.
    pub pad: u32,
    /// The helper for operations the code does not lower.
    pub call: Helper,
    /// The helper's data.
    pub data: *mut core::ffi::c_void,
}

const ENV_REGS: i32 = 0;
const ENV_MEM: i32 = 8;
const ENV_EPOCH: i32 = 16;
const ENV_EPOCH0: i32 = 24;
const ENV_NEXT: i32 = 32;
const ENV_CODE: i32 = 40;
const ENV_CALL: i32 = 48;

/// A trace as host machine code.
#[derive(Clone, Debug)]
pub struct Compiled {
    /// Position-independent code, entered at offset 0.
    pub code: Vec<u8>,
    /// For each range of code that belongs to one instruction: its start
    /// and end offsets and the instruction's index, sorted by start.
    pub map: Vec<(u32, u32, u32)>,
}

impl Compiled {
    /// The instruction whose code holds `offset`.
    pub fn insn_at(&self, offset: u32) -> Option<u32> {
        let i = self.map.partition_point(|&(s, _, _)| s <= offset);
        let (s, e, n) = *self.map.get(i.checked_sub(1)?)?;
        (offset >= s && offset < e).then_some(n)
    }
}

/// Why a trace was not lowered: it uses an operation the compiled tier
/// does not take (the engine runs such a trace in its interpreter).
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Unsupported(pub String);

fn ty_of(w: Width) -> Type {
    match w.bits() {
        0..=8 => I8,
        9..=16 => I16,
        17..=32 => I32,
        33..=64 => I64,
        _ => I128,
    }
}

/// Whether the instruction may write memory (a store, an atomic, an
/// intrinsic): the code write counter is compared after it.
pub fn may_write(b: &Block) -> bool {
    b.insts.iter().any(|i| {
        matches!(
            i.op,
            Op::Store { .. }
                | Op::StoreExclusive { .. }
                | Op::IoStore { .. }
                | Op::Intrinsic(_)
                | Op::AtomicRmw { .. }
                | Op::CompareSwap { .. }
        )
    })
}

/// Whether the trace can be lowered.
///
/// # Errors
///
/// It uses an operation with state the compiled tier does not keep (the
/// exclusive monitor, device accesses).
pub fn check(blocks: &[Block]) -> Result<(), Unsupported> {
    for b in blocks {
        for i in &b.insts {
            match &i.op {
                Op::LoadExclusive { .. }
                | Op::StoreExclusive { .. }
                | Op::ClearExclusive
                | Op::IoLoad { .. }
                | Op::IoStore { .. } => {
                    return Err(Unsupported(format!("{:?}", i.op)));
                }
                Op::Load { endian, .. } | Op::Store { endian, .. } if *endian == Endian::Big => {
                    return Err(Unsupported("a big-endian access".into()));
                }
                Op::AtomicRmw { endian, .. } | Op::CompareSwap { endian, .. } => {
                    let n = i.width.map_or(0, Width::bits);
                    if *endian == Endian::Big || !matches!(n, 8 | 16 | 32 | 64 | 128) {
                        return Err(Unsupported("an atomic of this size".into()));
                    }
                    if n == 128 && matches!(i.op, Op::AtomicRmw { .. }) {
                        return Err(Unsupported("a 128-bit atomic read-modify-write".into()));
                    }
                }
                _ => {}
            }
        }
    }
    Ok(())
}

struct Lower<'a, 'b> {
    b: &'a mut FunctionBuilder<'b>,
    ptr: Type,
    /// A guest access: may trap.
    mf: MemFlagsData,
    /// An access of the context, the stack or the registers: never traps.
    tf: MemFlagsData,
    /// A load of the code write counter.
    nf: MemFlagsData,
    regs: CValue,
    mem: CValue,
    env: CValue,
    call: CValue,
    sig: cranelift_codegen::ir::SigRef,
    args: cranelift_codegen::ir::StackSlot,
    out: cranelift_codegen::ir::StackSlot,
    checked_mem: bool,
}

impl Lower<'_, '_> {
    fn konst(&mut self, ty: Type, v: u128) -> CValue {
        if ty == I128 {
            let lo = self.b.ins().iconst(I64, v as u64 as i64);
            let hi = self.b.ins().iconst(I64, (v >> 64) as u64 as i64);
            self.b.ins().iconcat(lo, hi)
        } else {
            let m = if ty.bits() == 64 {
                u64::MAX
            } else {
                (1u64 << ty.bits()) - 1
            };
            self.b.ins().iconst(ty, ((v as u64) & m) as i64)
        }
    }

    /// `v` (of type `ty`) with every bit from `w` up cleared.
    fn mask(&mut self, v: CValue, ty: Type, w: u32) -> CValue {
        if w >= ty.bits() {
            return v;
        }
        if ty == I128 {
            let m = self.konst(I128, Width::new(w).mask());
            self.b.ins().band(v, m)
        } else {
            let m = self.konst(ty, (1u128 << w) - 1);
            self.b.ins().band(v, m)
        }
    }

    /// `v` of type `from` as type `to`: zero extended or truncated.
    fn resize(&mut self, v: CValue, from: Type, to: Type) -> CValue {
        if from == to {
            v
        } else if to.bits() > from.bits() {
            self.b.ins().uextend(to, v)
        } else {
            self.b.ins().ireduce(to, v)
        }
    }

    /// `v` (type `ty`, width `w`) sign extended to the whole of `ty`.
    fn sx(&mut self, v: CValue, ty: Type, w: u32) -> CValue {
        if w >= ty.bits() {
            return v;
        }
        let sh = self.konst(I32, u128::from(ty.bits() - w));
        let l = self.b.ins().ishl(v, sh);
        self.b.ins().sshr(l, sh)
    }

    fn host_addr(&mut self, a: CValue, aty: Type, aw: u32) -> CValue {
        let a = self.mask(a, aty, aw);
        let a = self.resize(a, aty, self.ptr);
        self.b.ins().iadd(self.mem, a)
    }

    fn shl(&mut self, v: CValue, n: u32) -> CValue {
        let k = self.konst(I32, u128::from(n));
        self.b.ins().ishl(v, k)
    }

    fn ushr(&mut self, v: CValue, n: u32) -> CValue {
        let k = self.konst(I32, u128::from(n));
        self.b.ins().ushr(v, k)
    }

    /// A little-endian load of `n` bytes at `p`, as type `ty`.
    fn load(&mut self, p: CValue, n: u32, ty: Type) -> CValue {
        let f = self.mf;
        if matches!(n, 1 | 2 | 4 | 8 | 16) {
            let t = ty_of(Width::new(n * 8));
            let v = self.b.ins().load(t, f, p, 0);
            return self.resize(v, t, ty);
        }
        let mut acc = self.konst(ty, 0);
        let mut off = 0u32;
        while off < n {
            let left = n - off;
            let c = [8u32, 4, 2, 1]
                .into_iter()
                .find(|c| *c <= left)
                .unwrap_or(1);
            let t = ty_of(Width::new(c * 8));
            let v = self.b.ins().load(t, f, p, Offset32::new(off as i32));
            let v = self.resize(v, t, ty);
            let v = if off == 0 { v } else { self.shl(v, off * 8) };
            acc = self.b.ins().bor(acc, v);
            off += c;
        }
        acc
    }

    /// A little-endian store of the low `n` bytes of `v` (type `ty`) at `p`.
    fn store(&mut self, p: CValue, v: CValue, n: u32, ty: Type) {
        let f = self.mf;
        if matches!(n, 1 | 2 | 4 | 8 | 16) {
            let t = ty_of(Width::new(n * 8));
            let x = self.resize(v, ty, t);
            self.b.ins().store(f, x, p, 0);
            return;
        }
        let mut off = 0u32;
        while off < n {
            let left = n - off;
            let c = [8u32, 4, 2, 1]
                .into_iter()
                .find(|c| *c <= left)
                .unwrap_or(1);
            let t = ty_of(Width::new(c * 8));
            let s = if off == 0 { v } else { self.ushr(v, off * 8) };
            let x = self.resize(s, ty, t);
            self.b.ins().store(f, x, p, Offset32::new(off as i32));
            off += c;
        }
    }

    /// Calls `env.call` for operation `op` of instruction `insn` on `args`
    /// (values with their types); the result as type `ty`, and the helper's
    /// status (nonzero when it failed).
    fn slow(&mut self, insn: u32, op: u32, args: &[(CValue, Type)], ty: Type) -> (CValue, CValue) {
        let ap = self.b.ins().stack_addr(self.ptr, self.args, 0);
        let op_ = self.b.ins().stack_addr(self.ptr, self.out, 0);
        for (k, (v, t)) in args.iter().enumerate() {
            let x = self.resize(*v, *t, I128);
            self.b.ins().store(self.tf, x, ap, (k * 16) as i32);
        }
        let i = self.b.ins().iconst(I32, i64::from(insn));
        let o = self.b.ins().iconst(I32, i64::from(op));
        let call = self
            .b
            .ins()
            .call_indirect(self.sig, self.call, &[self.env, i, o, ap, op_]);
        let rc = self.b.inst_results(call)[0];
        let r = self.b.ins().load(ty, self.tf, op_, 0);
        (r, rc)
    }
}

/// Lowers `blocks` (a trace: each a guest instruction, run in order while
/// each falls through to the next) to a function for `be`'s host.
///
/// # Errors
///
/// The trace uses an operation the compiled tier does not take, or
/// Cranelift fails.
pub fn lower(be: &Backend, blocks: &[Block]) -> Result<Function, Error> {
    let mut func = Function::new();
    lower_into(
        be,
        blocks,
        false,
        &mut func,
        &mut FunctionBuilderContext::new(),
    )?;
    Ok(func)
}

fn lower_into(
    be: &Backend,
    blocks: &[Block],
    checked_mem: bool,
    func: &mut Function,
    scratch: &mut FunctionBuilderContext,
) -> Result<(), Error> {
    if checked_mem
        && blocks
            .iter()
            .flat_map(|b| &b.insts)
            .any(|i| matches!(i.op, Op::AtomicRmw { .. } | Op::CompareSwap { .. }))
    {
        return Err(Error::Unsupported(
            "checked atomics must use the interpreter".into(),
        ));
    }
    check(blocks).map_err(|u| Error::Unsupported(u.0))?;
    let ptr = be.pointer();
    func.name = UserFuncName::user(0, 0);
    func.signature.call_conv = be.call_conv();
    func.signature.params.push(AbiParam::new(ptr));
    func.signature.returns.push(AbiParam::new(I64));
    let mut b = FunctionBuilder::new(func, scratch);
    let max_args = blocks
        .iter()
        .flat_map(|bl| bl.insts.iter())
        .map(|i| i.op.operands().len())
        .max()
        .unwrap_or(0)
        .max(1);
    let args = b.create_sized_stack_slot(StackSlotData::new(
        StackSlotKind::ExplicitSlot,
        (max_args * 16) as u32,
        4,
    ));
    let out = b.create_sized_stack_slot(StackSlotData::new(StackSlotKind::ExplicitSlot, 16, 4));
    let mut hsig = Signature::new(be.call_conv());
    for t in [ptr, I32, I32, ptr, ptr] {
        hsig.params.push(AbiParam::new(t));
    }
    hsig.returns.push(AbiParam::new(I32));
    let hsig = b.import_signature(hsig);

    let entry = b.create_block();
    b.append_block_params_for_function_params(entry);
    let insn_blocks: Vec<_> = blocks.iter().map(|_| b.create_block()).collect();
    b.switch_to_block(entry);
    b.set_srcloc(SourceLoc::default());
    let env = b.block_params(entry)[0];
    let mf = MemFlagsData::new();
    let tf = MemFlagsData::trusted();
    let nf = MemFlagsData::new().with_notrap().with_aligned(true);
    let regs = b.ins().load(ptr, tf, env, ENV_REGS);
    let mem = b.ins().load(ptr, tf, env, ENV_MEM);
    let epoch_p = b.ins().load(ptr, tf, env, ENV_EPOCH);
    let epoch0 = b.ins().load(I64, tf, env, ENV_EPOCH0);
    let call = b.ins().load(ptr, tf, env, ENV_CALL);
    b.ins().jump(insn_blocks[0], &[]);

    let mut l = Lower {
        b: &mut b,
        ptr,
        mf,
        tf,
        nf,
        regs,
        mem,
        env,
        call,
        sig: hsig,
        args,
        out,
        checked_mem,
    };
    let mut pending = Pending::new();
    let plan = register_plan(blocks);
    for (n, blk) in blocks.iter().enumerate() {
        let n32 = n as u32;
        l.b.switch_to_block(insn_blocks[n]);
        l.b.set_srcloc(SourceLoc::new(n32 + 1));
        lower_insn(&mut l, &mut pending, blk, n32, (epoch_p, epoch0), &plan[n])?;
        // Checked hosts can track code by bytes rather than a write epoch.
        // Return before executing another instruction so the engine can recheck.
        if checked_mem && may_write(blk) {
            flush(&mut l, &pending);
            pending.clear();
            ret_kind(&mut l, K_CHECK, n32);
            continue;
        }
        match blocks.get(n + 1).map(|b| b.pc) {
            Some(to)
                if matches!(blk.exit.flow, Flow::Jump | Flow::Call { .. })
                    && blk.exit.next == Next::Const(to) =>
            {
                l.b.ins().jump(insn_blocks[n + 1], &[]);
            }
            Some(to) if matches!(blk.exit.next, Next::Select { .. }) => {
                let actual = l.b.ins().load(I64, tf, env, ENV_NEXT);
                let want = l.b.ins().iconst(I64, to as i64);
                let same = l.b.ins().icmp(IntCC::Equal, actual, want);
                let exit = l.b.create_block();
                l.b.ins().brif(same, insn_blocks[n + 1], &[], exit, &[]);
                l.b.switch_to_block(exit);
                flush(&mut l, &pending);
                ret_kind(&mut l, K_END, n32);
            }
            _ => {
                flush(&mut l, &pending);
                pending.clear();
                ret_kind(&mut l, K_END, n32);
            }
        }
    }
    b.seal_all_blocks();
    b.finalize(be.frontend_config());
    Ok(())
}

fn checked_access(
    l: &mut Lower<'_, '_>,
    n: u32,
    k: usize,
    args: &[(CValue, Type)],
    ty: Type,
) -> CValue {
    let (result, rc) = l.slow(n, k as u32, args, ty);
    let fail = l.b.create_block();
    let cont = l.b.create_block();
    l.b.ins().brif(rc, fail, &[], cont, &[]);
    l.b.switch_to_block(fail);
    ret_kind(l, K_ERROR, n);
    l.b.switch_to_block(cont);
    result
}

fn ret_kind(l: &mut Lower<'_, '_>, kind: u64, n: u32) {
    let r = l.b.ins().iconst(I64, ((kind << 32) | u64::from(n)) as i64);
    l.b.ins().return_(&[r]);
}

// Committed guest registers that have not yet been stored in the context.
// This map represents the uninterrupted path; side exits publish a snapshot
// without changing what remains pending on that path.
type Pending = BTreeMap<usize, (CValue, Type)>;

fn flush(l: &mut Lower<'_, '_>, pending: &Pending) {
    for (&slot, &(value, ty)) in pending {
        let whole = l.resize(value, ty, I128);
        l.b.ins().store(l.tf, whole, l.regs, (slot * 16) as i32);
    }
}

fn can_fault(op: &Op) -> bool {
    matches!(
        op,
        Op::Load { .. }
            | Op::Store { .. }
            | Op::AtomicRmw { .. }
            | Op::CompareSwap { .. }
            | Op::Intrinsic(_)
    )
}

#[derive(Clone, Copy)]
enum Narrow {
    Value(Value),
    Constant(u128),
}

#[derive(Clone, Copy)]
struct Carry {
    op: BinOp,
    width: u32,
    x: Narrow,
    y: Narrow,
    input: Option<Narrow>,
}

// Match extraction of bit n from an (n+1)-bit sum/difference of
// zero-extended n-bit operands, optionally followed by a single-bit input.
fn carry_out(block: &Block, inst: &relift_ir::Inst) -> Option<Carry> {
    let Op::Extract(value, bit) = inst.op else {
        return None;
    };
    let width = u32::from(bit);
    if inst.width != Some(Width::W1) || !(1..=64).contains(&width) {
        return None;
    }
    let wide = Width::new(width + 1);
    let def = |v: Value| block.insts.get(v.index());
    let bin = |v| match def(v)? {
        i if i.width != Some(wide) => None,
        i => match i.op {
            Op::Bin(op @ (BinOp::Add | BinOp::Sub), a, b) => Some((op, a, b)),
            _ => None,
        },
    };
    let narrow = |v, bits: u32| {
        let i = def(v)?;
        if i.width != Some(wide) {
            return None;
        }
        match i.op {
            Op::Const(c) if c.get() >> bits == 0 => Some(Narrow::Constant(c.get())),
            Op::Concat(hi, lo)
                if matches!(def(hi)?.op, Op::Const(c) if c.get() == 0)
                    && block.width_of(lo)?.bits() <= bits =>
            {
                Some(Narrow::Value(lo))
            }
            Op::Ext(ExtKind::Zero, lo) if block.width_of(lo)?.bits() <= bits => {
                Some(Narrow::Value(lo))
            }
            _ => None,
        }
    };
    let (op, a, b) = bin(value)?;
    if let Some((inner, x, y)) = bin(a)
        && inner == op
        && let Some(input) = narrow(b, 1)
    {
        Some(Carry {
            op,
            width,
            x: narrow(x, width)?,
            y: narrow(y, width)?,
            input: Some(input),
        })
    } else {
        Some(Carry {
            op,
            width,
            x: narrow(a, width)?,
            y: narrow(b, width)?,
            input: None,
        })
    }
}

// Select dependencies after substituting the narrow pattern. A wide sum
// used by anything other than its carry extraction must still be lowered.
/// Simplify verified blocks before compiling. The helper must use these same blocks.
pub fn prepare(blocks: &[Block]) -> Vec<Block> {
    blocks
        .iter()
        .map(|b| relift_ir::opt::dce(&relift_ir::opt::simplify(b)))
        .collect()
}

/// A register is dead only when every continuation overwrites it before a read
/// or observation. All reads precede the instruction's committed writes.
fn register_plan(blocks: &[Block]) -> Vec<Vec<bool>> {
    let mut dead = std::collections::BTreeSet::new();
    let mut plan = vec![Vec::new(); blocks.len()];
    for (n, b) in blocks.iter().enumerate().rev() {
        if may_write(b)
            || !matches!(b.exit.flow, Flow::Jump | Flow::Call { .. })
            || blocks
                .get(n + 1)
                .is_none_or(|next| b.exit.next != Next::Const(next.pc))
        {
            dead.clear();
        }
        let carries: Vec<_> = b.insts.iter().map(|i| carry_out(b, i)).collect();
        let live = carry_liveness(b, &carries, &mut dead);
        for (i, inst) in b.insts.iter().enumerate() {
            if can_fault(&inst.op) || matches!(inst.op, Op::Guard(..)) {
                dead.clear();
                break;
            }
            if let Op::Get(r) = inst.op
                && live[i]
            {
                dead.remove(&r.index());
            }
        }
        plan[n] = live;
    }
    plan
}

fn carry_liveness(
    block: &Block,
    carries: &[Option<Carry>],
    dead: &mut std::collections::BTreeSet<usize>,
) -> Vec<bool> {
    let mut live = vec![false; block.insts.len()];
    match block.exit.next {
        Next::Const(_) => {}
        Next::Dynamic(v) | Next::Select { cond: v, .. } => live[v.index()] = true,
    }
    for (i, inst) in block.insts.iter().enumerate().rev() {
        live[i] |= match inst.op {
            Op::Set(reg, _) => dead.insert(reg.index()),
            _ => inst.op.has_effect() || matches!(inst.op, Op::Intrinsic(_)),
        };
        if !live[i] {
            continue;
        }
        if let Some(c) = carries[i] {
            for v in [Some(c.x), Some(c.y), c.input].into_iter().flatten() {
                if let Narrow::Value(v) = v {
                    live[v.index()] = true;
                }
            }
        } else {
            for v in inst.op.operands() {
                live[v.index()] = true;
            }
        }
    }
    live
}

fn emit_carry(
    l: &mut Lower<'_, '_>,
    c: Carry,
    vals: &[Option<(CValue, Type)>],
) -> Result<CValue, Error> {
    let ty = ty_of(Width::new(c.width));
    let mut narrow = |operand| match operand {
        Narrow::Constant(value) => Ok(l.konst(ty, value)),
        Narrow::Value(value) => {
            let (v, from) = vals[value.index()]
                .ok_or_else(|| Error::Compile("missing carry operand".into()))?;
            Ok::<_, Error>(l.resize(v, from, ty))
        }
    };
    let (x, y) = (narrow(c.x)?, narrow(c.y)?);
    let input = c.input.map(narrow).transpose()?;
    let lt = IntCC::UnsignedLessThan;
    if c.op == BinOp::Sub {
        let borrow = l.b.ins().icmp(lt, x, y);
        if let Some(input) = input {
            let diff = l.b.ins().isub(x, y);
            let diff = l.mask(diff, ty, c.width);
            let extra = l.b.ins().icmp(lt, diff, input);
            Ok(l.b.ins().bor(borrow, extra))
        } else {
            Ok(borrow)
        }
    } else {
        let sum = l.b.ins().iadd(x, y);
        let sum = l.mask(sum, ty, c.width);
        let carry = l.b.ins().icmp(lt, sum, x);
        if let Some(input) = input {
            let total = l.b.ins().iadd(sum, input);
            let total = l.mask(total, ty, c.width);
            let extra = l.b.ins().icmp(lt, total, sum);
            Ok(l.b.ins().bor(carry, extra))
        } else {
            Ok(carry)
        }
    }
}

fn lower_insn(
    l: &mut Lower<'_, '_>,
    pending: &mut Pending,
    blk: &Block,
    n: u32,
    (epoch_p, epoch0): (CValue, CValue),
    live: &[bool],
) -> Result<(), Error> {
    let tf = l.tf;
    let aw = blk.addr_width.bits();
    let aty = ty_of(blk.addr_width);
    let mut vals: Vec<Option<(CValue, Type)>> = Vec::with_capacity(blk.insts.len());
    let mut sets: Vec<(usize, CValue, Type)> = Vec::new();
    let unsup = |m: &str| Error::Unsupported(m.to_string());
    for (k, inst) in blk.insts.iter().enumerate() {
        if !live[k] {
            vals.push(None);
            continue;
        }
        if let Some(c) = carry_out(blk, inst) {
            vals.push(Some((emit_carry(l, c, &vals)?, I8)));
            continue;
        }
        if can_fault(&inst.op) {
            flush(l, pending);
            pending.clear();
        }
        let get = |v: Value, vals: &Vec<Option<(CValue, Type)>>| -> Result<(CValue, Type), Error> {
            vals.get(v.index())
                .copied()
                .flatten()
                .ok_or_else(|| Error::Compile(format!("value {} has no result", v.0)))
        };
        let wid = |v: Value| blk.width_of(v).map_or(1, Width::bits);
        let w = inst.width.map_or(1, Width::bits);
        let ty = ty_of(Width::new(w.max(1)));
        let r: Option<CValue> = match &inst.op {
            Op::Const(c) => Some(l.konst(ty, c.get())),
            Op::Get(reg) => {
                let v = match pending.get(&reg.index()) {
                    Some(&(v, old_ty)) => l.resize(v, old_ty, ty),
                    None => l.b.ins().load(ty, tf, l.regs, (reg.index() * 16) as i32),
                };
                Some(l.mask(v, ty, w))
            }
            Op::Set(reg, v) => {
                let (x, t) = get(*v, &vals)?;
                sets.push((reg.index(), x, t));
                None
            }
            Op::Un(op, a) => {
                let (x, _) = get(*a, &vals)?;
                let tb = ty.bits();
                Some(match op {
                    UnOp::Not => {
                        let y = l.b.ins().bnot(x);
                        l.mask(y, ty, w)
                    }
                    UnOp::Neg => {
                        let y = l.b.ins().ineg(x);
                        l.mask(y, ty, w)
                    }
                    UnOp::Clz => {
                        let y = l.b.ins().clz(x);
                        let d = l.konst(ty, u128::from(tb - w));
                        l.b.ins().isub(y, d)
                    }
                    UnOp::Ctz => {
                        let y = l.b.ins().ctz(x);
                        let zero = l.konst(ty, 0);
                        let z = l.b.ins().icmp(IntCC::Equal, x, zero);
                        let wv = l.konst(ty, u128::from(w));
                        l.b.ins().select(z, wv, y)
                    }
                    UnOp::Popcount => l.b.ins().popcnt(x),
                    UnOp::BitReverse => {
                        let y = l.b.ins().bitrev(x);
                        if tb > w { l.ushr(y, tb - w) } else { y }
                    }
                    UnOp::ByteSwap => {
                        if w == 8 {
                            x
                        } else {
                            let y = l.b.ins().bswap(x);
                            if tb > w { l.ushr(y, tb - w) } else { y }
                        }
                    }
                })
            }
            Op::Bin(op, a, c) => {
                let (x, _) = get(*a, &vals)?;
                let (y, yt) = get(*c, &vals)?;
                match op {
                    BinOp::Add | BinOp::Sub | BinOp::Mul => {
                        let z = match op {
                            BinOp::Add => l.b.ins().iadd(x, y),
                            BinOp::Sub => l.b.ins().isub(x, y),
                            _ => l.b.ins().imul(x, y),
                        };
                        Some(l.mask(z, ty, w))
                    }
                    BinOp::And => Some(l.b.ins().band(x, y)),
                    BinOp::Or => Some(l.b.ins().bor(x, y)),
                    BinOp::Xor => Some(l.b.ins().bxor(x, y)),
                    BinOp::Shl | BinOp::LShr | BinOp::AShr => {
                        // Whether the amount reaches the width.
                        let over = if u128::from(w) > Width::new(yt.bits()).mask() {
                            None
                        } else {
                            let wv = l.konst(yt, u128::from(w));
                            Some(l.b.ins().icmp(IntCC::UnsignedGreaterThanOrEqual, y, wv))
                        };
                        // Below the width, the amount fits the value's type.
                        let amt = l.resize(y, yt, ty);
                        Some(match op {
                            BinOp::Shl | BinOp::LShr => {
                                let z = if *op == BinOp::Shl {
                                    let s = l.b.ins().ishl(x, amt);
                                    l.mask(s, ty, w)
                                } else {
                                    l.b.ins().ushr(x, amt)
                                };
                                match over {
                                    Some(o) => {
                                        let zero = l.konst(ty, 0);
                                        l.b.ins().select(o, zero, z)
                                    }
                                    None => z,
                                }
                            }
                            _ => {
                                let s = l.sx(x, ty, w);
                                let amt = match over {
                                    Some(o) => {
                                        let top = l.konst(ty, u128::from(w - 1));
                                        l.b.ins().select(o, top, amt)
                                    }
                                    None => amt,
                                };
                                let z = l.b.ins().sshr(s, amt);
                                l.mask(z, ty, w)
                            }
                        })
                    }
                    BinOp::RotR if w == ty.bits() => Some(l.b.ins().rotr(x, y)),
                    BinOp::RotR | BinOp::UDiv | BinOp::SDiv | BinOp::URem | BinOp::SRem => {
                        let (v, rc) = l.slow(n, k as u32, &[(x, ty), (y, yt)], ty);
                        let _ = rc;
                        Some(l.mask(v, ty, w))
                    }
                }
            }
            Op::Cmp(op, a, c) => {
                let (x, xt) = get(*a, &vals)?;
                let (y, _) = get(*c, &vals)?;
                let ow = wid(*a);
                Some(match op {
                    CmpOp::Eq => l.b.ins().icmp(IntCC::Equal, x, y),
                    CmpOp::Ne => l.b.ins().icmp(IntCC::NotEqual, x, y),
                    CmpOp::Ult => l.b.ins().icmp(IntCC::UnsignedLessThan, x, y),
                    CmpOp::Ule => l.b.ins().icmp(IntCC::UnsignedLessThanOrEqual, x, y),
                    CmpOp::Slt | CmpOp::Sle => {
                        let sx = l.sx(x, xt, ow);
                        let sy = l.sx(y, xt, ow);
                        let cc = if *op == CmpOp::Slt {
                            IntCC::SignedLessThan
                        } else {
                            IntCC::SignedLessThanOrEqual
                        };
                        l.b.ins().icmp(cc, sx, sy)
                    }
                })
            }
            Op::Select(c, a, d) => {
                let (cv, _) = get(*c, &vals)?;
                let (x, _) = get(*a, &vals)?;
                let (y, _) = get(*d, &vals)?;
                Some(l.b.ins().select(cv, x, y))
            }
            Op::Ext(kind, a) => {
                let (x, xt) = get(*a, &vals)?;
                Some(match kind {
                    ExtKind::Zero => l.resize(x, xt, ty),
                    ExtKind::Sign => {
                        let s = l.sx(x, xt, wid(*a));
                        let s = if ty.bits() > xt.bits() {
                            l.b.ins().sextend(ty, s)
                        } else {
                            l.resize(s, xt, ty)
                        };
                        l.mask(s, ty, w)
                    }
                })
            }
            Op::Extract(a, lo) => {
                let (x, xt) = get(*a, &vals)?;
                let s = if *lo == 0 {
                    x
                } else {
                    l.ushr(x, u32::from(*lo))
                };
                let s = l.resize(s, xt, ty);
                Some(l.mask(s, ty, w))
            }
            Op::Concat(h, lo) => {
                let (x, xt) = get(*h, &vals)?;
                let (y, yt) = get(*lo, &vals)?;
                let hx = l.resize(x, xt, ty);
                let hx = l.shl(hx, wid(*lo));
                let ly = l.resize(y, yt, ty);
                let z = l.b.ins().bor(hx, ly);
                Some(l.mask(z, ty, w))
            }
            Op::Load { addr, order, .. } => {
                let (a, at) = get(*addr, &vals)?;
                let v = if l.checked_mem {
                    checked_access(l, n, k, &[(a, at)], ty)
                } else {
                    let p = l.host_addr(a, aty, aw);
                    l.load(p, w / 8, ty)
                };
                if !matches!(order, Order::Plain) {
                    l.b.ins().fence();
                }
                Some(v)
            }
            Op::Store {
                addr, value, order, ..
            } => {
                let (a, at) = get(*addr, &vals)?;
                let (v, vt) = get(*value, &vals)?;
                if matches!(
                    order,
                    Order::Release | Order::AcqRel | Order::SeqCst | Order::AcquirePc
                ) {
                    l.b.ins().fence();
                }
                if l.checked_mem {
                    checked_access(l, n, k, &[(a, at), (v, vt)], I8);
                } else {
                    let p = l.host_addr(a, aty, aw);
                    l.store(p, v, wid(*value) / 8, vt);
                }
                if matches!(order, Order::SeqCst) {
                    l.b.ins().fence();
                }
                None
            }
            Op::Fence(o) => {
                if !matches!(o, Order::Plain) {
                    l.b.ins().fence();
                }
                None
            }
            Op::Guard(c, code) => {
                let (cv, _) = get(*c, &vals)?;
                let fail = l.b.create_block();
                let cont = l.b.create_block();
                l.b.ins().brif(cv, fail, &[], cont, &[]);
                l.b.switch_to_block(fail);
                let cc = l.b.ins().iconst(I32, i64::from(*code));
                l.b.ins().store(tf, cc, l.env, ENV_CODE);
                flush(l, pending);
                ret_kind(l, K_GUARD, n);
                l.b.switch_to_block(cont);
                None
            }
            Op::Tick(_) | Op::TickIf(..) | Op::Sync => None,
            Op::AtomicRmw {
                op, addr, value, ..
            } => {
                let (a, _) = get(*addr, &vals)?;
                let (v, _) = get(*value, &vals)?;
                let p = l.host_addr(a, aty, aw);
                let (rop, v) = match op {
                    AtomicOp::Add => (AtomicRmwOp::Add, v),
                    AtomicOp::Clear => {
                        let nv = l.b.ins().bnot(v);
                        (AtomicRmwOp::And, nv)
                    }
                    AtomicOp::Xor => (AtomicRmwOp::Xor, v),
                    AtomicOp::Or => (AtomicRmwOp::Or, v),
                    AtomicOp::SMax => (AtomicRmwOp::Smax, v),
                    AtomicOp::SMin => (AtomicRmwOp::Smin, v),
                    AtomicOp::UMax => (AtomicRmwOp::Umax, v),
                    AtomicOp::UMin => (AtomicRmwOp::Umin, v),
                    AtomicOp::Swap => (AtomicRmwOp::Xchg, v),
                };
                Some(l.b.ins().atomic_rmw(ty, l.mf, rop, p, v))
            }
            Op::CompareSwap {
                addr,
                expected,
                value,
                ..
            } => {
                let (a, _) = get(*addr, &vals)?;
                let (e, _) = get(*expected, &vals)?;
                let (v, _) = get(*value, &vals)?;
                let p = l.host_addr(a, aty, aw);
                Some(l.b.ins().atomic_cas(l.mf, p, e, v))
            }
            Op::Intrinsic(_)
            | Op::Fp(..)
            | Op::Lane(..)
            | Op::Permute(_)
            | Op::Crypto(..)
            | Op::Pac { .. } => {
                let mut a = Vec::new();
                for v in inst.op.operands() {
                    a.push(get(v, &vals)?);
                }
                let (v, rc) = l.slow(n, k as u32, &a, ty);
                if matches!(inst.op, Op::Intrinsic(_)) {
                    let fail = l.b.create_block();
                    let cont = l.b.create_block();
                    l.b.ins().brif(rc, fail, &[], cont, &[]);
                    l.b.switch_to_block(fail);
                    ret_kind(l, K_ERROR, n);
                    l.b.switch_to_block(cont);
                }
                Some(l.mask(v, ty, w))
            }
            Op::LoadExclusive { .. }
            | Op::StoreExclusive { .. }
            | Op::ClearExclusive
            | Op::IoLoad { .. }
            | Op::IoStore { .. } => return Err(unsup("an operation with monitor or device state")),
        };
        vals.push(r.map(|v| (v, ty)));
    }
    // The exit: the next program counter, then the register writes.
    let amask = blk.addr_width.mask();
    let next = match blk.exit.next {
        Next::Const(t) => l.b.ins().iconst(I64, t as i64),
        Next::Select {
            cond,
            taken,
            not_taken,
        } => {
            let (c, _) = vals
                .get(cond.index())
                .copied()
                .flatten()
                .ok_or_else(|| Error::Compile("exit condition has no value".into()))?;
            let t = l.b.ins().iconst(I64, taken as i64);
            let f = l.b.ins().iconst(I64, not_taken as i64);
            l.b.ins().select(c, t, f)
        }
        Next::Dynamic(v) => {
            let (x, xt) = vals
                .get(v.index())
                .copied()
                .flatten()
                .ok_or_else(|| Error::Compile("exit target has no value".into()))?;
            let x = l.mask(x, xt, blk.addr_width.bits());
            let _ = amask;
            l.resize(x, xt, I64)
        }
    };
    pending.extend(
        sets.into_iter()
            .map(|(slot, value, ty)| (slot, (value, ty))),
    );
    l.b.ins().store(tf, next, l.env, ENV_NEXT);
    if !l.checked_mem && may_write(blk) {
        let e = l.b.ins().load(I64, l.nf, epoch_p, 0);
        let moved = l.b.ins().icmp(IntCC::NotEqual, e, epoch0);
        let chk = l.b.create_block();
        let cont = l.b.create_block();
        l.b.ins().brif(moved, chk, &[], cont, &[]);
        l.b.switch_to_block(chk);
        flush(l, pending);
        ret_kind(l, K_CHECK, n);
        l.b.switch_to_block(cont);
    }
    Ok(())
}

/// Compiles `blocks` for `be`'s host.
///
/// # Errors
///
/// As [`lower`].
pub fn compile(be: &Backend, blocks: &[Block]) -> Result<Compiled, Error> {
    compile_trace(be, blocks, false, || {})
}

/// Compiles a trace whose guest loads and stores call the host's checked memory API.
/// The helper uses the normal result convention, preserving the instruction index
/// on error. The engine must check the trace again after any possible store.
///
/// # Errors
/// As [`lower`]; checked atomics are not supported.
pub fn compile_checked(be: &Backend, blocks: &[Block]) -> Result<Compiled, Error> {
    compile_trace(be, blocks, true, || {})
}

/// Compiles a checked trace and measures the lowering stage separately.
///
/// # Errors
/// As for [`compile_checked`].
pub fn measure_checked(
    be: &Backend,
    blocks: &[Block],
) -> Result<(Compiled, std::time::Duration), Error> {
    let start = std::time::Instant::now();
    let mut lower = std::time::Duration::ZERO;
    let compiled = compile_trace(be, blocks, true, || lower = start.elapsed())?;
    Ok((compiled, lower))
}

thread_local! {
    static SCRATCH: std::cell::RefCell<(cranelift_codegen::Context, FunctionBuilderContext)> =
        std::cell::RefCell::new((cranelift_codegen::Context::new(), FunctionBuilderContext::new()));
}

fn compile_trace(
    be: &Backend,
    blocks: &[Block],
    checked_mem: bool,
    lowered: impl FnOnce(),
) -> Result<Compiled, Error> {
    let (code, locs) = SCRATCH.with_borrow_mut(|(ctx, builder)| {
        ctx.clear();
        if let Err(e) = lower_into(be, blocks, checked_mem, &mut ctx.func, builder) {
            // Lowering may have returned before FunctionBuilder::finalize.
            *builder = FunctionBuilderContext::new();
            return Err(e);
        }
        lowered();
        be.compile_in(ctx)
    })?;
    let mut map: Vec<(u32, u32, u32)> = locs
        .into_iter()
        .filter(|&(_, _, loc)| loc != 0)
        .map(|(s, e, loc)| (s, e, loc - 1))
        .collect();
    map.sort_unstable();
    Ok(Compiled { code, map })
}
