//! C types and expressions for IR values.
//!
//! A value of width `w` lives in the smallest unsigned C type that holds it
//! and always holds its value modulo 2^w. Arithmetic runs in the wide type
//! (`uint64_t` up to 64 bits, `rl_u128` above), never in a promoted `int`.
//! A 128-bit register, and most 128-bit values ([`vectors`]), live in a
//! vector of two 64-bit lanes instead, so they stay in the host's vector
//! registers and their lanes are read and built with vector operations;
//! the context keeps `rl_u128` fields. Lane operations ([`lane_op`],
//! [`permute`]) work on and give that vector type.

use relift_ir::{
    AtomicOp, BinOp, Block, CmpOp, Endian, ExtKind, FpOp, IoMap, LaneKind, LaneOp, Op, Order,
    Permute, Reg, UnOp, Value, Width,
};

use relift_guest::Frontend;

/// The C type of a value of width `w`.
pub(crate) fn cty(w: Width) -> &'static str {
    match w.bits() {
        0..=8 => "uint8_t",
        9..=16 => "uint16_t",
        17..=32 => "uint32_t",
        33..=64 => "uint64_t",
        _ => "rl_u128",
    }
}

fn wide(w: Width) -> &'static str {
    if w.bits() <= 64 {
        "uint64_t"
    } else {
        "rl_u128"
    }
}

fn natural(w: Width) -> bool {
    matches!(w.bits(), 8 | 16 | 32 | 64 | 128)
}

/// `e` (in the wide type) reduced to width `w`, as the initializer of a
/// local of its C type: a natural width needs nothing, the conversion to
/// the local's type reduces it; other widths are masked.
fn fit(e: &str, w: Width) -> String {
    if natural(w) {
        e.to_string()
    } else {
        format!("({e}) & {}", mask(w))
    }
}

fn mask(w: Width) -> String {
    if w.bits() <= 32 {
        format!("{:#x}u", w.mask())
    } else if w.bits() <= 64 {
        format!("UINT64_C({:#x})", w.mask())
    } else {
        format!("rl_e_m128({})", w.bits())
    }
}

/// A C constant of width `w`.
pub(crate) fn lit(v: u128, w: Width) -> String {
    let v = v & w.mask();
    if w.bits() <= 64 {
        format!("UINT64_C({v:#x})")
    } else if v >> 64 == 0 {
        format!("((rl_u128)UINT64_C({:#x}))", v as u64)
    } else if v == u128::MAX {
        "(~(rl_u128)0)".into()
    } else {
        format!(
            "(((rl_u128)UINT64_C({:#x}) << 64) | UINT64_C({:#x}))",
            (v >> 64) as u64,
            v as u64
        )
    }
}

/// A C constant of width `w` whose type is the C type of the width, so it
/// can stand wherever a local of that width would.
pub(crate) fn typed_lit(v: u128, w: Width) -> String {
    let v = v & w.mask();
    match cty(w) {
        "uint8_t" | "uint16_t" => format!("(({}){v:#x})", cty(w)),
        "uint32_t" => format!("UINT32_C({v:#x})"),
        _ => lit(v, w),
    }
}

/// The vector type of 128-bit registers and of the 128-bit values that
/// [`vectors`] gives it, two 64-bit lanes (lane 0 the low half).
pub(crate) const VQ: &str = "rl_e_vq";

/// The C type of register `r` of width `w`: a 128-bit register is a
/// vector ([`VQ`]), the rest as [`cty`].
pub(crate) fn reg_ty(w: Width) -> &'static str {
    if w.bits() == 128 { VQ } else { cty(w) }
}

/// Which 128-bit values of `b` live in the vector type ([`VQ`]) instead of
/// `rl_u128`: register reads, 16-byte loads, 64-bit lane concatenations and
/// lane operations always do; constants, zero extensions and bitwise operations do unless
/// a use needs the integer form (an add, a shift, a compare and other
/// operations without a vector form, which then convert). With `regs`
/// false the registers keep `rl_u128` ([`crate::Options::regs_in_context`])
/// and so does every value.
pub(crate) fn vectors(b: &Block, regs: bool) -> Vec<bool> {
    if !regs {
        return vec![false; b.insts.len()];
    }
    let wv = |v: Value| b.insts[v.index()].width.unwrap_or(Width::W1).bits();
    let zero = |v: Value| matches!(b.insts[v.index()].op, Op::Const(k) if k.get() == 0);
    let mut vec: Vec<bool> = b
        .insts
        .iter()
        .map(|i| {
            i.width.is_some_and(|w| w.bits() == 128)
                && match &i.op {
                    Op::Get(_) | Op::Const(_) | Op::Select(..) => true,
                    Op::Load { order, endian, .. } => {
                        *order == Order::Plain && *endian == Endian::Little
                    }
                    Op::Concat(h, l) => (wv(*h) == 64 || zero(*h)) && wv(*l) <= 64,
                    Op::Ext(ExtKind::Zero, x) => wv(*x) <= 64,
                    Op::Bin(BinOp::And | BinOp::Or | BinOp::Xor, ..) | Op::Un(UnOp::Not, _) => true,
                    Op::Lane(..) | Op::Permute(_) => true,
                    _ => false,
                }
        })
        .collect();
    loop {
        let mut changed = false;
        for i in 0..b.insts.len() {
            let flexible = |vec: &[bool], v: Value| match b.insts[v.index()].op {
                Op::Get(_) | Op::Load { .. } | Op::Concat(..) | Op::Lane(..) | Op::Permute(_) => {
                    false
                }
                _ => vec[v.index()],
            };
            let scalar_use: Vec<Value> = match &b.insts[i].op {
                Op::Set(..)
                | Op::Store { .. }
                | Op::Extract(..)
                | Op::Lane(..)
                | Op::Permute(_) => Vec::new(),
                Op::Bin(BinOp::And | BinOp::Or | BinOp::Xor, ..)
                | Op::Un(UnOp::Not, _)
                | Op::Select(..)
                    if vec[i] =>
                {
                    Vec::new()
                }
                Op::Select(_, x, y) => vec![*x, *y],
                op => op.operands(),
            };
            for v in scalar_use {
                if flexible(&vec, v) {
                    vec[v.index()] = false;
                    changed = true;
                }
            }
            if vec[i]
                && match &b.insts[i].op {
                    Op::Bin(_, x, y) | Op::Select(_, x, y) => !vec[x.index()] && !vec[y.index()],
                    Op::Un(_, x) => !vec[x.index()],
                    _ => false,
                }
            {
                vec[i] = false;
                changed = true;
            }
        }
        if !changed {
            return vec;
        }
    }
}

