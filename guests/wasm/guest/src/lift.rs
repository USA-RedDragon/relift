//! Lifting a validated module's functions to IR blocks, one per instruction
//! at its module offset (.work/design/022-wasm-guest.md).

use std::collections::BTreeMap;

use relift_guest::Frontend;
use relift_guest::LiftFailure;
use relift_ir::{
    AtomicOp, BinOp, Block, Builder, CmpOp, Endian, Exit, Flow, FpOp, FpRound, Next, Order, UnOp,
    Value, Width,
};
use relift_wasm_formats::Module;
use wasmparser::{BinaryReader, BlockType, MemArg, Operator, OperatorsReader};

use crate::frontend::Wasm;

/// Trap codes (`enum rl_wasm_trap_code` in `relift/wasm/abi.h`).
pub mod trap {
    /// `unreachable`.
    pub const UNREACHABLE: u32 = 1;
    /// Out-of-bounds memory access.
    pub const MEMORY: u32 = 2;
    /// Integer divide by zero.
    pub const DIV_ZERO: u32 = 3;
    /// Integer overflow.
    pub const INT_OVERFLOW: u32 = 4;
    /// Invalid conversion to integer.
    pub const INVALID_CONV: u32 = 5;
    /// An operation stage 1 does not lift.
    pub const UNSUPPORTED: u32 = 11;
    /// An atomic access at an address not aligned to its size.
    pub const UNALIGNED: u32 = 12;
    /// `memory.atomic.wait` on a memory that is not shared.
    pub const UNSHARED: u32 = 13;
    /// Out-of-bounds table access.
    pub const TABLE: u32 = 10;
}

/// The synthetic address of the thunk of the call at module offset `pc`.
pub fn thunk_addr(pc: u64) -> u64 {
    (1 << 40) | pc
}

/// The synthetic address of the copy block of `br_table` target `j` at `pc`.
fn copy_addr(pc: u64, j: usize) -> u64 {
    ((j as u64 + 1) << 32) | pc
}

/// What a call site calls.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Callee {
    /// Function `index` (imported or defined).
    Func(u32),
    /// Through table `table`, with type index `ty`; the index is in the
    /// window slot just past the arguments.
    Indirect {
        /// The table.
        table: u32,
        /// The type index.
        ty: u32,
    },
}

/// A call site: its thunk shifts the window by `shift` slots.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Site {
    /// The module offset of the call.
    pub pc: u64,
    /// What it calls.
    pub callee: Callee,
    /// The callee's window starts this many slots into the caller's.
    pub shift: u32,
}

/// One lifted function.
#[derive(Debug)]
pub struct Lifted {
    /// The function index.
    pub index: u32,
    /// The entry (the body's first byte).
    pub entry: u64,
    /// The body's size in bytes.
    pub span: u64,
    /// The blocks by address, or why one could not be lifted.
    pub blocks: BTreeMap<u64, Result<Block, LiftFailure>>,
    /// Computed jump targets by jump address.
    pub tables: BTreeMap<u64, Vec<u64>>,
    /// Window slots: locals plus the largest operand stack.
    pub frame: u32,
    /// The call sites.
    pub sites: Vec<Site>,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Kind {
    Func,
    Block,
    Loop,
    If,
}

#[derive(Clone, Copy, Debug)]
struct Frame {
    kind: Kind,
    start: u32,
    params: u32,
    results: u32,
    open: u64,
    end: u64,
    dead: bool,
    inert: bool,
}

/// A branch destination: where it goes, the height its values move to and
/// how many it carries.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
struct Dest {
    target: u64,
    base: u32,
    arity: u32,
}

impl Frame {
    fn dest(&self) -> Dest {
        if self.kind == Kind::Loop {
            Dest {
                target: self.open,
                base: self.start,
                arity: self.params,
            }
        } else {
            Dest {
                target: self.end,
                base: self.start,
                arity: self.results,
            }
        }
    }
}

struct Op<'a> {
    op: Operator<'a>,
    off: u64,
    len: u32,
}

fn decode<'a>(bytes: &'a [u8], range: std::ops::Range<usize>) -> Result<Vec<Op<'a>>, String> {
    let mut r = OperatorsReader::new(BinaryReader::new(&bytes[range.clone()], range.start as u64));
    let mut out: Vec<Op<'a>> = Vec::new();
    while !r.eof() {
        let (op, off) = r.read_with_offset().map_err(|e| e.to_string())?;
        out.push(Op { op, off, len: 0 });
    }
    let end = range.end as u64;
    for i in 0..out.len() {
        let next = out.get(i + 1).map_or(end, |o| o.off);
        out[i].len = (next - out[i].off) as u32;
    }
    Ok(out)
}

fn arity(m: &Module, bt: BlockType) -> (u32, u32) {
    match bt {
        BlockType::Empty => (0, 0),
        BlockType::Type(_) => (0, 1),
        BlockType::FuncType(t) => {
            let f = &m.types[t as usize];
            (f.params.len() as u32, f.results.len() as u32)
        }
    }
}

/// Operand stack effect of a non-control operator: (pops, pushes).
fn effect(m: &Module, op: &Operator<'_>) -> Option<(u32, u32)> {
    use Operator as O;
    if let Some(s) = simd::shape(op) {
        return Some((s.pops, s.pushes));
    }
    Some(match op {
        O::Nop | O::AtomicFence { .. } => (0, 0),
        O::Drop => (1, 0),
        O::Select | O::TypedSelect { .. } => (3, 1),
        O::LocalGet { .. } | O::GlobalGet { .. } => (0, 1),
        O::LocalSet { .. } | O::GlobalSet { .. } => (1, 0),
        O::LocalTee { .. } => (1, 1),
        O::I32Const { .. } | O::I64Const { .. } | O::F32Const { .. } | O::F64Const { .. } => (0, 1),
        O::MemorySize { .. } => (0, 1),
        O::MemoryGrow { .. } => (1, 1),
        O::MemoryCopy { .. } | O::MemoryFill { .. } | O::MemoryInit { .. } => (3, 0),
        O::DataDrop { .. } | O::ElemDrop { .. } => (0, 0),
        O::RefNull { .. } | O::RefFunc { .. } | O::TableSize { .. } => (0, 1),
        O::TableGrow { .. } => (2, 1),
        O::TableGet { .. } | O::RefIsNull => (1, 1),
        O::TableSet { .. } => (2, 0),
        O::TableInit { .. } | O::TableCopy { .. } | O::TableFill { .. } => (3, 0),
        O::Call { function_index } => {
            let t = m.func_type(*function_index);
            (t.params.len() as u32, t.results.len() as u32)
        }
        O::CallIndirect { type_index, .. } => {
            let t = &m.types[*type_index as usize];
            (t.params.len() as u32 + 1, t.results.len() as u32)
        }
        _ => {
            if let Some((a, ..)) = atomic_op(op) {
                return Some(match a {
                    Atomic::Load => (1, 1),
                    Atomic::Store => (2, 0),
                    Atomic::Rmw(_) | Atomic::Notify => (2, 1),
                    Atomic::Cmpxchg | Atomic::Wait => (3, 1),
                });
            }
            if let Some((_, _, store)) = mem_op(op) {
                return Some(if store { (2, 0) } else { (1, 1) });
            }
            let n = numeric(op)?;
            (n, 1)
        }
    })
}

