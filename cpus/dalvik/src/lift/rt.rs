//! What the generated templates call: the method's code units, the frame
//! registers and the result register, the decoded operands, the exit, and
//! the IR operations of the cut line. The hand-written side of the cut line
//! (`cpus/dalvik/gen/src/cut.rs`); it holds no instruction semantics.

use std::cell::Cell;

use relift_ir::{Builder, Flow, FpOp, FpRound, Next, Reg, Value, Width};

use crate::decode::Operand;

/// The kind of a branch: every branch of the bytecode is a jump within the
/// method (a return is [`St::ret`]).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    /// A jump within the method.
    Jump,
}

/// A floating-point conversion.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Conv {
    /// Float to signed integer, toward zero, saturating, NaN to 0.
    ToInt,
    /// Signed integer to float, to nearest even.
    FromInt,
    /// Float to the other float format, to nearest even.
    Float,
}

/// The trap code of integer division or remainder by zero: the runtime
/// throws `ArithmeticException` at the instruction.
pub const TRAP_DIV_ZERO: u32 = 1;

/// The trap code of `throw`: the runtime unwinds to the handler of the
/// exception it holds.
pub const TRAP_THROW: u32 = 2;

/// A switch the decode found: whether sparse, the payload offset in code
/// units from the switch, the entry count and the register tested.
#[derive(Clone, Copy, Debug)]
pub struct Cases {
    /// A sparse-switch.
    pub sparse: bool,
    /// The payload's offset from the switch.
    pub off: i64,
    /// The number of entries.
    pub size: u16,
    /// The register tested.
    pub reg: u16,
}

/// The state of one instruction while its template runs.
pub struct St<'a> {
    code: &'a [u16],
    at: usize,
    pc: u64,
    frame: Option<(u16, Reg)>,
    read: Cell<u32>,
    bad: Cell<Option<&'static str>>,
    units: Option<u32>,
    cur: Vec<Option<Value>>,
    exits: Vec<(Option<Value>, i64)>,
    ret: bool,
    unwind: bool,
    payload: bool,
    cases: Option<Cases>,
    case: Option<(usize, u16)>,
    /// The instruction's name, as dexdump prints it.
    pub name: Option<&'static str>,
    /// The instruction's operands, in dexdump's order.
    pub ops: Vec<Operand>,
}

/// How an instruction left off.
pub struct Finished {
    /// Where execution goes.
    pub next: Next,
    /// The transfer kind.
    pub flow: Flow,
    /// The instruction length in code units.
    pub len: u32,
}