/// `e`, a value in the representation `from` (vector or not), in the
/// representation `to`.
pub(crate) fn conv(e: String, from: bool, to: bool) -> String {
    match (from, to) {
        (true, false) => format!("rl_e_v2u({e})"),
        (false, true) => format!("rl_e_u2v({e})"),
        _ => e,
    }
}

/// A 128-bit constant as a vector literal.
fn vlit(v: u128) -> String {
    format!(
        "RL_E_VQ(UINT64_C({:#x}), UINT64_C({:#x}))",
        v as u64,
        (v >> 64) as u64
    )
}

/// The C expressions that stand for values of `b` in place of a local:
/// constants, and reads of registers the block does not write (sets apply
/// when the block exits, so such a read would otherwise see the entry
/// value through its local anyway).
pub(crate) fn inlined(b: &Block, vec: &[bool]) -> Vec<Option<String>> {
    let written: Vec<Reg> = b
        .insts
        .iter()
        .filter_map(|i| match i.op {
            Op::Set(r, _) => Some(r),
            _ => None,
        })
        .collect();
    b.insts
        .iter()
        .enumerate()
        .map(|(k, i)| match i.op {
            Op::Const(c) if vec[k] => Some(vlit(c.get())),
            Op::Const(c) => Some(typed_lit(c.get(), i.width.unwrap_or(Width::W1))),
            Op::Get(r) if !written.contains(&r) => Some(reg(r)),
            _ => None,
        })
        .collect()
}

/// Count uses after the C carry idiom has replaced the wide comparison.
/// Only pure integer operations can disappear. Keep effects as roots even
/// when nothing reads their result. Count exits and consumers that can
/// expand an operand more than once as multiple uses.
pub(crate) fn integer_uses(b: &Block) -> Vec<u8> {
    let mut uses = vec![0u8; b.insts.len()];
    match b.exit.next {
        relift_ir::Next::Select { cond: v, .. } | relift_ir::Next::Dynamic(v) => {
            uses[v.index()] = 2
        }
        relift_ir::Next::Const(_) => {}
    }
    for (i, inst) in b.insts.iter().enumerate().rev() {
        let pure = matches!(
            inst.op,
            Op::Bin(..)
                | Op::Cmp(..)
                | Op::Un(..)
                | Op::Ext(..)
                | Op::Extract(..)
                | Op::Concat(..)
                | Op::Select(..)
        );
        if !pure {
            uses[i] = 2;
        } else if uses[i] == 0 {
            continue;
        }
        let single = match inst.op {
            Op::Bin(op, ..) => matches!(
                op,
                BinOp::Add | BinOp::Sub | BinOp::And | BinOp::Or | BinOp::Xor | BinOp::Mul
            ),
            Op::Set(..) | Op::Load { .. } => true,
            _ => pure,
        };
        let mut read = |v: Value| {
            let count = &mut uses[v.index()];
            *count = count.saturating_add(if single { 1 } else { 2 });
        };
        if let Some((_, x, y, ..)) = carry_operands(b, &inst.op) {
            read(x);
            read(y);
        } else {
            for v in inst.op.operands() {
                read(v);
            }
        }
    }
    uses
}

fn carry_operands(b: &Block, op: &Op) -> Option<(ExtKind, Value, Value, bool, u32)> {
    let Op::Cmp(CmpOp::Eq | CmpOp::Ne, x, y) = *op else {
        return None;
    };
    carry_test(b, x, y).or_else(|| carry_test(b, y, x))
}

/// The C local of value `v`.
pub(crate) fn val(v: Value) -> String {
    format!("v{}", v.0)
}

/// The C local of register `r`.
pub(crate) fn reg(r: Reg) -> String {
    format!("r{}", r.index())
}

fn sx(e: &str, w: Width) -> String {
    // The natural widths convert through the signed type of the width;
    // clang and zig cc reduce modulo 2^n.
    match w.bits() {
        8 => return format!("(int64_t)(int8_t)({e})"),
        16 => return format!("(int64_t)(int16_t)({e})"),
        32 => return format!("(int64_t)(int32_t)({e})"),
        64 => return format!("(int64_t)({e})"),
        128 => return format!("(rl_e_s128)({e})"),
        _ => {}
    }
    if w.bits() <= 64 {
        format!("rl_e_sx64((uint64_t)({e}), {})", w.bits())
    } else {
        format!("rl_e_sx128((rl_u128)({e}), {})", w.bits())
    }
}