/// The pops of a numeric operator (each pushes one value), or `None`.
fn numeric(op: &Operator<'_>) -> Option<u32> {
    let name = format!("{op:?}");
    let name = name.split([' ', '{']).next().unwrap_or("");
    if name.as_bytes().get(3) == Some(&b'x') {
        return None;
    }
    let un = [
        "I32Eqz",
        "I64Eqz",
        "I32Clz",
        "I32Ctz",
        "I32Popcnt",
        "I64Clz",
        "I64Ctz",
        "I64Popcnt",
        "F32Abs",
        "F32Neg",
        "F32Ceil",
        "F32Floor",
        "F32Trunc",
        "F32Nearest",
        "F32Sqrt",
        "F64Abs",
        "F64Neg",
        "F64Ceil",
        "F64Floor",
        "F64Trunc",
        "F64Nearest",
        "F64Sqrt",
    ];
    if un.contains(&name) {
        return Some(1);
    }
    let conv = name.contains("Wrap")
        || name.contains("Trunc") && name.contains('F') && name.len() > 9
        || name.contains("Extend")
        || name.contains("Convert")
        || name.contains("Demote")
        || name.contains("Promote")
        || name.contains("Reinterpret");
    if conv && (name.starts_with("I32") || name.starts_with("I64") || name.starts_with("F")) {
        return Some(1);
    }
    let bin = [
        "Eq", "Ne", "LtS", "LtU", "GtS", "GtU", "LeS", "LeU", "GeS", "GeU", "Lt", "Gt", "Le", "Ge",
        "Add", "Sub", "Mul", "DivS", "DivU", "RemS", "RemU", "And", "Or", "Xor", "Shl", "ShrS",
        "ShrU", "Rotl", "Rotr", "Div", "Min", "Max", "Copysign",
    ];
    for p in ["I32", "I64", "F32", "F64"] {
        if let Some(rest) = name.strip_prefix(p)
            && bin.contains(&rest)
        {
            return Some(2);
        }
    }
    None
}

/// A load or store: (bytes, memarg, is store).
fn mem_op(op: &Operator<'_>) -> Option<(u32, MemArg, bool)> {
    use Operator as O;
    Some(match *op {
        O::I32Load { memarg }
        | O::F32Load { memarg }
        | O::I64Load32S { memarg }
        | O::I64Load32U { memarg } => (4, memarg, false),
        O::I64Load { memarg } | O::F64Load { memarg } => (8, memarg, false),
        O::I32Load8S { memarg }
        | O::I32Load8U { memarg }
        | O::I64Load8S { memarg }
        | O::I64Load8U { memarg } => (1, memarg, false),
        O::I32Load16S { memarg }
        | O::I32Load16U { memarg }
        | O::I64Load16S { memarg }
        | O::I64Load16U { memarg } => (2, memarg, false),
        O::I32Store { memarg } | O::F32Store { memarg } | O::I64Store32 { memarg } => {
            (4, memarg, true)
        }
        O::I64Store { memarg } | O::F64Store { memarg } => (8, memarg, true),
        O::I32Store8 { memarg } | O::I64Store8 { memarg } => (1, memarg, true),
        O::I32Store16 { memarg } | O::I64Store16 { memarg } => (2, memarg, true),
        _ => return None,
    })
}

/// A threads-proposal operator.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Atomic {
    Load,
    Store,
    Rmw(Rmw),
    Cmpxchg,
    Wait,
    Notify,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Rmw {
    Add,
    Sub,
    And,
    Or,
    Xor,
    Xchg,
}

/// An atomic operator: what it does, its access bytes, its value width and
/// its memarg.
fn atomic_op(op: &Operator<'_>) -> Option<(Atomic, u32, Width, MemArg)> {
    use Operator as O;
    match *op {
        O::MemoryAtomicNotify { memarg } => return Some((Atomic::Notify, 4, Width::W32, memarg)),
        O::MemoryAtomicWait32 { memarg } => return Some((Atomic::Wait, 4, Width::W32, memarg)),
        O::MemoryAtomicWait64 { memarg } => return Some((Atomic::Wait, 8, Width::W64, memarg)),
        _ => {}
    }
    let full = format!("{op:?}");
    let name = full.split([' ', '{']).next()?;
    let (w, rest) = match name.strip_prefix("I32Atomic") {
        Some(r) => (Width::W32, r),
        None => (Width::W64, name.strip_prefix("I64Atomic")?),
    };
    let memarg = mem_arg(op)?;
    let (kind, rest) = ["Load", "Store", "Rmw"]
        .into_iter()
        .find_map(|k| rest.strip_prefix(k).map(|r| (k, r)))?;
    let digits: String = rest.chars().take_while(char::is_ascii_digit).collect();
    let bytes = if digits.is_empty() {
        w.bits() / 8
    } else {
        digits.parse::<u32>().ok()? / 8
    };
    let rest = rest[digits.len()..].trim_end_matches('U');
    let a = match (kind, rest) {
        ("Load", "") => Atomic::Load,
        ("Store", "") => Atomic::Store,
        ("Rmw", "Add") => Atomic::Rmw(Rmw::Add),
        ("Rmw", "Sub") => Atomic::Rmw(Rmw::Sub),
        ("Rmw", "And") => Atomic::Rmw(Rmw::And),
        ("Rmw", "Or") => Atomic::Rmw(Rmw::Or),
        ("Rmw", "Xor") => Atomic::Rmw(Rmw::Xor),
        ("Rmw", "Xchg") => Atomic::Rmw(Rmw::Xchg),
        ("Rmw", "Cmpxchg") => Atomic::Cmpxchg,
        _ => return None,
    };
    Some((a, bytes, w, memarg))
}

fn mem_arg(op: &Operator<'_>) -> Option<MemArg> {
    use Operator as O;
    Some(match *op {
        O::I32AtomicLoad { memarg }
        | O::I64AtomicLoad { memarg }
        | O::I32AtomicLoad8U { memarg }
        | O::I32AtomicLoad16U { memarg }
        | O::I64AtomicLoad8U { memarg }
        | O::I64AtomicLoad16U { memarg }
        | O::I64AtomicLoad32U { memarg }
        | O::I32AtomicStore { memarg }
        | O::I64AtomicStore { memarg }
        | O::I32AtomicStore8 { memarg }
        | O::I32AtomicStore16 { memarg }
        | O::I64AtomicStore8 { memarg }
        | O::I64AtomicStore16 { memarg }
        | O::I64AtomicStore32 { memarg }
        | O::I32AtomicRmwAdd { memarg }
        | O::I64AtomicRmwAdd { memarg }
        | O::I32AtomicRmw8AddU { memarg }
        | O::I32AtomicRmw16AddU { memarg }
        | O::I64AtomicRmw8AddU { memarg }
        | O::I64AtomicRmw16AddU { memarg }
        | O::I64AtomicRmw32AddU { memarg }
        | O::I32AtomicRmwSub { memarg }
        | O::I64AtomicRmwSub { memarg }
        | O::I32AtomicRmw8SubU { memarg }
        | O::I32AtomicRmw16SubU { memarg }
        | O::I64AtomicRmw8SubU { memarg }
        | O::I64AtomicRmw16SubU { memarg }
        | O::I64AtomicRmw32SubU { memarg }
        | O::I32AtomicRmwAnd { memarg }
        | O::I64AtomicRmwAnd { memarg }
        | O::I32AtomicRmw8AndU { memarg }
        | O::I32AtomicRmw16AndU { memarg }
        | O::I64AtomicRmw8AndU { memarg }
        | O::I64AtomicRmw16AndU { memarg }
        | O::I64AtomicRmw32AndU { memarg }
        | O::I32AtomicRmwOr { memarg }
        | O::I64AtomicRmwOr { memarg }
        | O::I32AtomicRmw8OrU { memarg }
        | O::I32AtomicRmw16OrU { memarg }
        | O::I64AtomicRmw8OrU { memarg }
        | O::I64AtomicRmw16OrU { memarg }
        | O::I64AtomicRmw32OrU { memarg }
        | O::I32AtomicRmwXor { memarg }
        | O::I64AtomicRmwXor { memarg }
        | O::I32AtomicRmw8XorU { memarg }
        | O::I32AtomicRmw16XorU { memarg }
        | O::I64AtomicRmw8XorU { memarg }
        | O::I64AtomicRmw16XorU { memarg }
        | O::I64AtomicRmw32XorU { memarg }
        | O::I32AtomicRmwXchg { memarg }
        | O::I64AtomicRmwXchg { memarg }
        | O::I32AtomicRmw8XchgU { memarg }
        | O::I32AtomicRmw16XchgU { memarg }
        | O::I64AtomicRmw8XchgU { memarg }
        | O::I64AtomicRmw16XchgU { memarg }
        | O::I64AtomicRmw32XchgU { memarg }
        | O::I32AtomicRmwCmpxchg { memarg }
        | O::I64AtomicRmwCmpxchg { memarg }
        | O::I32AtomicRmw8CmpxchgU { memarg }
        | O::I32AtomicRmw16CmpxchgU { memarg }
        | O::I64AtomicRmw8CmpxchgU { memarg }
        | O::I64AtomicRmw16CmpxchgU { memarg }
        | O::I64AtomicRmw32CmpxchgU { memarg } => memarg,
        _ => return None,
    })
}

