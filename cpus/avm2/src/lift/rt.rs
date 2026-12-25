//! What the generated templates call: the instruction's bytes, the
//! module's constant pools, the decoded name, operands and length, the
//! slots of the register window, the domain memory, the exits and the IR
//! operations of the cut line. The hand-written side of the cut line
//! (`cpus/avm2/gen/src/cut.rs`); it holds no instruction semantics.

use std::cell::Cell;

use relift_ir::{Builder, Endian, Flow, FpOp, Next, Order, Reg, Value, Width};
use swf::avm2::types::ConstantPool;

use crate::decode::Operand;

/// The trap code of an instruction's slow path: its operands are not of
/// the tags the model computes on, and the runtime primitive
/// [`Lifted::slow`](super::Lifted::slow) names runs the whole instruction.
pub const TRAP_SLOW: u32 = 1;

/// The trap code of a domain-memory access out of bounds: the runtime
/// throws RangeError 1506 at the instruction.
pub const TRAP_RANGE: u32 = 2;

/// What a lift sees of the method: its constant pool, the size of its
/// register window and the first free slot before the instruction.
#[derive(Clone, Copy)]
pub struct Frame<'a> {
    /// The module's constant pool.
    pub pool: &'a ConstantPool,
    /// The slots of the window: locals, then the operand stack, then the
    /// scope stack.
    pub slots: u32,
    /// The first free slot: `num_locals` plus the stack height before the
    /// instruction.
    pub sp: u32,
}

/// The state of one instruction while its templates run.
pub struct St<'a> {
    code: &'a [u8],
    at: usize,
    case_base: i128,
    frame: Option<Frame<'a>>,
    bad: Cell<Option<&'static str>>,
    cur: Vec<Option<Value>>,
    exits: Vec<(Option<Value>, i64)>,
    ret: bool,
    /// The instruction's name.
    pub name: Option<&'static str>,
    /// The instruction's operands, in the order of the encoding.
    pub ops: Vec<Operand>,
    /// The length in bytes the decode reported.
    pub len: Option<i128>,
    /// A lookupswitch's case count and the position of its case table.
    pub cases: Option<(u128, i128)>,
    /// The instruction's semantics are not in the model yet.
    pub not_yet: bool,
    /// The runtime primitive of the slow path and its operand slots.
    pub slow: Option<(&'static str, Vec<u32>)>,
}