/// What one instruction emits.
pub(crate) enum Emitted {
    /// A value: its C expression.
    Value(String),
    /// A statement with no value.
    Stmt(String),
    /// A register write, applied when the block exits.
    Set(Reg, String),
    /// A guard: leave for slow path `code` when the value is 1.
    Guard(Value, u32),
}

/// How the values of one block are written: `inl` holds the expressions
/// that stand for some values in place of their locals ([`inlined`]),
/// `vec` which values are vectors ([`vectors`]) and `vregs` whether the
/// 128-bit registers are.
pub(crate) struct Lowering<'a> {
    pub(crate) inl: &'a [Option<String>],
    pub(crate) vec: &'a [bool],
    pub(crate) vregs: bool,
    /// Whether guest stores set write marks ([`crate::Options::write_marks`]).
    pub(crate) marks: bool,
}

/// The C for instruction `i` of `b`, or why it cannot be expressed.
///
/// `zero` holds the registers a guard earlier in the block has shown to be
/// zero (guards leave when their [`Frontend::guard_state`] is not).
pub(crate) fn emit_op(
    fe: &dyn Frontend,
    b: &Block,
    i: usize,
    lw: &Lowering<'_>,
    zero: &[Reg],
    io: &IoMap,
) -> Result<Emitted, String> {
    let Lowering {
        inl,
        vec,
        vregs,
        marks,
    } = *lw;
    let inst = &b.insts[i];
    let wv = |v: Value| b.insts[v.index()].width.unwrap_or(Width::W1);
    let w = inst.width.unwrap_or(Width::W1);
    let u = wide(w);
    let raw = |v: Value| inl[v.index()].clone().unwrap_or_else(|| val(v));
    let vv = |v: Value| conv(raw(v), vec[v.index()], true);
    let val = |v: Value| conv(raw(v), vec[v.index()], false);
    if vec[i] {
        let e = match &inst.op {
            Op::Const(c) => vlit(c.get()),
            Op::Get(r) => reg(*r),
            Op::Select(c, x, y) => format!("{} ? {} : {}", val(*c), vv(*x), vv(*y)),
            Op::Bin(BinOp::And, x, y) => format!("{} & {}", vv(*x), vv(*y)),
            Op::Bin(BinOp::Or, x, y) => format!("{} | {}", vv(*x), vv(*y)),
            Op::Bin(BinOp::Xor, x, y) => format!("{} ^ {}", vv(*x), vv(*y)),
            Op::Un(UnOp::Not, x) => format!("~{}", vv(*x)),
            Op::Ext(ExtKind::Zero, x) => format!("RL_E_VQ({}, 0)", val(*x)),
            Op::Concat(_, l) if wv(*l).bits() < 64 => format!("RL_E_VQ({}, 0)", val(*l)),
            Op::Concat(h, l) => format!("RL_E_VQ({}, {})", val(*l), val(*h)),
            Op::Load { addr, .. } => format!("rl_e_u2v(rl_ld128(mem, {}))", val(*addr)),
            Op::Lane(op, args) => lane_op(*op, &lane_args(*op, args, &vv, &val)),
            Op::Permute(p) => permute(p, &vv(p.a), p.b.map(vv).as_deref()),
            op => return Err(format!("no vector form of {op:?}")),
        };
        return Ok(Emitted::Value(e));
    }
    if let Op::Extract(x, lo) = inst.op
        && vec[x.index()]
        && let Some(e) = lane(&raw(x), lo, w)
    {
        return Ok(Emitted::Value(e));
    }
    let a = |v: &Value| {
        if cty(wv(*v)) == u {
            val(*v)
        } else {
            format!("({u}){}", val(*v))
        }
    };
    let e = match &inst.op {
        Op::Const(c) => fit(&lit(c.get(), w), w),
        Op::Get(r) => reg(*r),
        Op::Set(r, v) if vregs && wv(*v).bits() == 128 => return Ok(Emitted::Set(*r, vv(*v))),
        Op::Set(r, v) if marks && fe.stack_pointer() == Some(*r) => {
            return Ok(Emitted::Set(*r, format!("RL_E_SP_SET({})", val(*v))));
        }
        Op::Set(r, v) => return Ok(Emitted::Set(*r, val(*v))),
        Op::Guard(c, code) => return Ok(Emitted::Guard(*c, *code)),
        Op::Un(op, x) => {
            let x64 = w.bits() <= 64;
            let ax = a(x);
            let n = w.bits();
            let e = match op {
                UnOp::Not if n == 1 => return Ok(Emitted::Value(format!("!{}", val(*x)))),
                UnOp::Not => format!("~{ax}"),
                UnOp::Neg => format!("({u})0 - {ax}"),
                UnOp::Clz if x64 => format!("rl_e_clz64({ax}, {n})"),
                UnOp::Clz => format!("rl_e_clz128({ax}, {n})"),
                UnOp::Ctz if x64 => format!("rl_e_ctz64({ax}, {n})"),
                UnOp::Ctz => format!("rl_e_ctz128({ax}, {n})"),
                UnOp::Popcount if x64 => format!("(uint64_t)__builtin_popcountll({ax})"),
                UnOp::Popcount => format!("rl_e_popcount128({ax})"),
                UnOp::BitReverse if x64 => format!("rl_e_rbit64({ax}) >> {}", 64 - n),
                UnOp::BitReverse => format!("rl_e_rbit128({ax}) >> {}", 128 - n),
                UnOp::ByteSwap => match n {
                    8 => ax,
                    16 => format!("__builtin_bswap16((uint16_t){})", val(*x)),
                    32 => format!("__builtin_bswap32((uint32_t){})", val(*x)),
                    64 => format!("__builtin_bswap64({ax})"),
                    128 => format!("rl_e_bswap128({ax})"),
                    _ if x64 => format!("__builtin_bswap64({ax}) >> {}", 64 - n),
                    _ => format!("rl_e_bswap128({ax}) >> {}", 128 - n),
                },
            };
            fit(&e, w)
        }
        Op::Bin(op, x, y) => {
            let (ax, ay) = (a(x), a(y));
            let n = w.bits();
            let x64 = n <= 64;
            let amt = val(*y);
            // A constant shift amount below the width needs no range check.
            let k = match b.insts[y.index()].op {
                Op::Const(k) if k.get() < u128::from(n) => Some(k.get()),
                _ => None,
            };
            let e = match (op, k) {
                (BinOp::Shl, Some(k)) => format!("{ax} << {k}"),
                (BinOp::LShr, Some(k)) => format!("{ax} >> {k}"),
                (BinOp::AShr, Some(k)) => format!("({u})({} >> {k})", sx(&val(*x), w)),
                _ => match op {
                    BinOp::Add => format!("{ax} + {ay}"),
                    BinOp::Sub => format!("{ax} - {ay}"),
                    BinOp::Mul => format!("{ax} * {ay}"),
                    BinOp::And => format!("{ax} & {ay}"),
                    BinOp::Or => format!("{ax} | {ay}"),
                    BinOp::Xor => format!("{ax} ^ {ay}"),
                    BinOp::UDiv => format!("{ay} ? {ax} / {ay} : 0"),
                    BinOp::URem => format!("{ay} ? {ax} % {ay} : {ax}"),
                    BinOp::SDiv if x64 => format!("rl_e_sdiv64({ax}, {ay}, {n})"),
                    BinOp::SDiv => format!("rl_e_sdiv128({ax}, {ay}, {n})"),
                    BinOp::SRem if x64 => format!("rl_e_srem64({ax}, {ay}, {n})"),
                    BinOp::SRem => format!("rl_e_srem128({ax}, {ay}, {n})"),
                    // Wider than 64 bits: shift the two halves (rl_e_*128), never a
                    // variable i128 shift. clang 23.1 SLP-vectorizes neighbouring
                    // ones into <2 x i128> shifts that crash X86 isel (LLVM #233186).
                    BinOp::Shl if !x64 => {
                        format!("rl_e_shl128({ax}, {amt} >= {n} ? 128u : (unsigned){amt})")
                    }
                    BinOp::LShr if !x64 => {
                        format!("rl_e_lshr128({ax}, {amt} >= {n} ? 128u : (unsigned){amt})")
                    }
                    BinOp::AShr if !x64 => {
                        let s = sx(&val(*x), w);
                        format!(
                            "rl_e_ashr128({s}, {amt} >= {n} ? {} : (unsigned){amt})",
                            n - 1
                        )
                    }
                    BinOp::Shl => format!("{amt} >= {n} ? 0 : {ax} << (unsigned){amt}"),
                    BinOp::LShr => format!("{amt} >= {n} ? 0 : {ax} >> (unsigned){amt}"),
                    BinOp::AShr => {
                        let s = sx(&val(*x), w);
                        format!("({u})({s} >> ({amt} >= {n} ? {} : (unsigned){amt}))", n - 1)
                    }
                    BinOp::RotR if x64 => format!("rl_e_ror64({ax}, (unsigned)({amt} % {n}), {n})"),
                    BinOp::RotR => format!("rl_e_ror128({ax}, (unsigned)({amt} % {n}), {n})"),
                },
            };
            fit(&e, w)
        }
        Op::Cmp(op, ..) if let Some(e) = carry_operands(b, &inst.op) => {
            let (ext, x, y, sub, n) = e;
            let (vx, vy) = (val(x), val(y));
            let name = match (ext, sub) {
                (ExtKind::Zero, false) => "cf_add",
                (ExtKind::Zero, true) => "cf_sub",
                (ExtKind::Sign, false) => "vf_add",
                (ExtKind::Sign, true) => "vf_sub",
            };
            let not = if *op == CmpOp::Eq { "!" } else { "" };
            format!("{not}rl_e_{name}{n}({vx}, {vy})")
        }
        Op::Cmp(op, x, y) => {
            let wx = wv(*x);
            let (vx, vy) = (val(*x), val(*y));
            match op {
                CmpOp::Eq => format!("{vx} == {vy}"),
                CmpOp::Ne => format!("{vx} != {vy}"),
                CmpOp::Ult => format!("{vx} < {vy}"),
                CmpOp::Ule => format!("{vx} <= {vy}"),
                CmpOp::Slt => format!("{} < {}", sx(&vx, wx), sx(&vy, wx)),
                CmpOp::Sle => format!("{} <= {}", sx(&vx, wx), sx(&vy, wx)),
            }
        }
        Op::Select(c, x, y) => format!("{} ? {} : {}", val(*c), val(*x), val(*y)),
        Op::Ext(ExtKind::Zero, x) => format!("({}){}", cty(w), val(*x)),
        Op::Ext(ExtKind::Sign, x) => {
            let s = sx(&val(*x), wv(*x));
            let s = if w.bits() > 64 && wv(*x).bits() <= 64 {
                format!("(rl_e_s128){s}")
            } else {
                s
            };
            fit(&format!("({u}){s}"), w)
        }
        Op::Extract(x, 0) => fit(&a(x), w),
        Op::Extract(x, lo) => {
            let ux = wide(wv(*x));
            fit(&format!("(({ux}){} >> {lo})", val(*x)), w)
        }
        Op::Concat(h, l) => {
            let wl = wv(*l).bits();
            fit(&format!("(({u}){} << {wl}) | ({u}){}", val(*h), val(*l)), w)
        }
        Op::Load {
            addr,
            endian,
            order,
        } => {
            let n = bytes(w)?;
            let ad = val(*addr);
            if fe.ram_words() {
                if *endian != Endian::Big || *order != Order::Plain {
                    return Err("a little-endian or ordered access to word-layout RAM".into());
                }
                return Ok(Emitted::Value(fit(
                    &format!(
                        "({{ uint64_t a_ = (uint64_t)({ad}); {}; }})",
                        crate::time::words_load(n, "a_")
                    ),
                    w,
                )));
            }
            let raw = match order {
                Order::Plain => format!("rl_ld{}(mem, {ad})", n * 8),
                Order::AcquirePc if n <= 8 => format!("rl_ldapr(mem, {ad}, {n})"),
                _ if n <= 8 => format!("rl_ldar(mem, {ad}, {n})"),
                _ => return Err("an ordered 128-bit load".into()),
            };
            swap(&fit(&raw, w), w, *endian)?
        }
        Op::Store {
            addr,
            value,
            endian,
            order,
        } => {
            let wv = wv(*value);
            let n = bytes(wv)?;
            if fe.ram_words() {
                if *endian != Endian::Big || *order != Order::Plain {
                    return Err("a little-endian or ordered access to word-layout RAM".into());
                }
                let mut st = crate::time::words_store(n, "a_", "v_");
                if let Some(m) = mark(fe, b, marks, *addr, "a_", n) {
                    st.push_str(&format!(" {m};"));
                }
                return Ok(Emitted::Stmt(format!(
                    "({{ uint64_t a_ = (uint64_t)({}); {} v_ = ({}){}; {st} (void)0; }})",
                    val(*addr),
                    crate::time::ty_of(n),
                    crate::time::ty_of(n),
                    val(*value)
                )));
            }
            let v = swap(&val(*value), wv, *endian)?;
            let ad = val(*addr);
            let st = match order {
                Order::Plain => format!("rl_st{}(mem, {ad}, {v})", n * 8),
                _ if n <= 8 => format!("rl_stlr(mem, {ad}, {n}, (uint64_t)({v}))"),
                _ => return Err("an ordered 128-bit store".into()),
            };
            return Ok(Emitted::Stmt(match mark(fe, b, marks, *addr, &ad, n) {
                Some(m) => format!("{st}; {m}"),
                None => st,
            }));
        }
        Op::LoadExclusive {
            addr,
            endian,
            order,
        } => {
            let n = bytes(w)?;
            if n == 16 {
                little(*endian)?;
            }
            let (m, ord) = (fe.monitor(), ord(*order));
            let ad = val(*addr);
            if n == 16 {
                format!(
                    "({{ uint64_t hi_; uint64_t lo_ = rl_ldxp64({m}, mem, {ad}, &hi_, {ord}); ((rl_u128)hi_ << 64) | lo_; }})"
                )
            } else {
                swap(
                    &fit(&format!("rl_ldx({m}, mem, {ad}, {n}, {ord})"), w),
                    w,
                    *endian,
                )?
            }
        }
        Op::StoreExclusive {
            addr,
            value,
            endian,
            order,
        } => {
            let n = bytes(wv(*value))?;
            if n == 16 {
                little(*endian)?;
            }
            let (m, ord) = (fe.monitor(), ord(*order));
            let ad = val(*addr);
            let v = swap(&val(*value), wv(*value), *endian)?;
            let e = if n == 16 {
                format!(
                    "(uint8_t)!rl_stxp64({m}, mem, {ad}, (uint64_t){v}, (uint64_t)({v} >> 64), {ord})"
                )
            } else {
                format!("(uint8_t)!rl_stx({m}, mem, {ad}, {n}, (uint64_t){v}, {ord})")
            };
            marked(e, "uint8_t", mark_always(marks, &ad, n))
        }
        Op::ClearExclusive => return Ok(Emitted::Stmt(format!("rl_clrex({})", fe.monitor()))),
        Op::Fence(o) => {
            return Ok(Emitted::Stmt(
                match o {
                    Order::Plain => "(void)0",
                    Order::Acquire | Order::AcquirePc => "rl_dmb_ld()",
                    Order::Release => "rl_dmb_st()",
                    Order::AcqRel | Order::SeqCst => "rl_dmb_full()",
                }
                .into(),
            ));
        }
        Op::Fp(op, args) => {
            let from = args.first().map(|v| wv(*v)).unwrap_or(w);
            let exprs: Vec<String> = args.iter().map(|v| val(*v)).collect();
            let state = |r: Reg| {
                if zero.contains(&r) {
                    "0u".to_string()
                } else {
                    reg(r)
                }
            };
            match fe.fp(*op, from, w, &exprs, &state) {
                Some(e) => fit(&e, w),
                None => {
                    let sign = lit(1u128 << (w.bits() - 1), w);
                    let x = exprs.first().cloned().unwrap_or_default();
                    match op {
                        FpOp::Neg => fit(&format!("({u}){x} ^ {sign}"), w),
                        FpOp::Abs => fit(&format!("({u}){x} & ~{sign}"), w),
                        _ => return Err(format!("FP operation {op:?}")),
                    }
                }
            }
        }
        Op::Intrinsic(call) => {
            let name = call.name;
            let exprs: Vec<String> = call.args.iter().map(|v| val(*v)).collect();
            let mut e = fe
                .intrinsic(name, &exprs)
                .ok_or_else(|| format!("intrinsic {name}"))?;
            if let Some((k, n)) = fe.intrinsic_store(name)
                && let Some(ad) = exprs.get(k)
                && let Some(m) = mark_always(marks, ad, n)
            {
                e = if inst.width.is_none() {
                    format!("{e}; {m}")
                } else {
                    marked(e, cty(w), Some(m))
                };
            }
            if inst.width.is_none() {
                return Ok(Emitted::Stmt(e));
            }
            fit(&e, w)
        }
        Op::Tick(_) | Op::TickIf(..) | Op::IoLoad { .. } | Op::IoStore { .. } | Op::Sync => {
            return crate::time::emit(fe, b, i, &val, io);
        }
        Op::Lane(op, args) => {
            let e = lane_op(*op, &lane_args(*op, args, &vv, &val));
            return Ok(Emitted::Value(conv(e, op.kind != LaneKind::Extract, false)));
        }
        Op::Permute(p) => conv(permute(p, &vv(p.a), p.b.map(vv).as_deref()), true, false),
        Op::Crypto(op, x) => fe
            .crypto(*op, &val(*x))
            .ok_or_else(|| format!("cipher step {op:?}"))?,
        Op::Pac {
            data,
            modifier,
            key0,
            key1,
        } => {
            let (d, m, k0, k1) = (val(*data), val(*modifier), val(*key0), val(*key1));
            fe.pac([&d, &m, &k0, &k1])
                .ok_or_else(|| "pointer authentication".to_string())?
        }
        Op::AtomicRmw {
            op,
            addr,
            value,
            endian,
            order,
        } => {
            little(*endian)?;
            let n = bytes(w)?;
            let (ad, v, o) = (val(*addr), val(*value), ord(*order));
            let k = atomic_name(*op);
            let m = mark_always(marks, &ad, n);
            if n == 16 {
                marked(
                    format!("rl_atomic128(mem, {ad}, {k}, {v}, {o})"),
                    "rl_u128",
                    m,
                )
            } else {
                fit(
                    &marked(
                        format!("rl_atomic(mem, {ad}, {n}, {k}, (uint64_t){v}, {o})"),
                        "uint64_t",
                        m,
                    ),
                    w,
                )
            }
        }
        Op::CompareSwap {
            addr,
            expected,
            value,
            endian,
            order,
        } => {
            little(*endian)?;
            let n = bytes(w)?;
            let (ad, e, v, o) = (val(*addr), val(*expected), val(*value), ord(*order));
            let m = mark_always(marks, &ad, n);
            if n == 16 {
                marked(format!("rl_cas128(mem, {ad}, {e}, {v}, {o})"), "rl_u128", m)
            } else {
                fit(
                    &marked(
                        format!("rl_cas(mem, {ad}, {n}, (uint64_t){e}, (uint64_t){v}, {o})"),
                        "uint64_t",
                        m,
                    ),
                    w,
                )
            }
        }
    };
    Ok(Emitted::Value(e))
}