/// What pass 1 learns about each instruction.
#[derive(Clone, Debug, Default)]
struct Info {
    live: bool,
    h: u32,
    dests: Vec<Dest>,
    /// `if`: where a false condition goes; `else`: the `end`.
    alt: u64,
    /// The function's own `end`.
    func_end: bool,
    /// A float result whose next reader is a float arithmetic or compare
    /// operator, which quiets a signaling NaN itself.
    lazy: bool,
}

/// Lifts function `index` of `m` (a defined one) from the module `bytes`.
///
/// # Errors
///
/// The body does not decode.
pub fn shape(m: &Module, bytes: &[u8], index: u32) -> Result<(u32, u32), String> {
    let f = &m.funcs[(index - m.imported_funcs()) as usize];
    let ops = decode(bytes, f.body.ops.clone())?;
    let ty = m.func_type(index);
    let locals = (ty.params.len() + f.body.locals.len()) as u32;
    let (_, h) = pass1(m, &ops, ty.results.len() as u32)?;
    Ok((locals, h))
}

/// Whether `op` is a float arithmetic, compare, min or max operator: one
/// that quiets a signaling NaN operand itself and never passes it on.
fn quiets_operands(name: &str) -> bool {
    name.strip_prefix("F32")
        .or_else(|| name.strip_prefix("F64"))
        .is_some_and(|r| {
            matches!(
                r,
                "Add"
                    | "Sub"
                    | "Mul"
                    | "Div"
                    | "Eq"
                    | "Ne"
                    | "Lt"
                    | "Gt"
                    | "Le"
                    | "Ge"
                    | "Min"
                    | "Max"
            )
        })
}

fn op_name(op: &Operator<'_>) -> String {
    let full = format!("{op:?}");
    full.split([' ', '{']).next().unwrap_or("").to_string()
}

/// Marks the float add, sub, mul and div whose result slot is next read by
/// an operator that quiets it, looking past pushes and operators that read
/// only slots above it. Anything else, a branch included, leaves the result
/// observable.
fn mark_lazy(ops: &[Op<'_>], info: &mut [Info]) {
    for i in 0..ops.len() {
        let name = op_name(&ops[i].op);
        let producer = quiets_operands(&name)
            && ["Add", "Sub", "Mul", "Div"]
                .iter()
                .any(|k| name.ends_with(k));
        if !info[i].live || !producer {
            continue;
        }
        let slot = info[i].h - 2;
        for j in i + 1..ops.len() {
            if !info[j].live {
                break;
            }
            let hj = info[j].h;
            let next = op_name(&ops[j].op);
            let pure_push = matches!(
                ops[j].op,
                Operator::LocalGet { .. }
                    | Operator::I32Const { .. }
                    | Operator::I64Const { .. }
                    | Operator::F32Const { .. }
                    | Operator::F64Const { .. }
                    | Operator::GlobalGet { .. }
            );
            if pure_push && hj > slot {
                continue;
            }
            match numeric(&ops[j].op) {
                Some(n) if hj >= n && hj - n > slot => continue,
                Some(2) if hj >= 2 && hj - 2 <= slot && slot < hj => {
                    info[i].lazy = quiets_operands(&next);
                    break;
                }
                _ => break,
            }
        }
    }
}

fn pass1(m: &Module, ops: &[Op<'_>], results: u32) -> Result<(Vec<Info>, u32), String> {
    let mut ends: BTreeMap<usize, (u64, Option<u64>)> = BTreeMap::new();
    let mut open: Vec<usize> = Vec::new();
    let mut else_of: BTreeMap<usize, u64> = BTreeMap::new();
    for (i, o) in ops.iter().enumerate() {
        match o.op {
            Operator::Block { .. } | Operator::Loop { .. } | Operator::If { .. } => open.push(i),
            Operator::Else => {
                let top = *open.last().ok_or("else outside if")?;
                else_of.insert(top, o.off);
            }
            Operator::End => {
                if let Some(at) = open.pop() {
                    ends.insert(at, (o.off, else_of.get(&at).copied()));
                }
            }
            _ => {}
        }
    }
    let last = ops.last().ok_or("empty body")?.off;
    let mut frames = vec![Frame {
        kind: Kind::Func,
        start: 0,
        params: 0,
        results,
        open: 0,
        end: last,
        dead: false,
        inert: false,
    }];
    let mut info = vec![Info::default(); ops.len()];
    let mut h: u32 = 0;
    let mut max = 0u32;
    for (i, o) in ops.iter().enumerate() {
        let top = *frames.last().ok_or("end past the function")?;
        let opens = matches!(
            o.op,
            Operator::Block { .. } | Operator::Loop { .. } | Operator::If { .. }
        );
        if top.inert || top.dead {
            if opens {
                let mut f = top;
                f.inert = true;
                frames.push(f);
                continue;
            }
            match o.op {
                Operator::Else if !top.inert => {
                    let f = frames.last_mut().ok_or("frame")?;
                    f.dead = false;
                    h = f.start + f.params;
                }
                Operator::End if !top.inert => {
                    h = top.start + top.results;
                    info[i] = Info {
                        live: true,
                        h,
                        func_end: top.kind == Kind::Func,
                        ..Info::default()
                    };
                    frames.pop();
                }
                Operator::End => {
                    frames.pop();
                }
                _ => {}
            }
            continue;
        }
        info[i].live = true;
        info[i].h = h;
        let dest = |frames: &[Frame], d: u32| -> Result<Dest, String> {
            let n = frames.len();
            let f = frames
                .get(n.checked_sub(1 + d as usize).ok_or("label depth")?)
                .ok_or("label depth")?;
            Ok(f.dest())
        };
        match &o.op {
            Operator::Block { blockty } | Operator::Loop { blockty } | Operator::If { blockty } => {
                let (p, r) = arity(m, *blockty);
                if matches!(o.op, Operator::If { .. }) {
                    h -= 1;
                }
                let (end, els) = ends.get(&i).copied().ok_or("unclosed block")?;
                let kind = match o.op {
                    Operator::Block { .. } => Kind::Block,
                    Operator::Loop { .. } => Kind::Loop,
                    _ => Kind::If,
                };
                if kind == Kind::If {
                    info[i].alt = els.map_or(end, |e| e + 1);
                }
                frames.push(Frame {
                    kind,
                    start: h - p,
                    params: p,
                    results: r,
                    open: o.off,
                    end,
                    dead: false,
                    inert: false,
                });
            }
            Operator::Else => {
                info[i].alt = top.end;
                h = top.start + top.params;
            }
            Operator::End => {
                h = top.start + top.results;
                info[i].func_end = top.kind == Kind::Func;
                frames.pop();
            }
            Operator::Br { relative_depth } => {
                info[i].dests = vec![dest(&frames, *relative_depth)?];
                frames.last_mut().ok_or("frame")?.dead = true;
            }
            Operator::BrIf { relative_depth } => {
                h -= 1;
                info[i].dests = vec![dest(&frames, *relative_depth)?];
            }
            Operator::BrTable { targets } => {
                h -= 1;
                let mut ds = Vec::new();
                for t in targets.targets() {
                    ds.push(dest(&frames, t.map_err(|e| e.to_string())?)?);
                }
                ds.push(dest(&frames, targets.default())?);
                info[i].dests = ds;
                frames.last_mut().ok_or("frame")?.dead = true;
            }
            Operator::Return | Operator::Unreachable => {
                frames.last_mut().ok_or("frame")?.dead = true;
            }
            op => {
                let (pops, pushes) = effect(m, op).ok_or_else(|| format!("unsupported {op:?}"))?;
                h = h - pops + pushes;
            }
        }
        max = max.max(h).max(info[i].h);
    }
    Ok((info, max + 1))
}

#[path = "simd.rs"]
mod simd;

pub(crate) struct Ctx<'a> {
    fe: &'a Wasm,
    m: &'a Module,
    locals: u32,
    results: u32,
    shared: bool,
    globals: Vec<relift_wasm_formats::ValType>,
}

impl Ctx<'_> {
    fn slot(&self, d: u32) -> relift_ir::Reg {
        self.fe.slot((self.locals + d) * self.fe.stride())
    }

    fn pair(&self, b: &mut Builder, lo: relift_ir::Reg) -> Value {
        let hi = b.get(relift_ir::Reg(lo.0 + 1));
        let lo = b.get(lo);
        b.concat(hi, lo)
    }

    fn set_pair(&self, b: &mut Builder, lo: relift_ir::Reg, v: Value) {
        let l = b.extract(v, 0, Width::W64);
        let h = b.extract(v, 64, Width::W64);
        b.set(lo, l);
        b.set(relift_ir::Reg(lo.0 + 1), h);
    }

    pub(crate) fn get(&self, b: &mut Builder, d: u32, w: Width) -> Value {
        if w == Width::W128 {
            return self.pair(b, self.slot(d));
        }
        let v = b.get(self.slot(d));
        if w == Width::W64 { v } else { b.trunc(v, w) }
    }

    pub(crate) fn put(&self, b: &mut Builder, d: u32, v: Value) {
        let w = b.width(v);
        if w == Width::W128 {
            self.set_pair(b, self.slot(d), v);
        } else {
            let v = if w == Width::W64 {
                v
            } else {
                b.zext(v, Width::W64)
            };
            b.set(self.slot(d), v);
            if self.fe.stride() == 2 {
                let zero = b.konst(Width::W64, 0);
                b.set(relift_ir::Reg(self.slot(d).0 + 1), zero);
            }
        }
    }

    fn copy(&self, b: &mut Builder, from: u32, to: u32, n: u32, cond: Option<Value>) {
        if from == to {
            return;
        }
        let stride = self.fe.stride();
        for k in 0..n * stride {
            let src = self.fe.slot((self.locals + from) * stride + k);
            let dst = self.fe.slot((self.locals + to) * stride + k);
            let v = b.get(src);
            let v = match cond {
                Some(c) => {
                    let old = b.get(dst);
                    b.select(c, v, old)
                }
                None => v,
            };
            b.set(dst, v);
        }
    }
}

