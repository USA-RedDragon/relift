//! Lifting every method of the program with cpus/jvm, and the guest's own
//! blocks around the lifted instructions: calls as host calls of the
//! callee's C function (the arguments written to the callee's frame), the
//! pending-exception path to the method's handlers, the throws of the
//! guards, and the safepoint checks at the entry and the back edges.
//!
//! Every method has the register file of [`regs`]: `slots` 32-bit slots
//! (`max_locals` locals, then the operand stack, as cpus/jvm lays them
//! out) and `res`. An instruction at byte `i` of method `m` has the
//! address [`method_addr`]`(m) + i`; the guest's blocks sit at that
//! address with one of the marks below.

use std::collections::BTreeMap;

use relift_cpu_jvm::{Frame, PENDING, Resolver, TRAP_DIV_ZERO, TRAP_NULL, TRAP_THROW, lift};
use relift_ir::{Block, Builder, Exit, Flow, Next, Op, Reg, RegFile, Value, Width};
use relift_java_formats::class::VType;

use crate::BuildError;
use crate::link::{ACC_ABSTRACT, ACC_NATIVE, Program, STATIC_MARK, method_addr};
use crate::resolve::Ctx;

/// The blocks of a method besides its instructions sit at the address of
/// the instruction they belong to with a kind in bits 16 to 19 (method
/// code is shorter than 64 KiB).
pub const KIND_SHIFT: u32 = 16;
/// The entry of a handler: the exception taken into the first operand slot.
pub const HANDLER: u64 = 1;
/// The pending-exception path of an instruction: the handler that catches
/// it, or the method's unwind.
pub const PENDING_AT: u64 = 2;
/// The block that throws `ArithmeticException` for a guard.
pub const THROW_DIV: u64 = 3;
/// The block that throws `NullPointerException` for a guard.
pub const THROW_NPE: u64 = 4;
/// The method's unwind: it returns with the exception pending.
pub const UNWIND: u64 = 5;
/// The rest of an instruction after its `k`-th guard: kind `SPLIT + k`.
pub const SPLIT: u64 = 8;

/// The address of block `kind` of the instruction at `pc`.
pub fn mark(pc: u64, kind: u64) -> u64 {
    pc | (kind << KIND_SHIFT)
}

fn fix(t: u64) -> u64 {
    if t & PENDING != 0 {
        mark(t & !PENDING, PENDING_AT)
    } else {
        t
    }
}

/// The register file every method uses.
pub fn regs(slots: u16) -> RegFile {
    relift_cpu_jvm::regs::frame(0, slots)
}

/// One lifted method.
pub struct Lifted {
    /// The method id.
    pub id: u32,
    /// The blocks by address.
    pub blocks: BTreeMap<u64, Block>,
    /// Bytes of bytecode.
    pub span: u64,
    /// Instructions lifted.
    pub insns: usize,
}

fn intrinsic(b: &mut Builder, name: &'static str, args: &[Value], w: Option<Width>) -> Value {
    b.intrinsic(name, args, w)
}

fn leak(s: String) -> &'static str {
    Box::leak(s.into_boxed_str())
}

/// The stack depth a `StackMap` frame gives, in slots.
fn frame_depth(stack: &[VType]) -> u16 {
    stack
        .iter()
        .map(|t| match t {
            VType::Long | VType::Double => 2,
            _ => 1,
        })
        .sum()
}