impl<'a> St<'a> {
    /// The state of the instruction at code unit `at` of `code`, whose
    /// address is `pc`. With `frame` (the register count and the slot of the
    /// result register) it lifts; without, it only decodes.
    pub fn new(code: &'a [u16], at: usize, pc: u64, frame: Option<(u16, Reg)>) -> St<'a> {
        St {
            code,
            at,
            pc,
            frame,
            read: Cell::new(1),
            bad: Cell::new(None),
            units: None,
            cur: Vec::new(),
            exits: Vec::new(),
            ret: false,
            unwind: false,
            payload: false,
            cases: None,
            case: None,
            name: None,
            ops: Vec::new(),
        }
    }

    fn unit(&self, i: i64) -> u128 {
        match usize::try_from(i).ok().and_then(|i| self.code.get(i)) {
            Some(w) => u128::from(*w),
            None => {
                self.bad.set(Some("a code unit past the end of the code"));
                0
            }
        }
    }

    /// Code unit `i` of the instruction.
    pub fn word(&self, i: usize) -> u128 {
        self.read.set(self.read.get().max(i as u32 + 1));
        self.unit((self.at + i) as i64)
    }

    /// Code unit `i` after the signed 32-bit offset `off` from the
    /// instruction.
    pub fn code_at(&self, off: u128, i: i128) -> u128 {
        self.unit(self.at as i64 + sint(off, 32) as i64 + i as i64)
    }

    /// Code unit `i` of the payload of the switch whose case runs.
    pub fn case_word(&self, i: i128) -> u128 {
        match self.case {
            Some((start, _)) => self.unit(start as i64 + i as i64),
            None => {
                self.bad.set(Some("a switch case outside a switch"));
                0
            }
        }
    }

    /// The register the switch whose case runs tests.
    pub fn case_reg(&self) -> u128 {
        self.case.map_or(0, |(_, r)| u128::from(r))
    }

    /// The switch the instruction is, if any.
    pub fn switch(&self) -> Option<Cases> {
        self.cases
    }

    /// Sets the switch whose case runs next.
    pub fn enter_case(&mut self, c: Cases) {
        let start = self.at as i64 + c.off;
        match usize::try_from(start) {
            Ok(s) => self.case = Some((s, c.reg)),
            Err(_) => self.bad.set(Some("a switch payload before the code")),
        }
    }

    fn reg(&self, r: u128) -> Option<Reg> {
        let (n, _) = self.frame?;
        if r < u128::from(n) {
            Some(Reg(r as u16))
        } else {
            self.bad.set(Some("a register outside the method's frame"));
            None
        }
    }

    fn get(&mut self, b: &mut Builder, r: Reg) -> Value {
        if let Some(Some(v)) = self.cur.get(r.index()) {
            return *v;
        }
        b.get(r)
    }

    fn put(&mut self, b: &mut Builder, r: Reg, v: Value, g: Option<Value>) {
        let v = match g {
            None => v,
            Some(g) => {
                let old = self.get(b, r);
                b.select(g, v, old)
            }
        };
        b.set(r, v);
        if self.cur.len() <= r.index() {
            self.cur.resize(r.index() + 1, None);
        }
        self.cur[r.index()] = Some(v);
    }

    /// Frame register `r`.
    pub fn vget(&mut self, b: &mut Builder, r: u128) -> Value {
        match self.reg(r) {
            Some(r) => self.get(b, r),
            None => b.konst(Width::W32, 0),
        }
    }

    /// Writes `v` to frame register `r`, under `g` when given.
    pub fn vset(&mut self, b: &mut Builder, r: u128, v: Value, g: Option<Value>) {
        if let Some(r) = self.reg(r) {
            self.put(b, r, v, g);
        }
    }

    /// The result register.
    pub fn res(&mut self, b: &mut Builder) -> Value {
        match self.frame {
            Some((_, r)) => self.get(b, r),
            None => b.konst(Width::W64, 0),
        }
    }

    /// Writes the result register.
    pub fn set_res(&mut self, b: &mut Builder, v: Value, g: Option<Value>) {
        if let Some((_, r)) = self.frame {
            self.put(b, r, v, g);
        }
    }

    /// The instruction's name.
    pub fn name(&mut self, s: &'static str) {
        self.name = Some(s);
    }

    /// A register operand.
    pub fn op_reg(&mut self, r: u128) {
        self.ops.push(Operand::Reg(r as u16));
    }

    /// A literal operand, 64 bits.
    pub fn op_lit(&mut self, x: u128) {
        self.ops.push(Operand::Lit(x as u64 as i64));
    }

    /// A branch or payload offset, 32 bits.
    pub fn op_target(&mut self, x: u128) {
        self.ops.push(Operand::Target(sint(x, 32) as i32));
    }

    /// A constant-pool index of `kind` (the model's `IndexKind` without
    /// its prefix).
    pub fn op_index(&mut self, kind: &'static str, x: u128) {
        self.ops.push(Operand::Index(kind, x as u32));
    }

    /// A register range.
    pub fn op_range(&mut self, first: u128, n: u128) {
        self.ops.push(Operand::Range(first as u16, n as u16));
    }

    /// The length of a payload in code units.
    pub fn units(&mut self, n: u128) {
        self.units = Some(n as u32);
    }

    /// The instruction is payload data.
    pub fn not_code(&mut self) {
        self.payload = true;
    }

    /// Whether the instruction is payload data.
    pub fn is_payload(&self) -> bool {
        self.payload
    }

    /// A branch to the 32-bit offset `off` in code units, taken when `g` is
    /// 1 (always without `g`).
    pub fn branch(&mut self, _b: &mut Builder, off: u128, _k: Kind, g: Option<Value>) {
        self.exits.push((g, sint(off, 32) as i64));
    }

    /// A switch over payload `off` with `n` entries on register `r`.
    pub fn cases(&mut self, sparse: bool, off: u128, n: u128, r: u128, g: Option<Value>) {
        if g.is_some() {
            self.bad.set(Some("a switch under a run-time condition"));
        }
        self.cases = Some(Cases {
            sparse,
            off: sint(off, 32) as i64,
            size: n as u16,
            reg: r as u16,
        });
    }

    /// The method returns.
    pub fn ret(&mut self, _b: &mut Builder, g: Option<Value>) {
        if g.is_some() {
            self.bad.set(Some("a return under a run-time condition"));
        }
        self.ret = true;
    }

    /// The instruction throws.
    pub fn unwind(&mut self, _b: &mut Builder, g: Option<Value>) {
        if g.is_some() {
            self.bad.set(Some("a throw under a run-time condition"));
        }
        self.unwind = true;
    }

    /// Division by zero when `g` is 1 (always without `g`): the block leaves
    /// for the runtime, which throws `ArithmeticException`.
    pub fn div_zero(&mut self, b: &mut Builder, g: Option<Value>) {
        if self.frame.is_none() {
            return;
        }
        let c = match g {
            Some(c) => c,
            None => b.konst(Width::W1, 1),
        };
        b.guard(c, TRAP_DIV_ZERO);
    }

    /// An IEEE operation giving `w` bits.
    pub fn fp(&mut self, b: &mut Builder, op: FpOp, args: &[Value], w: u32) -> Value {
        b.fp(op, args, Width::new(w))
    }

    /// A conversion of `x` to `w` bits.
    pub fn convert(&mut self, b: &mut Builder, k: Conv, x: Value, w: u32) -> Value {
        let op = match k {
            Conv::ToInt => FpOp::ToSInt(FpRound::Zero),
            Conv::FromInt => FpOp::FromSInt,
            Conv::Float => FpOp::Convert,
        };
        b.fp(op, &[x], Width::new(w))
    }

    /// A runtime primitive that gives `w` bits.
    pub fn call(&mut self, b: &mut Builder, name: &'static str, args: &[Value], w: u32) -> Value {
        if self.frame.is_none() {
            return b.konst(Width::new(w), 0);
        }
        b.intrinsic(name, args, Some(Width::new(w)))
    }

    /// A runtime primitive of the object model with the decoded operands.
    pub fn prim(&mut self, b: &mut Builder, name: &'static str, args: &[u128], g: Option<Value>) {
        if self.frame.is_none() {
            return;
        }
        if g.is_some() {
            self.bad
                .set(Some("a runtime primitive under a run-time condition"));
        }
        let args: Vec<Value> = args.iter().map(|a| b.konst(Width::W32, *a)).collect();
        b.intrinsic(name, &args, None);
    }

    /// The instruction length in code units.
    pub fn len(&self) -> u32 {
        self.units.unwrap_or(self.read.get())
    }

    /// Why the template could not be expressed, if it could not.
    pub fn bad(&self) -> Option<&'static str> {
        self.bad.get()
    }