fn jump(t: u64) -> Exit {
    Exit {
        next: Next::Const(t),
        flow: Flow::Jump,
    }
}

fn konst(b: &mut Builder, w: Width, v: u64) -> Value {
    b.konst(w, u128::from(v))
}

/// The memory size in bytes: the register for a memory one thread owns,
/// and a fresh read of the shared size for a shared one, which another
/// thread may grow at any time.
fn mem_size(cx: &Ctx<'_>, b: &mut Builder) -> Value {
    if cx.shared {
        b.intrinsic("wasm.pure_size", &[], Some(Width::W64))
    } else {
        b.get(cx.fe.msize())
    }
}

/// The bounds check and effective address of an access of `n` bytes.
pub(crate) fn address(cx: &Ctx<'_>, b: &mut Builder, d: u32, arg: &MemArg, n: u32) -> Value {
    let base = cx.get(b, d, Width::W32);
    let base = b.zext(base, Width::W64);
    let off = konst(b, Width::W64, arg.offset);
    let ea = b.add(base, off);
    let len = konst(b, Width::W64, u64::from(n));
    let end = b.add(ea, len);
    let size = mem_size(cx, b);
    let out = b.cmp(CmpOp::Ult, size, end);
    b.guard(out, trap::MEMORY);
    ea
}

/// [`address`] plus the alignment check of an atomic access of `n` bytes.
fn atomic_address(cx: &Ctx<'_>, b: &mut Builder, d: u32, arg: &MemArg, n: u32) -> Value {
    let ea = address(cx, b, d, arg, n);
    if n > 1 {
        let mask = konst(b, Width::W64, u64::from(n - 1));
        let low = b.and(ea, mask);
        let zero = konst(b, Width::W64, 0);
        let bad = b.cmp(CmpOp::Ne, low, zero);
        b.guard(bad, trap::UNALIGNED);
    }
    ea
}

fn lift_atomic(cx: &Ctx<'_>, b: &mut Builder, a: Atomic, n: u32, w: Width, arg: &MemArg, h: u32) {
    let aw = Width::new(n.max(1) * 8);
    let sc = Order::SeqCst;
    let narrow = |b: &mut Builder, v: Value| if aw == Width::W64 { v } else { b.trunc(v, aw) };
    let widen = |b: &mut Builder, v: Value| if aw == w { v } else { b.zext(v, w) };
    match a {
        Atomic::Load => {
            let ea = atomic_address(cx, b, h - 1, arg, n);
            let v = b.load(ea, aw, Endian::Little, sc);
            let v = widen(b, v);
            cx.put(b, h - 1, v);
        }
        Atomic::Store => {
            let ea = atomic_address(cx, b, h - 2, arg, n);
            let v = cx.get(b, h - 1, Width::W64);
            let v = narrow(b, v);
            b.store(ea, v, Endian::Little, sc);
        }
        Atomic::Rmw(op) => {
            let ea = atomic_address(cx, b, h - 2, arg, n);
            let v = cx.get(b, h - 1, Width::W64);
            let v = narrow(b, v);
            let (iop, v) = match op {
                Rmw::Add => (AtomicOp::Add, v),
                Rmw::Sub => (AtomicOp::Add, b.un(UnOp::Neg, v)),
                Rmw::And => (AtomicOp::Clear, b.not(v)),
                Rmw::Or => (AtomicOp::Or, v),
                Rmw::Xor => (AtomicOp::Xor, v),
                Rmw::Xchg => (AtomicOp::Swap, v),
            };
            let old = b.atomic_rmw(iop, ea, v, Endian::Little, sc);
            let old = widen(b, old);
            cx.put(b, h - 2, old);
        }
        Atomic::Cmpxchg => {
            let ea = atomic_address(cx, b, h - 3, arg, n);
            let e = cx.get(b, h - 2, Width::W64);
            let e = narrow(b, e);
            let v = cx.get(b, h - 1, Width::W64);
            let v = narrow(b, v);
            let old = b.compare_swap(ea, e, v, Endian::Little, sc);
            let old = widen(b, old);
            cx.put(b, h - 3, old);
        }
        Atomic::Notify => {
            let ea = atomic_address(cx, b, h - 2, arg, n);
            let count = cx.get(b, h - 1, Width::W32);
            let woken = if cx.shared {
                b.intrinsic("wasm.notify", &[ea, count], Some(Width::W32))
            } else {
                konst(b, Width::W32, 0)
            };
            cx.put(b, h - 2, woken);
        }
        Atomic::Wait => {
            let ea = atomic_address(cx, b, h - 3, arg, n);
            if !cx.shared {
                let one = b.konst(Width::W1, 1);
                b.guard(one, trap::UNSHARED);
            }
            let e = cx.get(b, h - 2, w);
            let e = b.zext(e, Width::W64);
            let t = cx.get(b, h - 1, Width::W64);
            let nv = konst(b, Width::W64, u64::from(n));
            let r = b.intrinsic("wasm.wait", &[ea, e, t, nv], Some(Width::W32));
            cx.put(b, h - 3, r);
        }
    }
}

fn width_of(name: &str) -> Width {
    if name.starts_with("I64") || name.starts_with("F64") {
        Width::W64
    } else {
        Width::W32
    }
}