/// Lifts method `id` of `p` over `slots` frame slots.
///
/// # Errors
///
/// The method's code does not verify or an instruction does not lift:
/// the error names `class.method`.
pub fn method(p: &Program, id: u32, slots: u16) -> Result<Option<Lifted>, BuildError> {
    let m = &p.methods[id as usize];
    if m.access & (ACC_ABSTRACT | ACC_NATIVE) != 0 {
        return Ok(None);
    }
    let cls = &p.classes[m.class as usize];
    let file = p.file(m.class).ok_or_else(|| BuildError::Lift {
        method: format!("{}.{}{}", cls.name, m.name, m.desc),
        message: "no class file".into(),
    })?;
    let fail = |message: String| BuildError::Lift {
        method: format!("{}.{}{}", cls.name, m.name, m.desc),
        message,
    };
    let code = file.methods[m.index]
        .code
        .as_ref()
        .ok_or_else(|| fail("a method without code that is neither native nor abstract".into()))?;
    let ctx = Ctx {
        p,
        cls: m.class,
        file,
    };
    let handlers: Vec<u32> = code.handlers.iter().map(|h| u32::from(h.handler)).collect();
    let frames: Option<Vec<(u32, u16)>> = code.frames.as_ref().map(|fs| {
        fs.iter()
            .map(|f| (f.offset, frame_depth(&f.stack)))
            .collect()
    });
    let depths = relift_cpu_jvm::depths(
        &code.code,
        code.max_stack,
        &ctx,
        &handlers,
        frames.as_deref(),
    )
    .map_err(|e| fail(e.to_string()))?;
    let locals = code.max_locals;
    if u32::from(locals) + u32::from(code.max_stack) > u32::from(slots) {
        return Err(fail("the frame is larger than the program's".into()));
    }
    let frame = Frame {
        locals,
        stack: slots - locals,
    };
    let base = method_addr(id);
    let rf = regs(slots);
    let mut out = BTreeMap::new();
    let mut insns = 0;
    for (i, d) in depths.at.iter().enumerate() {
        let Some(d) = *d else { continue };
        let pc = base + i as u64;
        let l = lift(&code.code, i, pc, frame, d, &ctx)
            .map_err(|e| fail(format!("at byte {i}: {e}")))?;
        insns += 1;
        let mut block = l.block;
        block.regs = rf;
        let after = pc + u64::from(l.len);
        if let Some(call) = l.call {
            block = invoke(&block, locals, call, after, rf)
                .map_err(|e| fail(format!("at byte {i}: {e}")))?;
        }
        if block.exit.flow == Flow::Trap(TRAP_THROW) {
            block.exit = Exit {
                next: Next::Const(pc | PENDING),
                flow: Flow::Jump,
            };
        }
        let block = retarget(&block);
        split_guards(block, &mut out).map_err(|e| fail(format!("at byte {i}: {e}")))?;
    }
    let mut pending: Vec<u64> = Vec::new();
    for b in out.values() {
        for t in targets(b) {
            if (t >> KIND_SHIFT) & 0xf == PENDING_AT {
                pending.push(t);
            }
        }
    }
    pending.sort_unstable();
    pending.dedup();
    let unwind = mark(base, UNWIND);
    let mut seen_handlers = Vec::new();
    for t in pending {
        let off = (t & 0xffff) as u16;
        let mut chain: Vec<(Option<u32>, u64)> = Vec::new();
        for h in &code.handlers {
            if h.start <= off && off < h.end {
                let c =
                    if h.catch_type == 0 {
                        None
                    } else {
                        Some(ctx.class(h.catch_type).map_err(|_| {
                            fail(format!("catch type #{} is missing", h.catch_type))
                        })?)
                    };
                chain.push((c, mark(base + u64::from(h.handler), HANDLER)));
                seen_handlers.push(h.handler);
                if c.is_none() {
                    break;
                }
            }
        }
        out.insert(t, dispatch(t, &chain, unwind, rf));
    }
    seen_handlers.sort_unstable();
    seen_handlers.dedup();
    for h in seen_handlers {
        let at = mark(base + u64::from(h), HANDLER);
        let mut b = Builder::new(rf, Width::W64, at);
        let x = intrinsic(&mut b, "jvm.take", &[], Some(Width::W32));
        b.set(Reg(locals), x);
        out.insert(
            at,
            b.finish(
                0,
                Exit {
                    next: Next::Const(base + u64::from(h)),
                    flow: Flow::Jump,
                },
            ),
        );
    }
    for b in out.values_mut() {
        let at = b.pc & !(0xf << KIND_SHIFT);
        if b.pc == base || targets(b).iter().any(|t| *t >= base && *t <= at) {
            *b = with_poll(b);
        }
    }
    let b = Builder::new(rf, Width::W64, unwind);
    out.insert(
        unwind,
        b.finish(
            0,
            Exit {
                next: Next::Const(0),
                flow: Flow::Return,
            },
        ),
    );
    Ok(Some(Lifted {
        id,
        blocks: out,
        span: code.code.len() as u64,
        insns,
    }))
}