/// How far from the stack pointer a store may land and still count as on
/// the guest stack: further than any immediate offset reaches (65520 for a
/// 16-byte store). The runtime keeps pages within this distance of a guest
/// stack off marks (`RL_DIRTY_STACK_REACH` in `relift/abi_core.h`, which
/// must hold the same value).
pub const STACK_REACH: i64 = 1 << 16;

/// Whether `v` of `b` is the stack pointer at block entry plus a constant
/// within [`STACK_REACH`], through 64-bit adds and subtracts of constants
/// and the extensions and low extracts of 64-bit sums the frontend builds.
pub(crate) fn on_stack(fe: &dyn Frontend, b: &Block, v: Value) -> bool {
    let Some(sp) = fe.stack_pointer() else {
        return false;
    };
    let konst = |v: Value| match b.insts[v.index()].op {
        Op::Const(c) => Some(c.get() as u64 as i64),
        _ => None,
    };
    let (mut v, mut off) = (v, 0i64);
    for _ in 0..16 {
        let inst = &b.insts[v.index()];
        let bits = inst.width.map_or(0, Width::bits);
        if bits < 64 {
            return false;
        }
        match inst.op {
            Op::Get(r) => return r == sp && off.unsigned_abs() < STACK_REACH as u64,
            Op::Bin(BinOp::Add, x, y) => match (konst(x), konst(y)) {
                (_, Some(c)) => (v, off) = (x, off.wrapping_add(c)),
                (Some(c), _) => (v, off) = (y, off.wrapping_add(c)),
                _ => return false,
            },
            Op::Bin(BinOp::Sub, x, y) => match konst(y) {
                Some(c) => (v, off) = (x, off.wrapping_sub(c)),
                None => return false,
            },
            Op::Ext(_, x) | Op::Extract(x, 0) => v = x,
            _ => return false,
        }
    }
    false
}