/// The trapping float-to-integer guards: a NaN traps as an invalid
/// conversion, a truncation outside the target's range as an overflow.
fn trunc_guards(b: &mut Builder, x: Value, from: Width, to: Width, signed: bool) {
    let (sign_bit, inf, one) = if from == Width::W32 {
        (1u64 << 31, 0x7f80_0000u64, 0x3f80_0000u64)
    } else {
        (
            1u64 << 63,
            0x7ff0_0000_0000_0000u64,
            0x3ff0_0000_0000_0000u64,
        )
    };
    let mask = konst(
        b,
        from,
        !sign_bit
            & if from == Width::W32 {
                0xffff_ffff
            } else {
                u64::MAX
            },
    );
    let abs = b.and(x, mask);
    let infv = konst(b, from, inf);
    let nan = b.cmp(CmpOp::Ult, infv, abs);
    b.guard(nan, trap::INVALID_CONV);
    let sb = konst(b, from, sign_bit);
    let neg = b.and(x, sb);
    let zero = konst(b, from, 0);
    let is_neg = b.cmp(CmpOp::Ne, neg, zero);
    let bound = match (from, to, signed) {
        (Width::W32, Width::W32, true) => 0x4f00_0000,
        (Width::W32, Width::W32, false) => 0x4f80_0000,
        (Width::W32, _, true) => 0x5f00_0000,
        (Width::W32, _, false) => 0x5f80_0000,
        (_, Width::W32, true) => 0x41e0_0000_0000_0000,
        (_, Width::W32, false) => 0x41f0_0000_0000_0000,
        (_, _, true) => 0x43e0_0000_0000_0000,
        (_, _, false) => 0x43f0_0000_0000_0000,
    };
    let bv = konst(b, from, bound);
    let small = b.cmp(CmpOp::Ult, abs, bv);
    let ok = if signed {
        let exact = match (from, to) {
            (Width::W32, Width::W32) => Some(0xcf00_0000),
            (Width::W32, _) => Some(0xdf00_0000),
            (_, Width::W32) => None,
            _ => Some(0xc3e0_0000_0000_0000),
        };
        let edge = match exact {
            Some(e) => {
                let ev = konst(b, from, e);
                b.cmp(CmpOp::Eq, x, ev)
            }
            None => {
                let lim = konst(b, from, 0x41e0_0000_0020_0000);
                let under = b.cmp(CmpOp::Ult, abs, lim);
                b.and(is_neg, under)
            }
        };
        b.or(small, edge)
    } else {
        let pos = b.not(is_neg);
        let a = b.and(pos, small);
        let onev = konst(b, from, one);
        let below_one = b.cmp(CmpOp::Ult, abs, onev);
        let c = b.and(is_neg, below_one);
        b.or(a, c)
    };
    let bad = b.not(ok);
    b.guard(bad, trap::INT_OVERFLOW);
}

/// Lifts every defined function of `m`.
///
/// # Errors
///
/// A body does not decode, or has an operator stage 1 has no shape for.
pub fn lift_module(m: &Module, bytes: &[u8]) -> Result<(Wasm, Vec<Lifted>), String> {
    let first = m.imported_funcs();
    use relift_wasm_formats::ValType::V128;
    let globals: Vec<_> = m.global_types().iter().map(|g| g.ty).collect();
    let mut wide = globals.contains(&V128)
        || m.types
            .iter()
            .any(|t| t.params.contains(&V128) || t.results.contains(&V128));
    let mut frame = 0u32;
    for (i, f) in m.funcs.iter().enumerate() {
        let ops = decode(bytes, f.body.ops.clone())?;
        let ty = m.func_type(first + i as u32);
        let l = (ty.params.len() + f.body.locals.len()) as u32;
        let (_, h) = pass1(m, &ops, ty.results.len() as u32)?;
        frame = frame.max(l.max(ty.results.len() as u32) + h);
        wide |= f.body.locals.contains(&V128) || ops.iter().any(|o| simd::shape(&o.op).is_some());
    }
    let stride = if wide { 2 } else { 1 };
    let fe = Wasm::with_stride(globals.len(), (frame * stride) as usize, stride);
    let mut out = Vec::new();
    for i in 0..m.funcs.len() as u32 {
        out.push(lift_func(&fe, m, bytes, first + i)?);
    }
    Ok((fe, out))
}

fn lift_func(fe: &Wasm, m: &Module, bytes: &[u8], index: u32) -> Result<Lifted, String> {
    let f = &m.funcs[(index - m.imported_funcs()) as usize];
    let ops = decode(bytes, f.body.ops.clone())?;
    let ty = m.func_type(index);
    let nparams = ty.params.len() as u32;
    let locals = nparams + f.body.locals.len() as u32;
    let results = ty.results.len() as u32;
    let (mut info, h) = pass1(m, &ops, results)?;
    mark_lazy(&ops, &mut info);
    let cx = Ctx {
        fe,
        m,
        locals,
        results,
        shared: m.memory_types().first().is_some_and(|t| t.shared),
        globals: m.global_types().iter().map(|g| g.ty).collect(),
    };
    let entry = f.body.start as u64;
    let mut blocks = BTreeMap::new();
    let mut tables = BTreeMap::new();
    let mut sites = Vec::new();
    let mut b = Builder::new(fe.regs(), Width::W64, entry);
    let zero = konst(&mut b, Width::W64, 0);
    for l in nparams * fe.stride()..locals * fe.stride() {
        b.set(fe.slot(l), zero);
    }
    let first = ops.first().map_or(entry, |o| o.off);
    blocks.insert(entry, Ok(b.finish((first - entry) as u32, jump(first))));
    for (o, inf) in ops.iter().zip(&info) {
        if !inf.live {
            continue;
        }
        let lifted = lift_op(&cx, o, inf, &mut blocks, &mut tables, &mut sites);
        let lifted = lifted.map_err(|message| LiftFailure {
            insn: u64::from(bytes[o.off as usize]),
            message,
        });
        blocks.insert(o.off, lifted);
    }
    Ok(Lifted {
        index,
        entry,
        span: (f.body.ops.end - f.body.start) as u64,
        blocks,
        tables,
        frame: (locals + h).max(results) * fe.stride(),
        sites,
    })
}