/// `b` with its pending-path targets at their [`PENDING_AT`] blocks and
/// its static-field addresses read from the program's statics.
fn retarget(b: &Block) -> Block {
    let mut addr = vec![false; b.insts.len()];
    let mut exit = vec![false; b.insts.len()];
    for i in &b.insts {
        if let Op::Load { addr: a, .. } | Op::Store { addr: a, .. } = i.op {
            addr[a.index()] = true;
        }
    }
    if let Next::Dynamic(v) = b.exit.next {
        let mut work = vec![v];
        while let Some(v) = work.pop() {
            exit[v.index()] = true;
            if let Op::Select(_, x, y) = b.insts[v.index()].op {
                work.push(x);
                work.push(y);
            }
        }
    }
    let mut nb = Builder::new(b.regs, b.addr_width, b.pc);
    let mut map: Vec<Value> = Vec::with_capacity(b.insts.len());
    for (n, inst) in b.insts.iter().enumerate() {
        let v = match &inst.op {
            Op::Const(k) if exit[n] => nb.konst(Width::W64, u128::from(fix(k.get() as u64))),
            Op::Const(k) if addr[n] && k.get() as u64 & STATIC_MARK != 0 => {
                let off = nb.konst(Width::W32, k.get() & 0xffff_ffff);
                intrinsic(&mut nb, "jvm.pure_static", &[off], Some(Width::W64))
            }
            op => nb.push(op.map_values(&|v| map[v.index()]), inst.width),
        };
        map.push(v);
    }
    let mut e = remap(b.exit, &map);
    e.next = match e.next {
        Next::Const(t) => Next::Const(fix(t)),
        Next::Select {
            cond,
            taken,
            not_taken,
        } => Next::Select {
            cond,
            taken: fix(taken),
            not_taken: fix(not_taken),
        },
        n => n,
    };
    nb.finish(b.len, e)
}

fn targets(b: &Block) -> Vec<u64> {
    match b.exit.next {
        Next::Const(t) => vec![t],
        Next::Select {
            taken, not_taken, ..
        } => vec![taken, not_taken],
        Next::Dynamic(_) => dynamic_targets(b),
    }
}

/// The constant targets of a computed exit (a tree of selects).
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

/// The pending-exception block at `at`: the first handler of `chain`
/// whose class the exception is an instance of, else `unwind`.
fn dispatch(at: u64, chain: &[(Option<u32>, u64)], unwind: u64, rf: RegFile) -> Block {
    let mut b = Builder::new(rf, Width::W64, at);
    let next = match chain.first() {
        None => Next::Const(unwind),
        Some((None, h)) => Next::Const(*h),
        Some(_) => {
            let mut v = match chain.last() {
                Some((None, h)) => b.konst(Width::W64, u128::from(*h)),
                _ => b.konst(Width::W64, u128::from(unwind)),
            };
            for (c, h) in chain.iter().rev() {
                let Some(c) = c else { continue };
                let k = b.konst(Width::W32, u128::from(*c));
                let is = intrinsic(&mut b, "jvm.pure_catch", &[k], Some(Width::W1));
                let t = b.konst(Width::W64, u128::from(*h));
                v = b.select(is, t, v);
            }
            Next::Dynamic(v)
        }
    };
    b.finish(
        0,
        Exit {
            next,
            flow: Flow::Jump,
        },
    )
}

/// `b` with a safepoint check (`jvm.poll`) after its instructions: the
/// method's entry, and every block that jumps back to an earlier
/// instruction, so a loop or a recursion stops when jobj asks.
fn with_poll(b: &Block) -> Block {
    let mut nb = Builder::new(b.regs, b.addr_width, b.pc);
    let map = copy(b, &mut nb, b.insts.len());
    intrinsic(&mut nb, "jvm.poll", &[], None);
    nb.finish(b.len, remap(b.exit, &map))
}

/// `b` with its instructions copied into a new builder: the value map.
fn copy(b: &Block, nb: &mut Builder, upto: usize) -> Vec<Value> {
    let mut map: Vec<Value> = Vec::with_capacity(upto);
    for inst in &b.insts[..upto] {
        let op = inst.op.map_values(&|v| map[v.index()]);
        map.push(nb.push(op, inst.width));
    }
    map
}

fn remap(e: Exit, map: &[Value]) -> Exit {
    let next = match e.next {
        Next::Const(t) => Next::Const(t),
        Next::Select {
            cond,
            taken,
            not_taken,
        } => Next::Select {
            cond: map[cond.index()],
            taken,
            not_taken,
        },
        Next::Dynamic(v) => Next::Dynamic(map[v.index()]),
    };
    Exit { next, flow: e.flow }
}