/// The write mark of an `n`-byte plain guest store at `addr` (C expression
/// `ad`), or nothing when marks are off or the store is on the guest stack.
fn mark(
    fe: &dyn Frontend,
    b: &Block,
    marks: bool,
    addr: Value,
    ad: &str,
    n: u32,
) -> Option<String> {
    (marks && !on_stack(fe, b, addr)).then(|| format!("RL_E_MARK({ad}, {n})"))
}

/// The write mark of an `n`-byte exclusive, atomic or block write at `ad`:
/// always, when marks are on. They are rare, so the stack rule saves
/// nothing on them.
fn mark_always(marks: bool, ad: &str, n: u32) -> Option<String> {
    marks.then(|| format!("RL_E_MARK({ad}, {n})"))
}

/// `e`, a C expression of type `ty` with a store, followed by the store's
/// mark `m` when it has one.
fn marked(e: String, ty: &str, m: Option<String>) -> String {
    match m {
        Some(m) => format!("({{ {ty} m_ = {e}; {m}; m_; }})"),
        None => e,
    }
}

/// The flag test of an add with carry in 0, or of a subtract (an add of the
/// complement with carry in 1), that the Sail `AddWithCarry` builds: `a` the
/// 32- or 64-bit result extended to 128 bits and `s` the exact sum of the
/// operands extended the same way, compared for equality. Gives the
/// extension (zero: the carry, sign: the overflow), the operands, whether it
/// subtracts and the width, so the emitter tests the flag on the operands
/// with one host compare instead of in 128 bits.
fn carry_test(b: &Block, a: Value, s: Value) -> Option<(ExtKind, Value, Value, bool, u32)> {
    let op = |v: Value| &b.insts[v.index()].op;
    let width = |v: Value| b.insts[v.index()].width.map_or(0, Width::bits);
    let sum = |v: Value| -> Option<(ExtKind, Value, Value, u128)> {
        let Op::Bin(BinOp::Add, l, c) = *op(v) else {
            return None;
        };
        let Op::Const(c) = *op(c) else { return None };
        let Op::Bin(BinOp::Add, ex, ey) = *op(l) else {
            return None;
        };
        let (Op::Ext(k, x), Op::Ext(k2, y)) = (op(ex), op(ey)) else {
            return None;
        };
        (k == k2 && width(v) == 128).then_some((*k, *x, *y, c.get()))
    };
    let Op::Ext(k, r) = *op(a) else { return None };
    let Op::Extract(t, 0) = *op(r) else {
        return None;
    };
    let (ks, x, y, c) = sum(s)?;
    let (_, x2, y2, c2) = sum(t)?;
    let n = width(r);
    if k != ks
        || x != x2
        || y != y2
        || c != c2
        || width(x) != n
        || width(y) != n
        || !matches!(n, 32 | 64)
    {
        return None;
    }
    match (c, op(y)) {
        (0, _) => Some((k, x, y, false, n)),
        (1, Op::Un(UnOp::Not, z)) if width(*z) == n => Some((k, x, *z, true, n)),
        _ => None,
    }
}