fn lift_op(
    cx: &Ctx<'_>,
    o: &Op<'_>,
    inf: &Info,
    blocks: &mut BTreeMap<u64, Result<Block, LiftFailure>>,
    tables: &mut BTreeMap<u64, Vec<u64>>,
    sites: &mut Vec<Site>,
) -> Result<Block, String> {
    use Operator as O;
    let fe = cx.fe;
    let mut bb = Builder::new(fe.regs(), Width::W64, o.off);
    let b = &mut bb;
    let h = inf.h;
    let next = o.off + u64::from(o.len);
    let mut exit = jump(next);
    let top = |k: u32| h - 1 - k;
    if let Some(s) = simd::shape(&o.op) {
        simd::lift(cx, b, &o.op, h, s);
        return Ok(bb.finish(o.len, exit));
    }
    match &o.op {
        O::Nop | O::Drop | O::Block { .. } | O::Loop { .. } => {}
        O::AtomicFence {
            ordering: wasmparser::Ordering::SeqCst,
        } => b.fence(Order::SeqCst),
        O::End if inf.func_end => {
            let stride = fe.stride();
            let start = (cx.locals + h - cx.results) * stride;
            for k in 0..cx.results * stride {
                let v = b.get(fe.slot(start + k));
                b.set(fe.slot(k), v);
            }
            exit = Exit {
                next: Next::Const(0),
                flow: Flow::Return,
            };
        }
        O::End => {}
        O::Else => exit = jump(inf.alt),
        O::If { .. } => {
            let c = cx.get(b, top(0), Width::W32);
            let z = konst(b, Width::W32, 0);
            let t = b.cmp(CmpOp::Ne, c, z);
            exit.next = Next::Select {
                cond: t,
                taken: next,
                not_taken: inf.alt,
            };
        }
        O::Br { .. } => {
            let d = inf.dests[0];
            cx.copy(b, h - d.arity, d.base, d.arity, None);
            exit = jump(d.target);
        }
        O::BrIf { .. } => {
            let d = inf.dests[0];
            let c = cx.get(b, top(0), Width::W32);
            let z = konst(b, Width::W32, 0);
            let t = b.cmp(CmpOp::Ne, c, z);
            let hv = h - 1;
            cx.copy(b, hv - d.arity, d.base, d.arity, Some(t));
            exit.next = Next::Select {
                cond: t,
                taken: d.target,
                not_taken: next,
            };
        }
        O::BrTable { .. } => {
            let hv = h - 1;
            let mut addrs = Vec::new();
            for (j, d) in inf.dests.iter().enumerate() {
                if d.arity == 0 || hv - d.arity == d.base {
                    addrs.push(d.target);
                    continue;
                }
                let a = copy_addr(o.off, j);
                let mut cb = Builder::new(fe.regs(), Width::W64, a);
                cx.copy(&mut cb, hv - d.arity, d.base, d.arity, None);
                blocks.insert(a, Ok(cb.finish(1, jump(d.target))));
                addrs.push(a);
            }
            let i = cx.get(b, top(0), Width::W32);
            let n = addrs.len() - 1;
            let nv = konst(b, Width::W32, n as u64);
            let inside = b.cmp(CmpOp::Ult, i, nv);
            let i = b.select(inside, i, nv);
            let t = pick(b, i, &addrs, 0);
            let mut uniq = addrs.clone();
            uniq.sort_unstable();
            uniq.dedup();
            tables.insert(o.off, uniq);
            exit = Exit {
                next: Next::Dynamic(t),
                flow: Flow::Jump,
            };
        }
        O::Return => {
            let stride = fe.stride();
            let start = (cx.locals + h - cx.results) * stride;
            for k in 0..cx.results * stride {
                let v = b.get(fe.slot(start + k));
                b.set(fe.slot(k), v);
            }
            exit = Exit {
                next: Next::Const(0),
                flow: Flow::Return,
            };
        }
        O::Unreachable => {
            let one = b.konst(Width::W1, 1);
            b.guard(one, trap::UNREACHABLE);
            // No fallthrough: the next byte may be dead and have no block.
            exit = Exit {
                next: Next::Const(0),
                flow: Flow::Return,
            };
        }
        O::Call { function_index } => {
            let t = cx.m.func_type(*function_index);
            let shift = (cx.locals + h - t.params.len() as u32) * fe.stride();
            sites.push(Site {
                pc: o.off,
                callee: Callee::Func(*function_index),
                shift,
            });
            exit = Exit {
                next: Next::Const(thunk_addr(o.off)),
                flow: Flow::Call { ret: next },
            };
        }
        O::CallIndirect {
            type_index,
            table_index,
        } => {
            let t = &cx.m.types[*type_index as usize];
            let shift = (cx.locals + h - 1 - t.params.len() as u32) * fe.stride();
            sites.push(Site {
                pc: o.off,
                callee: Callee::Indirect {
                    table: *table_index,
                    ty: *type_index,
                },
                shift,
            });
            exit = Exit {
                next: Next::Const(thunk_addr(o.off)),
                flow: Flow::Call { ret: next },
            };
        }
        O::Select | O::TypedSelect { .. } => {
            let c = cx.get(b, top(0), Width::W32);
            let z = konst(b, Width::W32, 0);
            let t = b.cmp(CmpOp::Ne, c, z);
            let w = if fe.stride() == 2 {
                Width::W128
            } else {
                Width::W64
            };
            let x = cx.get(b, top(2), w);
            let y = cx.get(b, top(1), w);
            let v = b.select(t, x, y);
            cx.put(b, top(2), v);
        }
        O::LocalGet { local_index } => {
            let src = fe.slot(*local_index * fe.stride());
            let v = if fe.stride() == 2 {
                cx.pair(b, src)
            } else {
                b.get(src)
            };
            cx.put(b, h, v);
        }
        O::LocalSet { local_index } | O::LocalTee { local_index } => {
            let dst = fe.slot(*local_index * fe.stride());
            if fe.stride() == 2 {
                let v = cx.get(b, top(0), Width::W128);
                cx.set_pair(b, dst, v);
            } else {
                let v = b.get(cx.slot(top(0)));
                b.set(dst, v);
            }
        }
        O::GlobalGet { global_index } => {
            let lo = b.get(fe.global(*global_index));
            let v = if cx.globals[*global_index as usize] == relift_wasm_formats::ValType::V128 {
                let hi = b.get(fe.global_hi(*global_index));
                b.concat(hi, lo)
            } else {
                lo
            };
            cx.put(b, h, v);
        }
        O::GlobalSet { global_index } => {
            let lo = b.get(cx.slot(top(0)));
            b.set(fe.global(*global_index), lo);
            if cx.globals[*global_index as usize] == relift_wasm_formats::ValType::V128 {
                let hi = b.get(relift_ir::Reg(cx.slot(top(0)).0 + 1));
                b.set(fe.global_hi(*global_index), hi);
            }
        }
        O::RefNull { .. } => {
            let v = konst(b, Width::W64, 0);
            cx.put(b, h, v);
        }
        O::RefFunc { function_index } => {
            let v = konst(b, Width::W64, u64::from(*function_index) + 1);
            cx.put(b, h, v);
        }
        O::RefIsNull => {
            let x = cx.get(b, top(0), Width::W64);
            let z = konst(b, Width::W64, 0);
            let v = b.cmp(CmpOp::Eq, x, z);
            cx.put(b, top(0), v);
        }
        O::I32Const { value } => {
            let v = konst(b, Width::W64, u64::from(*value as u32));
            cx.put(b, h, v);
        }
        O::I64Const { value } => {
            let v = konst(b, Width::W64, *value as u64);
            cx.put(b, h, v);
        }
        O::F32Const { value } => {
            let v = konst(b, Width::W64, u64::from(value.bits()));
            cx.put(b, h, v);
        }
        O::F64Const { value } => {
            let v = konst(b, Width::W64, value.bits());
            cx.put(b, h, v);
        }
        O::MemorySize { .. } => {
            let s = mem_size(cx, b);
            let sh = konst(b, Width::W64, 16);
            let p = b.bin(BinOp::LShr, s, sh);
            cx.put(b, h, p);
        }
        O::MemoryGrow { .. } => {
            let delta = cx.get(b, top(0), Width::W32);
            let s = mem_size(cx, b);
            let old = b.intrinsic("wasm.grow", &[s, delta], Some(Width::W32));
            let fail = konst(b, Width::W32, 0xffff_ffff);
            let ok = b.cmp(CmpOp::Ne, old, fail);
            let d64 = b.zext(delta, Width::W64);
            let sh = konst(b, Width::W64, 16);
            let bytes = b.bin(BinOp::Shl, d64, sh);
            let grown = b.add(s, bytes);
            let ns = b.select(ok, grown, s);
            b.set(fe.msize(), ns);
            cx.put(b, top(0), old);
        }
        O::MemoryInit { data_index, .. } => {
            let n = cx.get(b, top(0), Width::W32);
            let n = b.zext(n, Width::W64);
            let s = cx.get(b, top(1), Width::W32);
            let s = b.zext(s, Width::W64);
            let d = cx.get(b, top(2), Width::W32);
            let d = b.zext(d, Width::W64);
            let seg = konst(b, Width::W64, u64::from(*data_index));
            let len = b.intrinsic("wasm.pure_seg_len", &[seg], Some(Width::W64));
            let send = b.add(s, n);
            let bad_s = b.cmp(CmpOp::Ult, len, send);
            let size = mem_size(cx, b);
            let dend = b.add(d, n);
            let bad_d = b.cmp(CmpOp::Ult, size, dend);
            let bad = b.or(bad_s, bad_d);
            b.guard(bad, trap::MEMORY);
            b.intrinsic("wasm.init", &[seg, d, s, n], None);
        }
        O::TableGrow { table } => {
            let tb = konst(b, Width::W64, u64::from(*table));
            let v = cx.get(b, top(1), Width::W64);
            let n = cx.get(b, top(0), Width::W32);
            let external =
                cx.m.table_types()[*table as usize].elem == relift_wasm_formats::ValType::ExternRef;
            let flag = konst(b, Width::W64, u64::from(external));
            let old = b.intrinsic("wasm.table_grow", &[tb, v, n, flag], Some(Width::W32));
            cx.put(b, top(1), old);
        }
        O::TableSize { table } => {
            let tb = konst(b, Width::W64, u64::from(*table));
            let size = b.intrinsic("wasm.pure_table_size", &[tb], Some(Width::W64));
            cx.put(b, h, size);
        }
        O::TableGet { table } | O::TableSet { table } => {
            let set = matches!(o.op, O::TableSet { .. });
            let tb = konst(b, Width::W64, u64::from(*table));
            let idx = cx.get(b, top(u32::from(set)), Width::W32);
            let idx = b.zext(idx, Width::W64);
            let size = b.intrinsic("wasm.pure_table_size", &[tb], Some(Width::W64));
            let bad = b.cmp(CmpOp::Ule, size, idx);
            b.guard(bad, trap::TABLE);
            if set {
                let v = cx.get(b, top(0), Width::W64);
                let external = cx.m.table_types()[*table as usize].elem
                    == relift_wasm_formats::ValType::ExternRef;
                let flag = konst(b, Width::W64, u64::from(external));
                b.intrinsic("wasm.table_set", &[tb, idx, v, flag], None);
            } else {
                let v = b.intrinsic("wasm.table_get", &[tb, idx], Some(Width::W64));
                cx.put(b, top(0), v);
            }
        }
        O::TableFill { table } => {
            let tb = konst(b, Width::W64, u64::from(*table));
            let d = cx.get(b, top(2), Width::W32);
            let d = b.zext(d, Width::W64);
            let v = cx.get(b, top(1), Width::W64);
            let n = cx.get(b, top(0), Width::W32);
            let n = b.zext(n, Width::W64);
            let size = b.intrinsic("wasm.pure_table_size", &[tb], Some(Width::W64));
            let end = b.add(d, n);
            let bad = b.cmp(CmpOp::Ult, size, end);
            b.guard(bad, trap::TABLE);
            let external =
                cx.m.table_types()[*table as usize].elem == relift_wasm_formats::ValType::ExternRef;
            let flag = konst(b, Width::W64, u64::from(external));
            b.intrinsic("wasm.table_fill", &[tb, d, v, n, flag], None);
        }
        O::TableInit { elem_index, table } => {
            let n = cx.get(b, top(0), Width::W32);
            let n = b.zext(n, Width::W64);
            let s = cx.get(b, top(1), Width::W32);
            let s = b.zext(s, Width::W64);
            let d = cx.get(b, top(2), Width::W32);
            let d = b.zext(d, Width::W64);
            let seg = konst(b, Width::W64, u64::from(*elem_index));
            let tb = konst(b, Width::W64, u64::from(*table));
            let len = b.intrinsic("wasm.pure_elem_len", &[seg], Some(Width::W64));
            let size = b.intrinsic("wasm.pure_table_size", &[tb], Some(Width::W64));
            let send = b.add(s, n);
            let bad_s = b.cmp(CmpOp::Ult, len, send);
            let dend = b.add(d, n);
            let bad_d = b.cmp(CmpOp::Ult, size, dend);
            let bad = b.or(bad_s, bad_d);
            b.guard(bad, trap::TABLE);
            b.intrinsic("wasm.table_init", &[tb, seg, d, s, n], None);
        }
        O::ElemDrop { elem_index } => {
            let seg = konst(b, Width::W64, u64::from(*elem_index));
            b.intrinsic("wasm.elem_drop", &[seg], None);
        }
        O::TableCopy {
            dst_table,
            src_table,
        } => {
            let n = cx.get(b, top(0), Width::W32);
            let n = b.zext(n, Width::W64);
            let s = cx.get(b, top(1), Width::W32);
            let s = b.zext(s, Width::W64);
            let d = cx.get(b, top(2), Width::W32);
            let d = b.zext(d, Width::W64);
            let dt = konst(b, Width::W64, u64::from(*dst_table));
            let st = konst(b, Width::W64, u64::from(*src_table));
            let dsize = b.intrinsic("wasm.pure_table_size", &[dt], Some(Width::W64));
            let ssize = b.intrinsic("wasm.pure_table_size", &[st], Some(Width::W64));
            let send = b.add(s, n);
            let bad_s = b.cmp(CmpOp::Ult, ssize, send);
            let dend = b.add(d, n);
            let bad_d = b.cmp(CmpOp::Ult, dsize, dend);
            let bad = b.or(bad_s, bad_d);
            b.guard(bad, trap::TABLE);
            b.intrinsic("wasm.table_copy", &[dt, st, d, s, n], None);
        }
        O::DataDrop { data_index } => {
            let seg = konst(b, Width::W64, u64::from(*data_index));
            b.intrinsic("wasm.drop", &[seg], None);
        }
        O::MemoryCopy { .. } | O::MemoryFill { .. } => {
            let n = cx.get(b, top(0), Width::W32);
            let n = b.zext(n, Width::W64);
            let size = mem_size(cx, b);
            let d = cx.get(b, top(2), Width::W32);
            let d = b.zext(d, Width::W64);
            let dend = b.add(d, n);
            let bad = b.cmp(CmpOp::Ult, size, dend);
            let copy = matches!(o.op, O::MemoryCopy { .. });
            let s = if copy {
                let s = cx.get(b, top(1), Width::W32);
                let s = b.zext(s, Width::W64);
                let send = b.add(s, n);
                let bad2 = b.cmp(CmpOp::Ult, size, send);
                let any = b.or(bad, bad2);
                b.guard(any, trap::MEMORY);
                s
            } else {
                b.guard(bad, trap::MEMORY);
                cx.get(b, top(1), Width::W64)
            };
            let name = if copy { "wasm.copy" } else { "wasm.fill" };
            b.intrinsic(name, &[d, s, n], None);
        }
        op => {
            if let Some((a, n, w, arg)) = atomic_op(op) {
                lift_atomic(cx, b, a, n, w, &arg, h);
            } else if let Some((n, arg, store)) = mem_op(op) {
                lift_mem(cx, b, op, h, n, &arg, store);
            } else {
                lift_numeric(cx, b, op, h, inf.lazy)?;
            }
        }
    }
    Ok(bb.finish(o.len, exit))
}

