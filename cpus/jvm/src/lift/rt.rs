//! What the generated templates call: the method's code bytes, the local
//! slots, the operand stack at its lift-time depth, the result register,
//! the decoded operands, the exit, the IR operations of the cut line, and
//! the object operations, which ask the [`Resolver`] at build time and emit
//! the resolved form. The hand-written side of the cut line
//! (`cpus/jvm/gen/src/cut.rs`); it holds no instruction semantics.
//!
//! Every runtime call an object operation emits is in [`PRIMS`], the one
//! table of call shapes; `cpus/jvm/README.md` lists the same.

use std::cell::Cell;

use relift_ir::{Builder, CmpOp, Endian, FpOp, FpRound, Order, Reg, Value, Width};

use crate::decode::Operand;
use crate::pool::{Arr, Const, InitAt, Invoke, Link, Pool, Resolver, Target, Type};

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

/// The trap code of a throw: the runtime unwinds to the handler of the
/// exception it holds (`athrow`, and a reference that does not link).
pub const TRAP_THROW: u32 = 2;

/// The trap code of a field access through a null reference: the runtime
/// throws `NullPointerException` (`rl_j_throw_npe`) at the instruction.
pub const TRAP_NULL: u32 = 3;

/// The bit that marks the address of a call's continuation: the block that
/// pushes the callee's result and goes on after the invoke at the address
/// without it.
pub const CONT: u64 = 1 << 62;

/// The linkage-error kinds of `rl_j_throw_linkage`, as `enum rl_j_linkage`
/// of `jobj.h` numbers them.
pub mod linkage {
    /// `RL_J_NO_CLASS`.
    pub const NO_CLASS: u32 = 1;
    /// `RL_J_NO_FIELD`.
    pub const NO_FIELD: u32 = 2;
    /// `RL_J_NO_METHOD`.
    pub const NO_METHOD: u32 = 3;
    /// `RL_J_ABSTRACT_METHOD`.
    pub const ABSTRACT_METHOD: u32 = 4;
    /// `RL_J_INCOMPATIBLE_CLASS_CHANGE`.
    pub const INCOMPATIBLE_CLASS_CHANGE: u32 = 5;
    /// `RL_J_ILLEGAL_ACCESS`.
    pub const ILLEGAL_ACCESS: u32 = 6;
    /// `RL_J_INSTANTIATION`.
    pub const INSTANTIATION: u32 = 7;
}

/// The bit that marks the pending-exception path of the instruction at
/// the address without it: after a call that left an exception pending in
/// `e->exc` the block leaves for it, and the frontend lifts it as a throw.
pub const PENDING: u64 = 1 << 61;

/// One runtime call the lifter emits, in the shape `jobj.h` declares.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Prim {
    /// The C function.
    pub name: &'static str,
    /// Whether it takes `rl_j_env *e` first.
    pub env: bool,
    /// Its arguments after `e`, as `jobj.h` names them.
    pub args: &'static str,
    /// The IR arguments that are class ids, which C reads as
    /// `const rl_j_class *` from the program's class table.
    pub classes: &'static [usize],
    /// The IR argument that is a linkage-name id, which C reads as the
    /// `"pkg/Cls.name:desc"` string of the program's name table.
    pub name_arg: Option<usize>,
    /// Whether it can leave an exception pending in `e->exc`.
    pub throws: bool,
    /// The result: `-` for none, else its width in bits.
    pub result: &'static str,
    /// The instructions that call it.
    pub from: &'static str,
}

const fn row(
    name: &'static str,
    env: bool,
    args: &'static str,
    classes: &'static [usize],
    throws: bool,
    result: &'static str,
    from: &'static str,
) -> Prim {
    Prim {
        name,
        env,
        args,
        classes,
        name_arg: None,
        throws,
        result,
        from,
    }
}