/// The C operands of a lane operation: the vector form of the 128-bit
/// ones, the scalar of `Insert` and `Splat` as is.
fn lane_args(
    op: LaneOp,
    args: &[Value],
    vv: &dyn Fn(Value) -> String,
    val: &dyn Fn(Value) -> String,
) -> Vec<String> {
    args.iter()
        .enumerate()
        .map(|(i, &v)| {
            if op.operand_width(i) == Width::W128 {
                vv(v)
            } else {
                val(v)
            }
        })
        .collect()
}

/// The C of lane operation `op` on `args` ([`lane_args`]): a call of the
/// prelude's `rl_lane_KINDn` helper, a vector ([`VQ`]), or for `Extract`
/// a lane read of the lane's C type.
pub(crate) fn lane_op(op: LaneOp, args: &[String]) -> String {
    use LaneKind::*;
    let bits = op.lane.bits();
    let name = match op.kind {
        Add => "add",
        Sub => "sub",
        AddSatS => "add_sat_s",
        AddSatU => "add_sat_u",
        SubSatS => "sub_sat_s",
        SubSatU => "sub_sat_u",
        MulLo => "mul_lo",
        MulHiS => "mul_hi_s",
        MulHiU => "mul_hi_u",
        MulHiSU => "mul_hi_su",
        And => "and",
        Or => "or",
        Xor => "xor",
        AndNot => "and_not",
        Not => "not",
        MinS => "min_s",
        MinU => "min_u",
        MaxS => "max_s",
        MaxU => "max_u",
        Abs => "abs",
        Neg => "neg",
        Eq => "eq",
        Ne => "ne",
        Slt => "slt",
        Sle => "sle",
        Ult => "ult",
        Ule => "ule",
        ShlImm => "shli",
        LShrImm => "lshri",
        AShrImm => "ashri",
        Shl => "shl",
        LShr => "lshr",
        AShr => "ashr",
        Select => "select",
        WidenLoS => "widen_lo_s",
        WidenLoU => "widen_lo_u",
        WidenHiS => "widen_hi_s",
        WidenHiU => "widen_hi_u",
        NarrowTrunc => "narrow_trunc",
        NarrowSS => "narrow_ss",
        NarrowUU => "narrow_uu",
        NarrowSU => "narrow_su",
        MulWideLoSS => "mul_wide_lo_ss",
        MulWideLoUU => "mul_wide_lo_uu",
        MulWideLoSU => "mul_wide_lo_su",
        MulWideHiSS => "mul_wide_hi_ss",
        MulWideHiUU => "mul_wide_hi_uu",
        MulWideHiSU => "mul_wide_hi_su",
        Broadcast => "broadcast",
        Extract => return format!("rl_e_lane{bits}({}, {})", args[0], op.imm),
        Insert => {
            return format!(
                "rl_lane_insert{bits}({}, {}u, {})",
                args[0], op.imm, args[1]
            );
        }
        Splat => "splat",
    };
    let width = if op.kind.bitwise() {
        String::new()
    } else {
        bits.to_string()
    };
    let mut list = args.join(", ");
    if op.kind.has_imm() {
        list = format!("{list}, {}u", op.imm);
    }
    format!("rl_lane_{name}{width}({list})")
}