    /// The exit.
    ///
    /// # Errors
    ///
    /// The template did something `St` cannot express.
    pub fn finish(self, b: &mut Builder) -> Result<Finished, &'static str> {
        if let Some(e) = self.bad.get() {
            return Err(e);
        }
        let len = self.len();
        let to = |off: i64| self.pc.wrapping_add((off as u64).wrapping_mul(2));
        let after = to(i64::from(len));
        let (next, flow) = if self.ret {
            (Next::Const(0), Flow::Return)
        } else if self.unwind {
            (Next::Const(self.pc), Flow::Trap(TRAP_THROW))
        } else {
            let next = match self.exits.as_slice() {
                [] => Next::Const(after),
                [(None, off)] => Next::Const(to(*off)),
                [(Some(c), off)] => Next::Select {
                    cond: *c,
                    taken: to(*off),
                    not_taken: after,
                },
                many => {
                    if many.iter().any(|(g, _)| g.is_none()) {
                        return Err("an unconditional branch among switch cases");
                    }
                    let mut v = b.konst(Width::W64, u128::from(after));
                    for (g, off) in many.iter().rev() {
                        let t = b.konst(Width::W64, u128::from(to(*off)));
                        v = b.select(g.unwrap_or(v), t, v);
                    }
                    Next::Dynamic(v)
                }
            };
            (next, Flow::Jump)
        };
        Ok(Finished { next, flow, len })
    }
}

/// Why a template refused its instruction. The model defines every
/// encoding a template exists for, so no template refuses; an undefined
/// opcode has no template at all.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum LiftError {}

/// The two's complement value of the low `w` bits of `x`.
pub fn sint(x: u128, w: u32) -> i128 {
    if w == 0 || w >= 128 {
        return x as i128;
    }
    let s = 128 - w;
    ((x << s) as i128) >> s
}

/// The low `w` bits of `x` sign-extended to `n` bits.
pub fn sext(x: u128, w: u32, n: u32) -> u128 {
    (sint(x, w) as u128) & mask(n)
}

/// The all-ones value of `w` bits.
pub fn mask(w: u32) -> u128 {
    if w >= 128 {
        u128::MAX
    } else {
        (1u128 << w) - 1
    }
}

/// Truncating division; 0 for division by zero.
pub fn tdiv(a: i128, b: i128) -> i128 {
    if b == 0 { 0 } else { a.wrapping_div(b) }
}