/// Every runtime call the lifter emits, with the names and argument
/// orders of `runtime/cpus/jobj/include/relift/jobj.h`: the one place that
/// changes with them.
pub const PRIMS: &[Prim] = &[
    row("rl_j_new", true, "cls", &[0], true, "32", "new"),
    row(
        "rl_j_class_init",
        true,
        "cls, behind the inline rl_j_class_ready(cls)",
        &[0],
        true,
        "-",
        "new, getstatic, putstatic, invokestatic when the resolver says initialization may not have happened",
    ),
    row(
        "rl_j_checkcast",
        true,
        "r, cls",
        &[1],
        true,
        "-",
        "checkcast",
    ),
    row(
        "rl_j_instanceof",
        false,
        "r, cls",
        &[1],
        false,
        "32",
        "instanceof",
    ),
    row(
        "rl_j_array_new",
        true,
        "cls, length",
        &[0],
        true,
        "32",
        "newarray, anewarray",
    ),
    row(
        "rl_j_array_new_multi",
        true,
        "cls, dims, lengths (C: an int32_t array)",
        &[0],
        true,
        "32",
        "multianewarray",
    ),
    row(
        "rl_j_array_length",
        true,
        "a",
        &[],
        true,
        "32",
        "arraylength",
    ),
    row(
        "rl_j_element",
        true,
        "a, i, size",
        &[],
        true,
        "64: the element's address, then a plain load or store",
        "every array load and store but aastore",
    ),
    row(
        "rl_j_astore_ref",
        true,
        "a, i, v",
        &[],
        true,
        "-",
        "aastore (with the ArrayStoreException check)",
    ),
    row("rl_j_throw", true, "r", &[], true, "-", "athrow"),
    row(
        "rl_j_monitor_enter",
        true,
        "r",
        &[],
        true,
        "-",
        "monitorenter",
    ),
    row(
        "rl_j_monitor_exit",
        true,
        "r",
        &[],
        true,
        "-",
        "monitorexit",
    ),
    row(
        "rl_j_string",
        true,
        "id",
        &[],
        true,
        "32",
        "ldc, ldc_w of a String",
    ),
    row(
        "rl_j_class_object",
        true,
        "cls",
        &[0],
        true,
        "32",
        "ldc, ldc_w of a Class",
    ),
    row(
        "rl_j_vcall_target",
        true,
        "r, slot",
        &[],
        true,
        "64",
        "invokevirtual of a virtual method",
    ),
    row(
        "rl_j_icall_target",
        true,
        "r, iface, slot",
        &[1],
        true,
        "64",
        "invokeinterface",
    ),
    Prim {
        name: "rl_j_throw_linkage",
        env: true,
        args: "kind, name",
        classes: &[],
        name_arg: Some(1),
        throws: true,
        result: "-",
        from: "any reference the resolver cannot resolve",
    },
    row(
        "rl_j_pending",
        false,
        "none: the inline read e->exc != 0",
        &[],
        false,
        "1",
        "after every call that can throw",
    ),
    row(
        "rl_j_throw_arith",
        true,
        "",
        &[],
        true,
        "- (trap TRAP_DIV_ZERO)",
        "idiv, irem, ldiv, lrem by zero",
    ),
    row(
        "rl_j_throw_npe",
        true,
        "",
        &[],
        true,
        "- (trap TRAP_NULL)",
        "getfield, putfield of null",
    ),
    row(
        "rl_j_frem",
        false,
        "x, y",
        &[],
        false,
        "32",
        "frem (java.sail)",
    ),
    row(
        "rl_j_drem",
        false,
        "x, y",
        &[],
        false,
        "64",
        "drem (java.sail)",
    ),
];

/// The row of `name` in [`PRIMS`].
pub fn prim_of(name: &str) -> Option<&'static Prim> {
    PRIMS.iter().find(|p| p.name == name)
}

/// The name of the runtime call `name` in [`PRIMS`].
fn prim(name: &'static str) -> &'static str {
    debug_assert!(prim_of(name).is_some(), "{name} is not in PRIMS");
    name
}

/// The width in bytes of an element of an array type.
fn elem_bytes(k: Arr) -> u32 {
    match k {
        Arr::Byte => 1,
        Arr::Char | Arr::Short => 2,
        Arr::Long | Arr::Double => 8,
        _ => 4,
    }
}

/// The frame a method's instructions lift over.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Frame {
    /// `max_locals`.
    pub locals: u16,
    /// `max_stack`.
    pub stack: u16,
}

/// A switch the decode found.
#[derive(Clone, Copy, Debug)]
pub struct Cases {
    /// A lookupswitch.
    pub lookup: bool,
    /// The number of entries.
    pub n: i128,
    /// The default offset.
    pub def: i64,
}

/// A call an invoke makes.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Call {
    /// The first operand slot of the arguments (the receiver first): the
    /// operand depth after the invoke popped them.
    pub args_at: u16,
    /// The argument slots, the receiver included.
    pub args: u16,
    /// The result slots the continuation pushes from `res`.
    pub ret: u16,
}

enum Exit {
    Fall,
    Ret,
    Unwind,
    Call(relift_ir::Next, Call),
}

/// The state of one instruction while its template runs.
pub struct St<'a> {
    code: &'a [u8],
    at: usize,
    pc: u64,
    frame: Option<Frame>,
    pool: Option<&'a dyn Pool>,
    res: Option<&'a dyn Resolver>,
    depth: i32,
    low: i32,
    unknown: bool,
    read: Cell<u32>,
    bad: Cell<Option<&'static str>>,
    len: Option<u32>,
    cur: Vec<Option<Value>>,
    exits: Vec<(Option<Value>, i64)>,
    exit: Exit,
    refused: bool,
    throws: bool,
    cases: Option<Cases>,
    key: Option<Value>,
    /// The instruction's name, as javap prints it.
    pub name: Option<&'static str>,
    /// The instruction's operands, in javap's order.
    pub ops: Vec<Operand>,
}