/// The C of byte permutation `p` of the vectors `a` and `b`: the prelude's
/// `RL_LANE_PERM1` on the one source the pattern reads (16 for a zero
/// byte), or `RL_LANE_PERM2` on both, whose first list picks each byte (-1
/// for a zero byte) and whose second keeps a picked byte (its index) or
/// puts a zero byte (16). Without `b`, indices 16 to 31 give 0.
pub(crate) fn permute(p: &Permute, a: &str, b: Option<&str>) -> String {
    let limit = if b.is_some() { 32 } else { 16 };
    let picks: Vec<Option<u8>> = p
        .pattern
        .iter()
        .map(|&x| (x < limit).then_some(x))
        .collect();
    let from_a = picks.iter().flatten().any(|&x| x < 16);
    let from_b = picks.iter().flatten().any(|&x| x >= 16);
    let list = |f: &dyn Fn(usize, Option<u8>) -> String| -> String {
        let items: Vec<String> = picks.iter().enumerate().map(|(i, &x)| f(i, x)).collect();
        items.join(", ")
    };
    match b {
        Some(b) if from_a && from_b => format!(
            "RL_LANE_PERM2({a}, {b}, ({}), ({}))",
            list(&|_, x| x.map_or("-1".into(), |x| x.to_string())),
            list(&|i, x| if x.is_some() {
                i.to_string()
            } else {
                "16".into()
            })
        ),
        Some(b) if from_b => format!(
            "RL_LANE_PERM1({b}, ({}))",
            list(&|_, x| x.map_or("16".into(), |x| (x - 16).to_string()))
        ),
        _ => format!(
            "RL_LANE_PERM1({a}, ({}))",
            list(&|_, x| x.map_or("16".into(), |x| x.to_string()))
        ),
    }
}