/// An invoke block as a host call: the arguments written to the callee's
/// frame, the call when no exception is pending, the result pushed, and
/// the pending path.
fn invoke(
    b: &Block,
    locals: u16,
    call: relift_cpu_jvm::Call,
    after: u64,
    rf: RegFile,
) -> Result<Block, String> {
    let mut nb = Builder::new(rf, b.addr_width, b.pc);
    let map = copy(b, &mut nb, b.insts.len());
    let dynamic = b.insts.iter().rposition(|i| match &i.op {
        Op::Intrinsic(c) => c.name == "rl_j_vcall_target" || c.name == "rl_j_icall_target",
        _ => false,
    });
    let base = locals + call.args_at;
    let mut args: Vec<Value> = Vec::new();
    let name: &'static str = match (dynamic, b.exit.next) {
        (Some(i), _) => {
            args.push(map[i]);
            "jvm.call"
        }
        (None, Next::Const(t)) | (None, Next::Select { not_taken: t, .. }) => {
            leak(format!("jvm.call.{}", (t >> 20) - 1))
        }
        _ => return Err("an invoke whose target is not known".into()),
    };
    for i in 0..call.args {
        args.push(nb.get(Reg(base + i)));
    }
    let w = (call.ret > 0).then_some(Width::W64);
    let r = intrinsic(&mut nb, name, &args, w);
    if call.ret > 0 {
        let lo = nb.trunc(r, Width::W32);
        nb.set(Reg(base), lo);
        if call.ret == 2 {
            let hi = nb.extract(r, 32, Width::W32);
            nb.set(Reg(base + 1), hi);
        }
    }
    let p = intrinsic(&mut nb, "rl_j_pending", &[], Some(Width::W1));
    Ok(nb.finish(
        b.len,
        Exit {
            next: Next::Select {
                cond: p,
                taken: b.pc | PENDING,
                not_taken: after,
            },
            flow: Flow::Jump,
        },
    ))
}

/// Puts `b` into `out`, split at its guards: the part before each guard
/// leaves for the guard's throw when its condition holds and goes on to
/// the rest otherwise. Instructions before a guard have no effect, so the
/// rest computes them again.
fn split_guards(b: Block, out: &mut BTreeMap<u64, Block>) -> Result<(), String> {
    let guards: Vec<usize> = b
        .insts
        .iter()
        .enumerate()
        .filter(|(_, i)| matches!(i.op, Op::Guard(..)))
        .map(|(n, _)| n)
        .collect();
    if guards.is_empty() {
        out.insert(b.pc, b);
        return Ok(());
    }
    let pc = b.pc;
    for (k, &g) in guards.iter().enumerate() {
        let Op::Guard(cond, code) = b.insts[g].op else {
            continue;
        };
        if b.insts[..g]
            .iter()
            .any(|i| matches!(i.op, Op::Set(..) | Op::Store { .. } | Op::Intrinsic(_)))
        {
            return Err("an effect before a guard".into());
        }
        let at = if k == 0 {
            pc
        } else {
            mark(pc, SPLIT + k as u64)
        };
        let throw = match code {
            TRAP_DIV_ZERO => mark(pc, THROW_DIV),
            TRAP_NULL => mark(pc, THROW_NPE),
            _ => return Err(format!("a guard of code {code}")),
        };
        let mut nb = Builder::new(b.regs, b.addr_width, at);
        let map = copy(&without(&b, &guards[..k]), &mut nb, g - k);
        let rest = mark(pc, SPLIT + k as u64 + 1);
        let c = map[cond.index() - guards[..k].iter().filter(|x| **x < cond.index()).count()];
        out.insert(
            at,
            nb.finish(
                0,
                Exit {
                    next: Next::Select {
                        cond: c,
                        taken: throw,
                        not_taken: rest,
                    },
                    flow: Flow::Jump,
                },
            ),
        );
        let mut tb = Builder::new(b.regs, b.addr_width, throw);
        let name = if code == TRAP_DIV_ZERO {
            "jvm.throw_arith"
        } else {
            "jvm.throw_npe"
        };
        intrinsic(&mut tb, name, &[], None);
        out.insert(
            throw,
            tb.finish(
                0,
                Exit {
                    next: Next::Const(mark(pc, PENDING_AT)),
                    flow: Flow::Jump,
                },
            ),
        );
    }
    let mut last = without(&b, &guards);
    last.pc = mark(pc, SPLIT + guards.len() as u64);
    out.insert(last.pc, last);
    Ok(())
}

/// `b` without the instructions at `drop` (guards, which give no value).
fn without(b: &Block, drop: &[usize]) -> Block {
    let mut nb = Builder::new(b.regs, b.addr_width, b.pc);
    let mut map: Vec<Option<Value>> = Vec::with_capacity(b.insts.len());
    for (n, inst) in b.insts.iter().enumerate() {
        if drop.contains(&n) {
            map.push(None);
            continue;
        }
        let op = inst.op.map_values(&|v| map[v.index()].unwrap_or(*v));
        map.push(Some(nb.push(op, inst.width)));
    }
    let m: Vec<Value> = map.iter().map(|v| v.unwrap_or(Value(0))).collect();
    nb.finish(b.len, remap(b.exit, &m))
}