impl<'a> St<'a> {
    /// The state of the instruction at byte `at` of `code`. With `frame`
    /// it lifts; without, it only decodes.
    pub fn new(code: &'a [u8], at: usize, frame: Option<Frame<'a>>) -> St<'a> {
        St {
            code,
            at,
            case_base: 0,
            frame,
            bad: Cell::new(None),
            cur: Vec::new(),
            exits: Vec::new(),
            ret: false,
            name: None,
            ops: Vec::new(),
            len: None,
            cases: None,
            not_yet: false,
            slow: None,
        }
    }

    /// Byte `i` of the instruction; zero past the end of the code.
    pub fn byte(&self, i: i128) -> u128 {
        usize::try_from(i)
            .ok()
            .and_then(|i| self.at.checked_add(i))
            .and_then(|p| self.code.get(p))
            .map_or(0, |b| u128::from(*b))
    }

    /// Where the case table of the lookupswitch whose case runs starts.
    pub fn case_base(&self) -> i128 {
        self.case_base
    }

    /// Runs the case templates from here on.
    pub fn enter_cases(&mut self, base: i128) {
        self.case_base = base;
    }

    /// The first free slot before the instruction; 0 when only decoding.
    pub fn sp(&self) -> i128 {
        self.frame.map_or(0, |f| i128::from(f.sp))
    }

    fn pool<T: Copy>(&self, i: u128, pick: fn(&ConstantPool) -> &[T], zero: T) -> T {
        let Some(f) = self.frame else {
            return zero;
        };
        if i == 0 {
            return zero;
        }
        match usize::try_from(i - 1)
            .ok()
            .and_then(|i| pick(f.pool).get(i))
        {
            Some(v) => *v,
            None => {
                self.bad.set(Some("a constant-pool index past the pool"));
                zero
            }
        }
    }

    /// Entry `i` of the int pool, 32 bits.
    pub fn pool_int(&self, i: u128) -> u128 {
        u128::from(self.pool(i, |p| &p.ints, 0) as u32)
    }

    /// Entry `i` of the uint pool.
    pub fn pool_uint(&self, i: u128) -> u128 {
        u128::from(self.pool(i, |p| &p.uints, 0))
    }

    /// The bits of entry `i` of the double pool; NaN for index 0.
    pub fn pool_double(&self, i: u128) -> u128 {
        u128::from(self.pool(i, |p| &p.doubles, f64::NAN).to_bits())
    }

    fn slot(&self, n: i128) -> Option<u32> {
        let f = self.frame?;
        match u32::try_from(n) {
            Ok(n) if n < f.slots => Some(n),
            _ => {
                self.bad.set(Some("a slot outside the register window"));
                None
            }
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

    /// The tag of slot `n`.
    pub fn slot_tag(&mut self, b: &mut Builder, n: i128) -> Value {
        match self.slot(n) {
            Some(n) => self.get(b, super::regs::tag(n)),
            None => b.konst(Width::W8, 0),
        }
    }

    /// The payload of slot `n`.
    pub fn slot_payload(&mut self, b: &mut Builder, n: i128) -> Value {
        match self.slot(n) {
            Some(n) => self.get(b, super::regs::payload(n)),
            None => b.konst(Width::W64, 0),
        }
    }

    /// Writes the tag of slot `n`, under `g` when given.
    pub fn set_tag(&mut self, b: &mut Builder, n: i128, v: Value, g: Option<Value>) {
        if let Some(n) = self.slot(n) {
            self.put(b, super::regs::tag(n), v, g);
        }
    }

    /// Writes the payload of slot `n`, under `g` when given.
    pub fn set_payload(&mut self, b: &mut Builder, n: i128, v: Value, g: Option<Value>) {
        if let Some(n) = self.slot(n) {
            self.put(b, super::regs::payload(n), v, g);
        }
    }

    /// The length of the domain memory.
    pub fn domain_len(&mut self, b: &mut Builder) -> Value {
        match self.frame {
            Some(f) => self.get(b, super::regs::domain_len(f.slots)),
            None => b.konst(Width::W32, 0),
        }
    }

    fn domain_addr(&mut self, b: &mut Builder, addr: Value) -> Option<Value> {
        let f = self.frame?;
        let base = self.get(b, super::regs::domain_base(f.slots));
        let off = b.zext(addr, Width::W64);
        Some(b.add(base, off))
    }

    /// The `n`-bit little-endian load at byte `addr` of the domain memory.
    pub fn domain_load(&mut self, b: &mut Builder, addr: Value, n: i128) -> Value {
        let w = Width::new(n as u32);
        match self.domain_addr(b, addr) {
            Some(a) => b.load(a, w, Endian::Little, Order::Plain),
            None => b.konst(w, 0),
        }
    }

    /// The little-endian store of `v` at byte `addr` of the domain memory.
    pub fn domain_store(&mut self, b: &mut Builder, addr: Value, v: Value, g: Option<Value>) {
        if g.is_some() {
            self.bad.set(Some("a store under a run-time condition"));
        }
        if let Some(a) = self.domain_addr(b, addr) {
            b.store(a, v, Endian::Little, Order::Plain);
        }
    }

    /// Records the name.
    pub fn name(&mut self, s: &'static str) {
        self.name = Some(s);
    }

    /// Records an operand of kind `kind`.
    pub fn arg(&mut self, kind: &'static str, x: u128) {
        self.ops.push(Operand::Arg(kind, x as u32));
    }

    /// Records a branch offset.
    pub fn offset(&mut self, x: u128) {
        self.ops.push(Operand::Offset(x as u32 as i32));
    }

    /// Records the length.
    pub fn length(&mut self, n: i128) {
        self.len = Some(n);
    }

    /// Records a lookupswitch's case count and case table position.
    pub fn cases(&mut self, count: u128, base: i128) {
        self.cases = Some((count, base));
    }

    /// A branch to the 32-bit byte offset `off` from the start of the
    /// instruction, taken when `g` is 1 (always without `g`).
    pub fn branch(&mut self, _b: &mut Builder, off: u128, g: Option<Value>) {
        self.exits.push((g, sint(off, 32) as i64));
    }

    /// The method returns slot 0.
    pub fn ret(&mut self, _b: &mut Builder, g: Option<Value>) {
        if g.is_some() {
            self.bad.set(Some("a return under a run-time condition"));
        }
        self.ret = true;
    }

    /// A domain-memory access out of bounds when `g` is 1.
    pub fn range_error(&mut self, b: &mut Builder, g: Option<Value>) {
        if self.frame.is_none() {
            return;
        }
        let c = match g {
            Some(c) => c,
            None => b.konst(Width::W1, 1),
        };
        b.guard(c, TRAP_RANGE);
    }

    /// The instruction's semantics are not in the model yet.
    pub fn not_yet(&mut self) {
        self.not_yet = true;
    }

    /// An IEEE operation giving `w` bits.
    pub fn fp(&mut self, b: &mut Builder, op: FpOp, args: &[Value], w: u32) -> Value {
        b.fp(op, args, Width::new(w))
    }

    /// A runtime function that gives `w` bits.
    pub fn call(&mut self, b: &mut Builder, name: &'static str, args: &[Value], w: u32) -> Value {
        if self.frame.is_none() {
            return b.konst(Width::new(w), 0);
        }
        b.intrinsic(name, args, Some(Width::new(w)))
    }

    /// The runtime primitive `name` on the slots `args`: a guard leaving for
    /// it when `g` is 1, or a call when it always runs.
    pub fn prim(&mut self, b: &mut Builder, name: &'static str, args: &[u128], g: Option<Value>) {
        if self.frame.is_none() {
            return;
        }
        let slots: Vec<u32> = args.iter().map(|a| *a as u32).collect();
        match g {
            Some(c) => {
                if self.slow.as_ref().is_some_and(|(n, _)| *n != name) {
                    self.bad.set(Some("two slow paths in one instruction"));
                }
                self.slow = Some((name, slots));
                b.guard(c, TRAP_SLOW);
            }
            None => {
                let args: Vec<Value> = slots
                    .iter()
                    .map(|a| b.konst(Width::W32, u128::from(*a)))
                    .collect();
                b.intrinsic(name, &args, None);
            }
        }
    }

    /// The exit of the instruction at address `pc`, `len` bytes long.
    ///
    /// # Errors
    ///
    /// The template did something `St` cannot express.
    pub fn finish(&self, b: &mut Builder, pc: u64, len: u32) -> Result<(Next, Flow), &'static str> {
        if let Some(e) = self.bad.get() {
            return Err(e);
        }
        if self.ret {
            return Ok((Next::Const(0), Flow::Return));
        }
        let to = |off: i64| pc.wrapping_add(off as u64);
        let after = to(i64::from(len));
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
        Ok((next, Flow::Jump))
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

/// `x << n` within `w` bits; a negative count shifts by zero.
pub fn shl(x: u128, n: i128, w: u32) -> u128 {
    x.checked_shl(n.clamp(0, 255) as u32).unwrap_or(0) & mask(w)
}

/// The all-ones value of `w` bits.
pub fn mask(w: u32) -> u128 {
    if w >= 128 {
        u128::MAX
    } else {
        (1u128 << w) - 1
    }
}