/// Bits `lo..lo + w` of the vector `x` (`w` at most 64) as a lane read of
/// the narrowest lane view that holds them, or `None` when they cross a
/// 64-bit lane.
fn lane(x: &str, lo: u8, w: Width) -> Option<String> {
    let (lo, n) = (u32::from(lo), w.bits());
    for bits in [8, 16, 32, 64] {
        if lo % bits == 0 && n <= bits {
            return Some(fit(&format!("rl_e_lane{bits}({x}, {})", lo / bits), w));
        }
    }
    (lo % 64 + n <= 64).then(|| {
        fit(
            &format!("(rl_e_lane64({x}, {}) >> {})", lo / 64, lo % 64),
            w,
        )
    })
}

fn atomic_name(op: AtomicOp) -> &'static str {
    match op {
        AtomicOp::Add => "RL_AT_ADD",
        AtomicOp::Clear => "RL_AT_CLR",
        AtomicOp::Xor => "RL_AT_EOR",
        AtomicOp::Or => "RL_AT_SET",
        AtomicOp::SMax => "RL_AT_SMAX",
        AtomicOp::SMin => "RL_AT_SMIN",
        AtomicOp::UMax => "RL_AT_UMAX",
        AtomicOp::UMin => "RL_AT_UMIN",
        AtomicOp::Swap => "RL_AT_SWP",
    }
}

fn bytes(w: Width) -> Result<u32, String> {
    match w.bytes() {
        Some(n @ (1 | 2 | 4 | 8 | 16)) => Ok(n),
        _ => Err(format!("a {}-bit memory access", w.bits())),
    }
}

fn little(e: Endian) -> Result<(), String> {
    match e {
        Endian::Little => Ok(()),
        Endian::Big => Err("a big-endian 128-bit exclusive access".into()),
    }
}

fn swap(e: &str, w: Width, endian: Endian) -> Result<String, String> {
    Ok(match (endian, w.bits()) {
        (Endian::Little, _) | (Endian::Big, 8) => e.to_string(),
        (Endian::Big, 16) => format!("__builtin_bswap16({e})"),
        (Endian::Big, 32) => format!("__builtin_bswap32({e})"),
        (Endian::Big, 64) => format!("__builtin_bswap64({e})"),
        (Endian::Big, _) => format!("rl_e_bswap128({e})"),
    })
}

fn ord(o: Order) -> &'static str {
    match o {
        Order::Plain => "RL_ORD_PLAIN",
        _ => "RL_ORD_SC",
    }
}