/// How an instruction left off.
pub struct Finished {
    /// Where execution goes.
    pub next: relift_ir::Next,
    /// The transfer kind.
    pub flow: relift_ir::Flow,
    /// The instruction length in bytes.
    pub len: u32,
    /// The call it makes, if any.
    pub call: Option<Call>,
}

impl<'a> St<'a> {
    /// The state of the instruction at byte `at` of `code`, decoding only;
    /// with `pool` it also counts the instruction's stack effect.
    pub fn decoder(code: &'a [u8], at: usize, pool: Option<&'a dyn Pool>) -> St<'a> {
        St::new(code, at, 0, None, pool, None, 0)
    }

    /// The state of the instruction at byte `at` of `code`, whose address
    /// is `pc`, lifting over `frame` with `depth` operand slots in use.
    pub fn lifter(
        code: &'a [u8],
        at: usize,
        pc: u64,
        frame: Frame,
        depth: u16,
        res: &'a dyn Resolver,
    ) -> St<'a> {
        St::new(
            code,
            at,
            pc,
            Some(frame),
            Some(res),
            Some(res),
            i32::from(depth),
        )
    }

    fn new(
        code: &'a [u8],
        at: usize,
        pc: u64,
        frame: Option<Frame>,
        pool: Option<&'a dyn Pool>,
        res: Option<&'a dyn Resolver>,
        depth: i32,
    ) -> St<'a> {
        St {
            code,
            at,
            pc,
            frame,
            pool,
            res,
            depth,
            low: depth,
            unknown: false,
            read: Cell::new(1),
            bad: Cell::new(None),
            len: None,
            cur: Vec::new(),
            exits: Vec::new(),
            exit: Exit::Fall,
            refused: false,
            throws: false,
            cases: None,
            key: None,
            name: None,
            ops: Vec::new(),
        }
    }

    fn lifting(&self) -> bool {
        self.frame.is_some()
    }

    /// Byte `i` of the instruction.
    pub fn byte(&self, i: i128) -> u128 {
        let Ok(i) = u32::try_from(i) else {
            self.bad.set(Some("a byte before the instruction"));
            return 0;
        };
        self.read.set(self.read.get().max(i + 1));
        match self.code.get(self.at + i as usize) {
            Some(b) => u128::from(*b),
            None => {
                self.bad.set(Some("a byte past the end of the code"));
                0
            }
        }
    }

    /// The instruction's offset from the start of the method's code.
    pub fn code_pc(&self) -> u128 {
        self.at as u128
    }

    fn slot(&self, i: u32) -> Reg {
        Reg(i as u16)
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

    fn local(&self, n: u128) -> Option<Reg> {
        let f = self.frame?;
        if n < u128::from(f.locals) {
            Some(self.slot(n as u32))
        } else {
            self.bad.set(Some("a local outside the method's frame"));
            None
        }
    }

    /// Local slot `n`.
    pub fn lget(&mut self, b: &mut Builder, n: u128) -> Value {
        match self.local(n) {
            Some(r) => self.get(b, r),
            None => b.konst(Width::W32, 0),
        }
    }

    /// Writes `v` to local slot `n`, under `g` when given.
    pub fn lset(&mut self, b: &mut Builder, n: u128, v: Value, g: Option<Value>) {
        if let Some(r) = self.local(n) {
            self.put(b, r, v, g);
        }
    }

    /// Pops one operand slot.
    pub fn pop32(&mut self, b: &mut Builder) -> Value {
        self.depth -= 1;
        self.low = self.low.min(self.depth);
        match self.frame {
            Some(f) if self.depth >= 0 => {
                self.get(b, self.slot(u32::from(f.locals) + self.depth as u32))
            }
            Some(_) => {
                self.bad.set(Some("a pop from an empty operand stack"));
                b.konst(Width::W32, 0)
            }
            None => b.konst(Width::W32, 0),
        }
    }

    /// Pushes one operand slot, under `g` when given.
    pub fn push32(&mut self, b: &mut Builder, v: Value, g: Option<Value>) {
        if g.is_some() {
            self.bad.set(Some("a push under a run-time condition"));
        }
        let d = self.depth;
        self.depth += 1;
        if let Some(f) = self.frame {
            if d < 0 || d >= i32::from(f.stack) {
                self.bad.set(Some("a push past max_stack"));
                return;
            }
            let r = self.slot(u32::from(f.locals) + d as u32);
            self.put(b, r, v, None);
        }
    }

    fn push64(&mut self, b: &mut Builder, v: Value) {
        let lo = b.trunc(v, Width::W32);
        let hi = b.extract(v, 32, Width::W32);
        self.push32(b, lo, None);
        self.push32(b, hi, None);
    }

    fn pop64(&mut self, b: &mut Builder) -> Value {
        let hi = self.pop32(b);
        let lo = self.pop32(b);
        b.concat(hi, lo)
    }

    fn pop_n(&mut self, b: &mut Builder, n: u16) -> Vec<Value> {
        let mut v: Vec<Value> = (0..n).map(|_| self.pop32(b)).collect();
        v.reverse();
        v
    }

    fn push_type(&mut self, b: &mut Builder, t: Type, v: Value) {
        match t.slots() {
            0 => {}
            1 => self.push32(b, v, None),
            _ => self.push64(b, v),
        }
    }

    fn res_reg(&self) -> Option<Reg> {
        self.frame
            .map(|f| self.slot(u32::from(f.locals) + u32::from(f.stack)))
    }

    /// Writes the result register.
    pub fn set_res(&mut self, b: &mut Builder, v: Value, g: Option<Value>) {
        if let Some(r) = self.res_reg() {
            self.put(b, r, v, g);
        }
    }

    /// The instruction's name.
    pub fn name(&mut self, s: &'static str) {
        self.name = Some(s);
    }

    /// A local slot operand.
    pub fn op_local(&mut self, x: u128) {
        self.ops.push(Operand::Local(x as u16));
    }

    /// A signed constant operand, 32 bits.
    pub fn op_int(&mut self, x: u128) {
        self.ops.push(Operand::Int(x as u32 as i32));
    }

    /// A constant-pool index operand.
    pub fn op_index(&mut self, x: u128) {
        self.ops.push(Operand::Index(x as u16));
    }

    /// A branch offset operand, 32 bits.
    pub fn op_target(&mut self, x: u128) {
        self.ops.push(Operand::Target(x as u32 as i32));
    }

    /// A count operand.
    pub fn op_count(&mut self, x: u128) {
        self.ops.push(Operand::Count(x as u8));
    }

    /// The array type operand of newarray.
    pub fn op_type(&mut self, x: u128) {
        self.ops.push(Operand::Type(x as u8));
    }

    /// A switch entry: key and offset.
    pub fn op_case(&mut self, key: u128, off: u128) {
        self.ops
            .push(Operand::Case(key as u32 as i32, off as u32 as i32));
    }

    /// The instruction's length in bytes.
    pub fn len_is(&mut self, n: i128) {
        match u32::try_from(n) {
            Ok(n) => self.len = Some(n),
            Err(_) => self.bad.set(Some("an instruction of no length")),
        }
    }

    /// A branch to the 32-bit byte offset `off`, taken when `g` is 1
    /// (always without `g`).
    pub fn branch(&mut self, _b: &mut Builder, off: u128, _k: Kind, g: Option<Value>) {
        self.exits.push((g, i64::from(off as u32 as i32)));
    }

    /// A switch of `n` entries on `key` with the default offset `def`.
    pub fn cases(&mut self, lookup: bool, n: i128, key: Value, def: u128, g: Option<Value>) {
        if g.is_some() {
            self.bad.set(Some("a switch under a run-time condition"));
        }
        if !(0..=65536).contains(&n) {
            self.bad.set(Some("a switch of more than 65536 entries"));
        }
        self.key = Some(key);
        self.cases = Some(Cases {
            lookup,
            n,
            def: i64::from(def as u32 as i32),
        });
    }

    /// The switch the instruction is, if any.
    pub fn switch(&self) -> Option<Cases> {
        self.cases
    }

    /// In a switch case: the key the switch tests.
    pub fn case_key(&mut self, b: &mut Builder) -> Value {
        match self.key {
            Some(k) => k,
            None => {
                self.bad.set(Some("a switch case outside a switch"));
                b.konst(Width::W32, 0)
            }
        }
    }

    /// The method returns.
    pub fn ret(&mut self, _b: &mut Builder, g: Option<Value>) {
        if g.is_some() {
            self.bad.set(Some("a return under a run-time condition"));
        }
        self.exit = Exit::Ret;
    }

    /// The instruction throws.
    pub fn unwind(&mut self, _b: &mut Builder, g: Option<Value>) {
        if g.is_some() {
            self.bad.set(Some("a throw under a run-time condition"));
        }
        self.exit = Exit::Unwind;
    }

    /// The instruction decodes but does not lift.
    pub fn refuse(&mut self) {
        self.refused = true;
    }

    /// Whether the instruction refuses to lift.
    pub fn refused(&self) -> bool {
        self.refused
    }

    /// Division by zero when `g` is 1 (always without `g`): the block leaves
    /// for the runtime, which throws `ArithmeticException`.
    pub fn div_zero(&mut self, b: &mut Builder, g: Option<Value>) {
        if !self.lifting() {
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

    /// A runtime call that gives `w` bits (`rl_j_frem`, `rl_j_drem`).
    pub fn call(&mut self, b: &mut Builder, name: &'static str, args: &[Value], w: u32) -> Value {
        if !self.lifting() {
            return b.konst(Width::new(w), 0);
        }
        b.intrinsic(prim(name), args, Some(Width::new(w)))
    }

    fn rt(
        &mut self,
        b: &mut Builder,
        name: &'static str,
        args: &[Value],
        w: Option<Width>,
    ) -> Value {
        if !self.lifting() {
            return b.konst(w.unwrap_or(Width::W32), 0);
        }
        if prim_of(name).is_some_and(|p| p.throws) {
            self.throws = true;
        }
        let v = b.intrinsic(prim(name), args, w);
        if w.is_none() {
            return b.konst(Width::W32, 0);
        }
        v
    }

    fn k32(b: &mut Builder, x: u32) -> Value {
        b.konst(Width::W32, u128::from(x))
    }

    fn no_guard(&self, g: Option<Value>) {
        if g.is_some() {
            self.bad
                .set(Some("an object operation under a run-time condition"));
        }
    }

    /// A reference that does not resolve: the instruction throws the
    /// linkage error.
    fn linkage(&mut self, b: &mut Builder, l: Link) {
        if !self.lifting() {
            return;
        }
        let k = St::k32(b, l.kind);
        let n = St::k32(b, l.name);
        self.rt(b, "rl_j_throw_linkage", &[k, n], None);
        self.exit = Exit::Unwind;
    }

    fn class_of(&mut self, b: &mut Builder, r: Result<u32, Link>) -> Option<Value> {
        match r {
            Ok(c) => Some(St::k32(b, c)),
            Err(l) => {
                self.linkage(b, l);
                None
            }
        }
    }

    fn init(&mut self, b: &mut Builder, cls: Option<u32>) {
        if let Some(c) = cls {
            let c = St::k32(b, c);
            self.rt(b, "rl_j_class_init", &[c], None);
        }
    }

    /// `new` of the class at `i`.
    pub fn obj_new(&mut self, b: &mut Builder, i: u128) -> Value {
        let Some(res) = self.res else {
            return b.konst(Width::W32, 0);
        };
        let i = i as u16;
        let Some(c) = self.class_of(b, res.class(i)) else {
            return b.konst(Width::W32, 0);
        };
        self.init(b, res.init(InitAt::New, i));
        self.rt(b, "rl_j_new", &[c], Some(Width::W32))
    }

    /// `checkcast` of `o` against the class at `i`.
    pub fn obj_checkcast(&mut self, b: &mut Builder, o: Value, i: u128, g: Option<Value>) {
        self.no_guard(g);
        let Some(res) = self.res else { return };
        if let Some(c) = self.class_of(b, res.class(i as u16)) {
            self.rt(b, "rl_j_checkcast", &[o, c], None);
        }
    }

    /// `instanceof` of `o` and the class at `i`.
    pub fn obj_instanceof(&mut self, b: &mut Builder, o: Value, i: u128) -> Value {
        let Some(res) = self.res else {
            return b.konst(Width::W32, 0);
        };
        match self.class_of(b, res.class(i as u16)) {
            Some(c) => self.rt(b, "rl_j_instanceof", &[o, c], Some(Width::W32)),
            None => b.konst(Width::W32, 0),
        }
    }

    /// `newarray` of the type code `t` and length `len`.
    pub fn obj_newarray(&mut self, b: &mut Builder, t: u128, len: Value) -> Value {
        let Some(res) = self.res else {
            return b.konst(Width::W32, 0);
        };
        match self.class_of(b, res.primitive_array(t as u8)) {
            Some(c) => self.rt(b, "rl_j_array_new", &[c, len], Some(Width::W32)),
            None => b.konst(Width::W32, 0),
        }
    }

    /// `anewarray` of the class at `i` and length `len`.
    pub fn obj_anewarray(&mut self, b: &mut Builder, i: u128, len: Value) -> Value {
        let Some(res) = self.res else {
            return b.konst(Width::W32, 0);
        };
        match self.class_of(b, res.array_class(i as u16)) {
            Some(c) => self.rt(b, "rl_j_array_new", &[c, len], Some(Width::W32)),
            None => b.konst(Width::W32, 0),
        }
    }

    /// `multianewarray` of the array class at `i` with `d` dimensions:
    /// pops the lengths and pushes the array.
    pub fn obj_multianewarray(&mut self, b: &mut Builder, i: u128, d: u128, g: Option<Value>) {
        self.no_guard(g);
        let d = d as u16;
        if d == 0 {
            self.bad.set(Some("a multianewarray of no dimension"));
        }
        let lens = self.pop_n(b, d);
        let v = match self.res {
            Some(res) => match self.class_of(b, res.class(i as u16)) {
                Some(c) => {
                    let mut args = vec![c, St::k32(b, u32::from(d))];
                    args.extend(lens);
                    self.rt(b, "rl_j_array_new_multi", &args, Some(Width::W32))
                }
                None => b.konst(Width::W32, 0),
            },
            None => b.konst(Width::W32, 0),
        };
        self.push32(b, v, None);
    }

    /// `arraylength` of `o`.
    pub fn obj_arraylength(&mut self, b: &mut Builder, o: Value) -> Value {
        self.rt(b, "rl_j_array_length", &[o], Some(Width::W32))
    }

    /// The address of element `i` of `a` of type `k`, after the null and
    /// bounds checks of `rl_j_element`.
    fn element(&mut self, b: &mut Builder, k: Arr, a: Value, i: Value) -> Value {
        let size = St::k32(b, elem_bytes(k));
        self.rt(b, "rl_j_element", &[a, i, size], Some(Width::W64))
    }

    /// An element load of `w` bits.
    pub fn obj_aload(&mut self, b: &mut Builder, k: Arr, a: Value, i: Value, w: u32) -> Value {
        if !self.lifting() {
            return b.konst(Width::new(w), 0);
        }
        let addr = self.element(b, k, a, i);
        let v = b.load(
            addr,
            Width::new(elem_bytes(k) * 8),
            Endian::Little,
            Order::Plain,
        );
        match k {
            Arr::Byte | Arr::Short => b.sext(v, Width::W32),
            Arr::Char => b.zext(v, Width::W32),
            _ => v,
        }
    }

    /// An element store.
    pub fn obj_astore(
        &mut self,
        b: &mut Builder,
        k: Arr,
        a: Value,
        i: Value,
        v: Value,
        g: Option<Value>,
    ) {
        self.no_guard(g);
        if !self.lifting() {
            return;
        }
        if k == Arr::Ref {
            self.rt(b, "rl_j_astore_ref", &[a, i, v], None);
            return;
        }
        let addr = self.element(b, k, a, i);
        let n = elem_bytes(k) * 8;
        let v = if n < 32 { b.trunc(v, Width::new(n)) } else { v };
        b.store(addr, v, Endian::Little, Order::Plain);
    }

    /// `athrow` of `o`.
    pub fn obj_throw(&mut self, b: &mut Builder, o: Value, g: Option<Value>) {
        self.no_guard(g);
        self.rt(b, "rl_j_throw", &[o], None);
    }

    /// `monitorenter` (`enter`) or `monitorexit` of `o`.
    pub fn obj_monitor(&mut self, b: &mut Builder, enter: bool, o: Value, g: Option<Value>) {
        self.no_guard(g);
        let name = if enter {
            "rl_j_monitor_enter"
        } else {
            "rl_j_monitor_exit"
        };
        self.rt(b, name, &[o], None);
    }

    fn effect_unknown(&mut self) {
        self.unknown = true;
    }

    /// A field access by the `Fieldref` at `i`: static or instance, get
    /// or put.
    pub fn field(
        &mut self,
        b: &mut Builder,
        is_static: bool,
        put: bool,
        i: u128,
        g: Option<Value>,
    ) {
        self.no_guard(g);
        let i = i as u16;
        let Some(t) = self.pool.and_then(|p| p.field_type(i)) else {
            self.effect_unknown();
            if self.lifting() {
                self.bad.set(Some("a field the pool does not type"));
            }
            return;
        };
        let w = Width::new(t.bits());
        let value = if put {
            Some(if t.slots() == 2 {
                self.pop64(b)
            } else {
                self.pop32(b)
            })
        } else {
            None
        };
        let obj = if is_static { None } else { Some(self.pop32(b)) };
        let Some(res) = self.res else {
            if !put {
                let z = b.konst(Width::new(t.slots() as u32 * 32), 0);
                self.push_type(b, t, z);
            }
            return;
        };
        let addr = match obj {
            Some(o) => match res.instance_field(i) {
                Ok(off) => {
                    let zero = b.konst(Width::W32, 0);
                    let null = b.cmp(CmpOp::Eq, o, zero);
                    b.guard(null, TRAP_NULL);
                    let base = b.zext(o, Width::W64);
                    let off = b.konst(Width::W64, u128::from(off));
                    b.add(base, off)
                }
                Err(l) => return self.linkage(b, l),
            },
            None => match res.static_field(i) {
                Ok(f) => {
                    self.init(b, f.init);
                    b.konst(Width::W64, u128::from(f.addr))
                }
                Err(l) => return self.linkage(b, l),
            },
        };
        match value {
            Some(v) => {
                let v = if w.bits() < 32 { b.trunc(v, w) } else { v };
                b.store(addr, v, Endian::Little, Order::Plain);
            }
            None => {
                let v = b.load(addr, w, Endian::Little, Order::Plain);
                let v = match t {
                    Type::Byte | Type::Short => b.sext(v, Width::W32),
                    Type::Boolean | Type::Char => b.zext(v, Width::W32),
                    _ => v,
                };
                self.push_type(b, t, v);
            }
        }
    }

    /// An invoke of `kind` of the method at `i`.
    pub fn invoke(&mut self, b: &mut Builder, kind: Invoke, i: u128, g: Option<Value>) {
        self.no_guard(g);
        let i = i as u16;
        let Some(sig) = self.pool.and_then(|p| p.method_sig(i)) else {
            self.effect_unknown();
            if self.lifting() {
                self.bad.set(Some("a method the pool does not type"));
            }
            return;
        };
        let n = sig.args + u16::from(kind != Invoke::Static);
        let args = self.pop_n(b, n);
        let Some(res) = self.res else {
            if sig.ret.slots() > 0 {
                let z = b.konst(Width::new(u32::from(sig.ret.slots()) * 32), 0);
                self.push_type(b, sig.ret, z);
            }
            return;
        };
        let target = match res.method(kind, i) {
            Ok(t) => t,
            Err(l) => return self.linkage(b, l),
        };
        if kind == Invoke::Static {
            self.init(b, res.init(InitAt::InvokeStatic, i));
        }
        if let (Target::Direct(_), false, Some(&obj)) =
            (&target, kind == Invoke::Static, args.first())
        {
            let zero = b.konst(Width::W32, 0);
            let null = b.cmp(CmpOp::Eq, obj, zero);
            b.guard(null, TRAP_NULL);
        }
        let next = match target {
            Target::Direct(a) => relift_ir::Next::Const(a),
            Target::Virtual(slot) => {
                let Some(&obj) = args.first() else {
                    self.bad.set(Some("a virtual call without a receiver"));
                    return;
                };
                let s = St::k32(b, slot);
                relift_ir::Next::Dynamic(self.rt(
                    b,
                    "rl_j_vcall_target",
                    &[obj, s],
                    Some(Width::W64),
                ))
            }
            Target::Interface { iface, slot } => {
                let Some(&obj) = args.first() else {
                    self.bad.set(Some("an interface call without a receiver"));
                    return;
                };
                let f = St::k32(b, iface);
                let s = St::k32(b, slot);
                relift_ir::Next::Dynamic(self.rt(
                    b,
                    "rl_j_icall_target",
                    &[obj, f, s],
                    Some(Width::W64),
                ))
            }
        };
        self.exit = Exit::Call(
            next,
            Call {
                args_at: self.depth.max(0) as u16,
                args: n,
                ret: sig.ret.slots(),
            },
        );
    }

    /// `ldc`, `ldc_w` (`wide` false) or `ldc2_w` of the constant at `i`.
    pub fn ldc(&mut self, b: &mut Builder, wide: bool, i: u128, g: Option<Value>) {
        self.no_guard(g);
        let i = i as u16;
        let Some(c) = self.pool.and_then(|p| p.constant(i)) else {
            self.effect_unknown();
            if self.lifting() {
                self.bad.set(Some("a constant the pool does not have"));
            }
            return;
        };
        let two = matches!(c, Const::Long(_) | Const::Double(_));
        if two != wide {
            self.bad.set(Some(
                "ldc of a two-slot constant or ldc2_w of a one-slot one",
            ));
            return;
        }
        let v = match (c, self.res) {
            (Const::Int(x), _) => b.konst(Width::W32, u128::from(x as u32)),
            (Const::Float(x), _) => b.konst(Width::W32, u128::from(x)),
            (Const::Long(x), _) => b.konst(Width::W64, u128::from(x as u64)),
            (Const::Double(x), _) => b.konst(Width::W64, u128::from(x)),
            (_, None) => b.konst(Width::W32, 0),
            (Const::String, Some(res)) => match res.string(i) {
                Ok(s) => {
                    let s = St::k32(b, s);
                    self.rt(b, "rl_j_string", &[s], Some(Width::W32))
                }
                Err(l) => return self.linkage(b, l),
            },
            (Const::Class, Some(res)) => match self.class_of(b, res.class(i)) {
                Some(c) => self.rt(b, "rl_j_class_object", &[c], Some(Width::W32)),
                None => return,
            },
        };
        if two {
            self.push64(b, v);
        } else {
            self.push32(b, v, None);
        }
    }

    /// The operand slots the instruction pops at most and its net change,
    /// or `None` when the pool did not give a type it needs.
    pub fn effect(&self) -> Option<(u16, i32)> {
        if self.unknown {
            return None;
        }
        Some(((-self.low).max(0) as u16, self.depth))
    }

    /// The depth of the operand stack after the instruction.
    pub fn depth(&self) -> i32 {
        self.depth
    }

    /// The instruction length in bytes.
    pub fn len(&self) -> u32 {
        self.len.unwrap_or(self.read.get())
    }

    /// Why the template could not be expressed, if it could not.
    pub fn bad(&self) -> Option<&'static str> {
        self.bad.get()
    }

    /// The branch offsets the instruction may take, and whether it may go
    /// on to the next instruction.
    pub fn successors(&self) -> (Vec<i64>, bool) {
        let mut t: Vec<i64> = self.exits.iter().map(|(_, o)| *o).collect();
        if let Some(c) = self.cases {
            t.push(c.def);
            return (t, false);
        }
        let falls = match self.exit {
            Exit::Ret | Exit::Unwind => false,
            Exit::Call(..) => true,
            Exit::Fall => !self.exits.iter().any(|(g, _)| g.is_none()),
        };
        (t, falls)
    }

    /// The exit.
    ///
    /// # Errors
    ///
    /// The template did something `St` cannot express.
    pub fn finish(self, b: &mut Builder) -> Result<Finished, &'static str> {
        use relift_ir::{Flow, Next};
        if let Some(e) = self.bad.get() {
            return Err(e);
        }
        let len = self.len();
        let to = |off: i64| self.pc.wrapping_add(off as u64);
        let after = to(i64::from(len));
        let pending = match self.exit {
            Exit::Fall | Exit::Call(..) if self.throws => {
                Some(b.intrinsic(prim("rl_j_pending"), &[], Some(Width::W1)))
            }
            _ => None,
        };
        let (next, flow, call) = match self.exit {
            Exit::Ret => (Next::Const(0), Flow::Return, None),
            Exit::Unwind => (Next::Const(self.pc), Flow::Trap(TRAP_THROW), None),
            Exit::Call(next, c) => {
                let ret = if c.ret > 0 { after | CONT } else { after };
                (next, Flow::Call { ret }, Some(c))
            }
            Exit::Fall => {
                let fall = match self.cases {
                    Some(c) => to(c.def),
                    None => after,
                };
                let next = match self.exits.as_slice() {
                    [] => Next::Const(fall),
                    [(None, off)] => Next::Const(to(*off)),
                    [(Some(c), off)] => Next::Select {
                        cond: *c,
                        taken: to(*off),
                        not_taken: fall,
                    },
                    many => {
                        if many.iter().any(|(g, _)| g.is_none()) {
                            return Err("an unconditional branch among switch cases");
                        }
                        let mut v = b.konst(Width::W64, u128::from(fall));
                        for (g, off) in many.iter().rev() {
                            let t = b.konst(Width::W64, u128::from(to(*off)));
                            v = b.select(g.unwrap_or(v), t, v);
                        }
                        Next::Dynamic(v)
                    }
                };
                (next, Flow::Jump, None)
            }
        };
        let next = match pending {
            None => next,
            Some(p) => {
                let out = self.pc | PENDING;
                match next {
                    Next::Const(t) => Next::Select {
                        cond: p,
                        taken: out,
                        not_taken: t,
                    },
                    Next::Select {
                        cond,
                        taken,
                        not_taken,
                    } => {
                        let t = b.konst(Width::W64, u128::from(taken));
                        let n = b.konst(Width::W64, u128::from(not_taken));
                        let v = b.select(cond, t, n);
                        let o = b.konst(Width::W64, u128::from(out));
                        Next::Dynamic(b.select(p, o, v))
                    }
                    Next::Dynamic(v) => {
                        let o = b.konst(Width::W64, u128::from(out));
                        Next::Dynamic(b.select(p, o, v))
                    }
                }
            }
        };
        Ok(Finished {
            next,
            flow,
            len,
            call,
        })
    }
}

/// Why a template refused its instruction. The model defines every
/// encoding a template exists for, so no template refuses; an undefined
/// opcode has no template at all, and the instructions CLDC excludes
/// refuse through [`St::refuse`].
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