/// The address `addrs[i]` as a balanced tree of selects on `i < mid`, where
/// `i` (32 bits) indexes `addrs` from `lo`: depth log2 of the table, so a
/// table of thousands of targets stays shallow.
fn pick(b: &mut Builder, i: Value, addrs: &[u64], lo: usize) -> Value {
    if addrs.len() == 1 || addrs.iter().all(|a| *a == addrs[0]) {
        return konst(b, Width::W64, addrs[0]);
    }
    let mid = addrs.len() / 2;
    let left = pick(b, i, &addrs[..mid], lo);
    let right = pick(b, i, &addrs[mid..], lo + mid);
    let m = konst(b, Width::W32, (lo + mid) as u64);
    let c = b.cmp(CmpOp::Ult, i, m);
    b.select(c, left, right)
}

fn lift_mem(
    cx: &Ctx<'_>,
    b: &mut Builder,
    op: &Operator<'_>,
    h: u32,
    n: u32,
    arg: &MemArg,
    store: bool,
) {
    let name = format!("{op:?}");
    let w = Width::new(n * 8);
    if store {
        let ea = address(cx, b, h - 2, arg, n);
        let v = cx.get(b, h - 1, Width::W64);
        let v = if w == Width::W64 { v } else { b.trunc(v, w) };
        b.store(ea, v, Endian::Little, Order::Plain);
    } else {
        let ea = address(cx, b, h - 1, arg, n);
        let v = b.load(ea, w, Endian::Little, Order::Plain);
        let to = width_of(&name);
        let v = if w == to {
            v
        } else if name.contains("S {") {
            b.sext(v, to)
        } else {
            b.zext(v, to)
        };
        cx.put(b, h - 1, v);
    }
}

fn lift_numeric(
    cx: &Ctx<'_>,
    b: &mut Builder,
    op: &Operator<'_>,
    h: u32,
    lazy: bool,
) -> Result<(), String> {
    let full = format!("{op:?}");
    let name = full.split([' ', '{']).next().unwrap_or("").to_string();
    let n = numeric(op).ok_or_else(|| format!("unsupported {full}"))?;
    let w = width_of(&name);
    let rest = &name[3..];
    let is_float = name.starts_with('F');
    if n == 2 {
        let x = cx.get(b, h - 2, w);
        let y = cx.get(b, h - 1, w);
        let r = if is_float {
            float_bin(b, w, rest, x, y, lazy)?
        } else {
            int_bin(b, w, rest, x, y)
        };
        cx.put(b, h - 2, r);
        return Ok(());
    }
    let d = h - 1;
    let r = match name.as_str() {
        "I32Eqz" | "I64Eqz" => {
            let x = cx.get(b, d, w);
            let z = konst(b, w, 0);
            b.cmp(CmpOp::Eq, x, z)
        }
        "I32Clz" | "I64Clz" => {
            let x = cx.get(b, d, w);
            b.un(UnOp::Clz, x)
        }
        "I32Ctz" | "I64Ctz" => {
            let x = cx.get(b, d, w);
            b.un(UnOp::Ctz, x)
        }
        "I32Popcnt" | "I64Popcnt" => {
            let x = cx.get(b, d, w);
            b.un(UnOp::Popcount, x)
        }
        _ if is_float
            && !name.contains("Convert")
            && !name.contains("Demote")
            && !name.contains("Promote")
            && !name.contains("Reinterpret") =>
        {
            let x = cx.get(b, d, w);
            let fop = match rest {
                "Abs" => FpOp::Abs,
                "Neg" => FpOp::Neg,
                "Ceil" => FpOp::RoundInt(FpRound::Ceil),
                "Floor" => FpOp::RoundInt(FpRound::Floor),
                "Trunc" => FpOp::RoundInt(FpRound::Zero),
                "Nearest" => FpOp::RoundInt(FpRound::TiesEven),
                "Sqrt" => FpOp::Sqrt,
                _ => return Err(format!("unsupported {full}")),
            };
            b.fp(fop, &[x], w)
        }
        _ => convert(cx, b, &name, d)?,
    };
    cx.put(b, d, r);
    Ok(())
}

fn convert(cx: &Ctx<'_>, b: &mut Builder, name: &str, d: u32) -> Result<Value, String> {
    let to = width_of(name);
    let from_name = name.rsplit(['I', 'F']).next().unwrap_or("");
    let src = &name[name.len() - from_name.len() - 1..];
    let from = width_of(src);
    let signed = name.ends_with('S');
    let src_float = src.starts_with('F');
    let x = cx.get(b, d, from);
    Ok(match name {
        "I32WrapI64" => b.trunc(x, Width::W32),
        "I64ExtendI32S" => b.sext(x, Width::W64),
        "I64ExtendI32U" => b.zext(x, Width::W64),
        "I32Extend8S" | "I32Extend16S" | "I64Extend8S" | "I64Extend16S" | "I64Extend32S" => {
            let k: u32 = name[9..name.len() - 1]
                .parse()
                .map_err(|_| name.to_string())?;
            let v = cx.get(b, d, to);
            let t = b.trunc(v, Width::new(k));
            b.sext(t, to)
        }
        _ if name.contains("Reinterpret") => x,
        "F32DemoteF64" | "F64PromoteF32" => b.fp(FpOp::Convert, &[x], to),
        _ if name.contains("Convert") && !src_float => {
            let op = if signed {
                FpOp::FromSInt
            } else {
                FpOp::FromUInt
            };
            b.fp(op, &[x], to)
        }
        _ if name.contains("Trunc") && src_float => {
            if !name.contains("Sat") {
                trunc_guards(b, x, from, to, signed);
            }
            let op = if signed {
                FpOp::ToSInt(FpRound::Zero)
            } else {
                FpOp::ToUInt(FpRound::Zero)
            };
            b.fp(op, &[x], to)
        }
        _ => return Err(format!("unsupported {name}")),
    })
}

fn int_bin(b: &mut Builder, w: Width, op: &str, x: Value, y: Value) -> Value {
    let n = u64::from(w.bits());
    let cmp = |b: &mut Builder, c: CmpOp, x: Value, y: Value| b.cmp(c, x, y);
    match op {
        "Eq" => cmp(b, CmpOp::Eq, x, y),
        "Ne" => cmp(b, CmpOp::Ne, x, y),
        "LtS" => cmp(b, CmpOp::Slt, x, y),
        "LtU" => cmp(b, CmpOp::Ult, x, y),
        "GtS" => cmp(b, CmpOp::Slt, y, x),
        "GtU" => cmp(b, CmpOp::Ult, y, x),
        "LeS" => cmp(b, CmpOp::Sle, x, y),
        "LeU" => cmp(b, CmpOp::Ule, x, y),
        "GeS" => cmp(b, CmpOp::Sle, y, x),
        "GeU" => cmp(b, CmpOp::Ule, y, x),
        "Add" => b.add(x, y),
        "Sub" => b.sub(x, y),
        "Mul" => b.bin(BinOp::Mul, x, y),
        "And" => b.and(x, y),
        "Or" => b.or(x, y),
        "Xor" => b.xor(x, y),
        "DivS" | "DivU" | "RemS" | "RemU" => {
            let z = konst(b, w, 0);
            let zero = b.cmp(CmpOp::Eq, y, z);
            b.guard(zero, trap::DIV_ZERO);
            if op == "DivS" {
                let min = konst(b, w, 1 << (n - 1));
                let m1 = konst(b, w, if n == 32 { 0xffff_ffff } else { u64::MAX });
                let a = b.cmp(CmpOp::Eq, x, min);
                let c = b.cmp(CmpOp::Eq, y, m1);
                let both = b.and(a, c);
                b.guard(both, trap::INT_OVERFLOW);
            }
            let bop = match op {
                "DivS" => BinOp::SDiv,
                "DivU" => BinOp::UDiv,
                "RemS" => BinOp::SRem,
                _ => BinOp::URem,
            };
            b.bin(bop, x, y)
        }
        _ => {
            let mask = konst(b, w, n - 1);
            let amt = b.and(y, mask);
            match op {
                "Shl" => b.bin(BinOp::Shl, x, amt),
                "ShrS" => b.bin(BinOp::AShr, x, amt),
                "ShrU" => b.bin(BinOp::LShr, x, amt),
                "Rotr" => b.bin(BinOp::RotR, x, amt),
                _ => {
                    let nn = konst(b, w, n);
                    let inv = b.sub(nn, amt);
                    let inv = b.and(inv, mask);
                    b.bin(BinOp::RotR, x, inv)
                }
            }
        }
    }
}

fn float_bin(
    b: &mut Builder,
    w: Width,
    op: &str,
    x: Value,
    y: Value,
    lazy: bool,
) -> Result<Value, String> {
    let f = w.bits();
    let fop = match op {
        "Add" => Some(FpOp::Add),
        "Sub" => Some(FpOp::Sub),
        "Mul" => Some(FpOp::Mul),
        "Div" => Some(FpOp::Div),
        _ => None,
    };
    if let Some(fop) = fop {
        if lazy {
            let name = match (op, f) {
                ("Add", 32) => "wasm.pure_lazy_f32_add",
                ("Sub", 32) => "wasm.pure_lazy_f32_sub",
                ("Mul", 32) => "wasm.pure_lazy_f32_mul",
                ("Div", 32) => "wasm.pure_lazy_f32_div",
                ("Add", _) => "wasm.pure_lazy_f64_add",
                ("Sub", _) => "wasm.pure_lazy_f64_sub",
                ("Mul", _) => "wasm.pure_lazy_f64_mul",
                _ => "wasm.pure_lazy_f64_div",
            };
            return Ok(b.intrinsic(name, &[x, y], Some(w)));
        }
        return Ok(b.fp(fop, &[x, y], w));
    }
    if op == "Copysign" {
        let sign = 1u64 << (f - 1);
        let s = konst(b, w, sign);
        let m = konst(b, w, if f == 32 { 0x7fff_ffff } else { u64::MAX >> 1 });
        let a = b.and(x, m);
        let c = b.and(y, s);
        return Ok(b.or(a, c));
    }
    let (name, width) = match (op, f) {
        ("Min", 32) => ("wasm.f32_min", Some(w)),
        ("Max", 32) => ("wasm.f32_max", Some(w)),
        ("Min", _) => ("wasm.f64_min", Some(w)),
        ("Max", _) => ("wasm.f64_max", Some(w)),
        ("Eq", 32) => ("wasm.f32_eq", Some(Width::W1)),
        ("Ne", 32) => ("wasm.f32_ne", Some(Width::W1)),
        ("Lt", 32) => ("wasm.f32_lt", Some(Width::W1)),
        ("Gt", 32) => ("wasm.f32_gt", Some(Width::W1)),
        ("Le", 32) => ("wasm.f32_le", Some(Width::W1)),
        ("Ge", 32) => ("wasm.f32_ge", Some(Width::W1)),
        ("Eq", _) => ("wasm.f64_eq", Some(Width::W1)),
        ("Ne", _) => ("wasm.f64_ne", Some(Width::W1)),
        ("Lt", _) => ("wasm.f64_lt", Some(Width::W1)),
        ("Gt", _) => ("wasm.f64_gt", Some(Width::W1)),
        ("Le", _) => ("wasm.f64_le", Some(Width::W1)),
        ("Ge", _) => ("wasm.f64_ge", Some(Width::W1)),
        _ => return Err(format!("unsupported F{f}{op}")),
    };
    Ok(b.intrinsic(name, &[x, y], width))
}
