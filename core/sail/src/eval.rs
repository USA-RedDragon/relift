//! The staged evaluator: walks the Sail semantics of one encoding with the
//! fixed bits concrete, the open bits static and the guest state dynamic,
//! and writes the Rust body of the encoding's template.
//!
//! Control flow on concrete values is folded. Control flow on static or
//! dynamic values runs both arms under a guard and merges their locals with
//! selects, so the emitted code is straight-line; side effects carry the
//! guard (a static guard as a Rust `if`, a dynamic one as an argument to the
//! state helper). A static value needed as a concrete one (a width, a loop
//! bound) stops the run with [`E::Split`]; the caller then fixes those bits
//! and runs once per value.

use std::collections::{BTreeSet, HashMap};
use std::rc::Rc;

use crate::ast::{Arm, Dir, Expr, Lit, Pat, Stmt, Typ, TypArg};
use crate::ir::{self, Ex};
use crate::model::Model;
use crate::ops::{BOp, Cmp, IOp};
use crate::value::{K, Kind, V, mask};

thread_local! {
    static TRACE: std::cell::Cell<bool> = const { std::cell::Cell::new(false) };
}

/// Makes every failure name the functions it happened in, innermost first
/// (for a generator's diagnostics; templates are the same either way).
pub fn set_trace(on: bool) {
    TRACE.with(|t| t.set(on));
}

/// Why a run stopped.
#[derive(Clone, Debug)]
pub enum E {
    /// These instruction bits must be concrete.
    Split(u64),
    /// The semantics use something the generator does not handle.
    Fail(String),
    /// An unconditional exception; the payload is the `LiftError` variant.
    Throw(&'static str),
    /// An unconditional `Error_See`: the word belongs to a later decode
    /// clause, which the Sail decoder retries.
    See,
    /// A call's arguments do not fit this overload.
    NoMatch,
}

/// A run's result.
pub type R<T> = Result<T, E>;

/// A failure with a message.
pub fn err(m: impl Into<String>) -> E {
    E::Fail(m.into())
}

/// Fails with a message.
pub fn fail<T>(m: impl Into<String>) -> R<T> {
    Err(err(m))
}

/// The condition under which the current path runs.
#[derive(Clone, Debug, PartialEq)]
pub struct Guard {
    /// The path never runs.
    pub dead: bool,
    /// A static condition, as a Rust `bool` expression.
    pub s: Option<(Rc<str>, u64)>,
    /// A dynamic condition, as a one-bit IR value.
    pub d: Option<Rc<str>>,
}

impl Guard {
    fn always() -> Guard {
        Guard {
            dead: false,
            s: None,
            d: None,
        }
    }

    fn never() -> Guard {
        Guard {
            dead: true,
            s: None,
            d: None,
        }
    }
}

/// The per-CPU layer of the evaluator: the cut line (Sail functions replaced
/// by hand-written code), register configuration and the few model writes
/// that are not plain guest state. `Self` is also the per-run state the
/// cut keeps.
pub trait Cpu: Default + Sized {
    /// Runs the cut function `name`, or gives `None` when it is not cut.
    fn cut(g: &mut Gen<'_, Self>, name: &str, a: &[V], hint: Option<u32>) -> R<Option<V>>;

    /// Runs the cut function `name` once a call is resolved: after overload
    /// resolution, with the implicit arguments filled in; `None` when it is
    /// not cut.
    fn cut_resolved(
        _g: &mut Gen<'_, Self>,
        _name: &str,
        _a: &[V],
        _hint: Option<u32>,
    ) -> R<Option<V>> {
        Ok(None)
    }

    /// Handles `throw` of a value the generic rule does not know, such as a
    /// CPU's own exception union; `None` for the generic rule.
    fn throw(_g: &mut Gen<'_, Self>, _v: &V) -> Option<R<()>> {
        None
    }

    /// The initial value of a register or top-level `let`, before the
    /// generic rules; `None` to use them.
    fn init_reg(_g: &mut Gen<'_, Self>, _name: &str) -> Option<R<V>> {
        None
    }

    /// The fixed configuration value of a register with no initial value.
    fn reg_config(_name: &str) -> u128 {
        0
    }

    /// A stub of `stubs.sail` whose empty body is right for this guest.
    fn stub_ok(_name: &str) -> bool {
        false
    }

    /// Reads `base[index]` itself (a vector register at an index known
    /// only at lift time); `None` for the generic rule.
    fn read_index(_g: &mut Gen<'_, Self>, _base: &Expr, _index: &Expr) -> Option<R<V>> {
        None
    }

    /// Handles an assignment to `base[index]` itself; `None` for the
    /// generic rule.
    fn assign_index(_g: &mut Gen<'_, Self>, _base: &Expr, _index: &Expr, _v: &V) -> Option<R<()>> {
        None
    }

    /// Reads the register `name` itself (guest state the template reads at
    /// lift time, as the SM83 layer does for every register); `None` for the
    /// generic rule. Asked only when no local of that name is bound.
    fn read_reg(_g: &mut Gen<'_, Self>, _name: &str) -> Option<R<V>> {
        None
    }

    /// Handles an assignment to the register `name` itself; `None` for the
    /// generic rule. Asked only when no local of that name is bound.
    fn assign_reg(_g: &mut Gen<'_, Self>, _name: &str, _v: &V) -> Option<R<()>> {
        None
    }

    /// Whether `name` is a register the model does not declare.
    fn is_register(_name: &str) -> bool {
        false
    }

    /// Reads the field `field` of `base` itself; `None` for the generic
    /// rule.
    fn read_field(_g: &mut Gen<'_, Self>, _base: &Expr, _field: &str) -> Option<R<V>> {
        None
    }

    /// Handles an assignment to `base.field` itself; `None` for the
    /// generic rule.
    fn assign_field(_g: &mut Gen<'_, Self>, _base: &Expr, _field: &str, _v: &V) -> Option<R<()>> {
        None
    }

    /// The width of `base.field` when it is an assignment target the
    /// generic rule cannot evaluate.
    fn field_width(_base: &Expr, _field: &str) -> Option<u32> {
        None
    }

    /// Whether a call of the Sail function `name` becomes a call of one
    /// shared helper (see [`crate::outline`]) instead of being written
    /// inline; off for every function unless the CPU layer names it.
    fn outline(_name: &str) -> bool {
        false
    }

    /// The arguments a decode clause takes, given the instruction word.
    fn decode_args(word: V) -> Vec<V> {
        vec![word]
    }

    /// The value of `undefined` (of `width` bits when known); `None` for
    /// the generic rule, a lift-time placeholder the IR reads as zero.
    fn undefined(_g: &mut Gen<'_, Self>, _width: Option<u32>) -> Option<R<V>> {
        None
    }

    /// The most iterations of a `while` loop whose condition is known only
    /// at run time; 0 refuses such loops. The CPU layer vouches that no
    /// loop of the model runs longer.
    const LOOP_UNROLL: usize = 0;

    /// Whether `==` and `!=` of a slice of the instruction word and a
    /// constant that differ in a known bit fold to a lift-time result
    /// instead of a static condition on the unknown bits; a decoder that
    /// compares the whole word with constants then needs no split on bits
    /// the known ones already rule out.
    const FOLD_KNOWN_BITS: bool = false;
}

/// The two arms of a branch for [`Gen::merge_branch`]: the locals and
/// registers before it, and each arm's locals, registers and value.
struct Arms<'a> {
    l0: &'a HashMap<String, V>,
    r0: &'a HashMap<String, V>,
    then: (HashMap<String, V>, HashMap<String, V>, V),
    other: (HashMap<String, V>, HashMap<String, V>, V),
}

/// The evaluator for one encoding and one assignment of its split bits.
pub struct Gen<'m, C: Cpu> {
    /// The model.
    pub m: &'m Model,
    out: Vec<ir::Stmt>,
    n: usize,
    locals: HashMap<String, V>,
    scopes: Vec<Vec<(String, Option<V>)>>,
    /// The current path condition.
    pub guard: Guard,
    frames: Vec<Vec<(Guard, V)>>,
    regs: HashMap<String, V>,
    depth: usize,
    steps: usize,
    /// Instruction bits known while generating.
    pub known: u64,
    /// Their values.
    pub value: u64,
    /// The cut functions this run used.
    pub used_cut: BTreeSet<&'static str>,
    /// The per-CPU run state.
    pub cpu: C,
    /// The name the `match` being evaluated refines in its literal arms.
    refine: Option<String>,
    /// The functions being evaluated, outermost first, each with the
    /// sequence number of its invocation in this run.
    pub calls: Vec<(Rc<str>, u64)>,
    invocations: u64,
    /// The name an assignment of a bare `undefined` writes, while its
    /// right-hand side is evaluated.
    pub undef_target: Option<String>,
    /// Whether `foreach` loops may stay loops (see [`Gen::roll`]); set for
    /// the shared helpers of [`crate::outline`] only.
    pub(crate) roll: bool,
    /// Static locals that are a slice of the instruction word, with the
    /// word bit of their bit 0 and the slice's own width: an extract of one
    /// reads only the bits it covers, so a split asks for exactly those. A
    /// zero extension keeps the name, so the local's bits from that width
    /// up are zero and never the word's.
    pub slices: HashMap<Rc<str>, (u32, u32)>,
}

impl<'m, C: Cpu> Gen<'m, C> {
    /// An evaluator with `known` bits of the word fixed to `value`.
    pub fn new(m: &'m Model, known: u64, value: u64) -> Gen<'m, C> {
        Gen {
            m,
            out: Vec::new(),
            n: 0,
            locals: HashMap::new(),
            scopes: vec![Vec::new()],
            guard: Guard::always(),
            frames: Vec::new(),
            regs: HashMap::new(),
            depth: 0,
            steps: 0,
            known,
            value,
            used_cut: BTreeSet::new(),
            cpu: C::default(),
            refine: None,
            calls: Vec::new(),
            invocations: 0,
            undef_target: None,
            roll: false,
            slices: HashMap::new(),
        }
    }

    /// The emitted statements.
    pub fn take(self) -> Vec<ir::Stmt> {
        self.out
    }

    /// The emitted statements so far.
    pub fn stmts(&self) -> &[ir::Stmt] {
        &self.out
    }

    /// Emits one statement.
    pub fn emit(&mut self, s: ir::Stmt) {
        self.out.push(s);
    }

    /// A fresh local number.
    pub fn fresh(&mut self) -> usize {
        self.n += 1;
        self.n
    }

    /// Emits one statement a CPU layer wrote as Rust text.
    pub fn line(&mut self, l: String) {
        self.out.push(ir::Stmt::Text(l.into()));
    }

    /// Whether `e` names the instruction word.
    pub fn is_word(&self, e: &str) -> bool {
        e == "w"
    }

    /// The word's bits `lo .. lo + w`: concrete where known, else static.
    pub fn word_bits(&mut self, lo: u32, w: u32) -> V {
        let m = (mask(w) as u64) << lo;
        if self.known & m == m {
            return V::Bits(w, u128::from((self.value & m) >> lo));
        }
        let e = ir::bin(
            ir::paren(ir::bin(ir::atom("w"), ">>", ir::num(lo))),
            "&",
            ir::hex(mask(w)),
        );
        let v = self.st(K::Bits(w), e, m & !self.known);
        if let V::S(_, n, _) = &v {
            self.slices.insert(n.clone(), (lo, w));
        }
        v
    }

    /// The guard's dynamic part as a helper argument.
    pub fn gd(&self) -> String {
        match &self.guard.d {
            Some(d) => format!("Some({d})"),
            None => "None".into(),
        }
    }

    /// Emits a side effect under the current guard.
    pub fn effect(&mut self, stmt: impl Into<ir::Stmt>) {
        if self.guard.dead {
            return;
        }
        let stmt = stmt.into();
        match &self.guard.s {
            Some((s, _)) => {
                let l = ir::Stmt::If(crate::ops::leaf(s), Box::new(stmt));
                self.emit(l);
            }
            None => self.emit(stmt),
        }
    }

    /// An `Error_See` on this path: the template goes on with the next
    /// decode clause that takes the word, so a static condition splits the
    /// template on the bits it reads.
    fn see(&mut self) -> R<()> {
        if self.guard.dead {
            return Ok(());
        }
        if self.guard.d.is_some() {
            return fail("Error_See under a dynamic condition");
        }
        match &self.guard.s {
            None => Err(E::See),
            Some((_, deps)) => Err(E::Split(*deps)),
        }
    }

    /// Emits a lift-time exception under the current guard.
    pub fn throw(&mut self, kind: &'static str) -> R<()> {
        if self.guard.dead {
            return Ok(());
        }
        if self.guard.d.is_some() {
            return fail(format!("{kind} under a dynamic condition"));
        }
        if self.guard.s.is_none() {
            return Err(E::Throw(kind));
        }
        self.effect(ir::Stmt::Throw(kind));
        self.guard = Guard::never();
        Ok(())
    }

    fn guard_and(&mut self, g: &Guard, c: &V) -> R<Guard> {
        if g.dead {
            return Ok(g.clone());
        }
        let c = self.truth(c)?;
        let mut out = g.clone();
        match &c {
            V::Bool(true) => {}
            V::Bool(false) => return Ok(Guard::never()),
            V::S(_, e, d) => {
                out.s = Some(match &g.s {
                    None => (e.clone(), *d),
                    Some((s, sd)) => {
                        let x = ir::bin(crate::ops::leaf(s), "&&", crate::ops::leaf(e));
                        let v = self.st(K::Bool, x, sd | d);
                        match v {
                            V::S(_, e, d) => (e, d),
                            _ => unreachable!(),
                        }
                    }
                });
            }
            V::D(_, n) => {
                out.d = Some(match &g.d {
                    None => n.clone(),
                    Some(d) => {
                        self.dy_name(ir::b("and", vec![Ex::Atom(d.clone()), Ex::Atom(n.clone())]))
                    }
                });
            }
            _ => return fail("guard"),
        }
        Ok(out)
    }

    fn guard_or(&mut self, a: &Guard, b: &Guard) -> R<Guard> {
        if a.dead {
            return Ok(b.clone());
        }
        if b.dead || a == b {
            return Ok(a.clone());
        }
        if a.s == b.s {
            let d = match (&a.d, &b.d) {
                (Some(x), Some(y)) => {
                    Some(self.dy_name(ir::b("or", vec![Ex::Atom(x.clone()), Ex::Atom(y.clone())])))
                }
                _ => None,
            };
            return Ok(Guard {
                dead: false,
                s: a.s.clone(),
                d,
            });
        }
        if a.d == b.d {
            let s = match (&a.s, &b.s) {
                (Some((x, dx)), Some((y, dy))) => {
                    let e = ir::bin(crate::ops::leaf(x), "||", crate::ops::leaf(y));
                    match self.st(K::Bool, e, dx | dy) {
                        V::S(_, e, d) => Some((e, d)),
                        _ => unreachable!(),
                    }
                }
                _ => None,
            };
            return Ok(Guard {
                dead: false,
                s,
                d: a.d.clone(),
            });
        }
        let da = self.guard_dyn(a);
        let db = self.guard_dyn(b);
        let d = self.dy_name(ir::b("or", vec![Ex::Atom(da), Ex::Atom(db)]));
        Ok(Guard {
            dead: false,
            s: None,
            d: Some(d),
        })
    }

    /// A guard as one dynamic condition: its static part, chosen at lift
    /// time, gates its dynamic part.
    fn guard_dyn(&mut self, g: &Guard) -> Rc<str> {
        let konst = |x: &str| ir::b("konst", vec![ir::width(1), ir::atom(x)]);
        let base = match &g.d {
            Some(d) => Ex::Atom(d.clone()),
            None => konst("1u128"),
        };
        let expr = match &g.s {
            Some((s, _)) => ir::ite(crate::ops::leaf(s), base, konst("0u128")),
            None => base,
        };
        self.dy_name(expr)
    }

    /// `g ? a : b` for a guard.
    fn gsel(&mut self, g: &Guard, a: &V, b: &V) -> R<V> {
        if g.dead {
            return Ok(b.clone());
        }
        let mut v = a.clone();
        if let Some(d) = &g.d {
            v = self.select(&V::D(K::Bool, d.clone()), &v, b)?;
        }
        if let Some((s, sd)) = &g.s {
            v = self.select(&V::S(K::Bool, s.clone(), *sd), &v, b)?;
        }
        Ok(v)
    }

    fn bind(&mut self, name: &str, v: V) {
        let old = self.locals.insert(name.to_string(), v.clone());
        self.scopes
            .last_mut()
            .expect("scope")
            .push((name.to_string(), old));
        if let Some(n) = name.strip_prefix('\'') {
            let old = self.locals.insert(n.to_string(), v);
            self.scopes
                .last_mut()
                .expect("scope")
                .push((n.to_string(), old));
        }
    }

    fn push(&mut self) {
        self.scopes.push(Vec::new());
    }

    fn pop(&mut self) {
        for (name, old) in self.scopes.pop().expect("scope").into_iter().rev() {
            match old {
                None => {
                    self.locals.remove(&name);
                }
                Some(v) => {
                    self.locals.insert(name, v);
                }
            }
        }
    }

    fn lookup(&mut self, name: &str) -> R<V> {
        if let Some(v) = self.locals.get(name) {
            return Ok(v.clone());
        }
        if let Some(v) = self.locals.get(&format!("'{name}")) {
            return Ok(v.clone());
        }
        if let Some(r) = C::read_reg(self, name) {
            return r;
        }
        if let Some((ty, i)) = self.m.enum_of.get(name) {
            return Ok(V::Enum(ty.as_str().into(), *i));
        }
        if self.m.registers.contains_key(name)
            || self.m.lets.contains_key(name)
            || C::is_register(name)
        {
            return self.reg_get(name);
        }
        fail(format!("unbound {name}"))
    }

    /// The current value of the register `name`: the last write, or its
    /// initial value.
    pub fn reg(&mut self, name: &str) -> R<V> {
        self.reg_get(name)
    }

    fn reg_get(&mut self, name: &str) -> R<V> {
        if let Some(v) = self.regs.get(name) {
            return Ok(v.clone());
        }
        let v = self.init_reg(name)?;
        self.regs.insert(name.to_string(), v.clone());
        Ok(v)
    }

    /// The initial value of register `name`.
    pub fn init_reg(&mut self, name: &str) -> R<V> {
        if let Some(r) = C::init_reg(self, name) {
            return r;
        }
        if let Some((_, Some(init))) = self.m.registers.get(name) {
            let init = init.clone();
            return self.eval_text(&init);
        }
        if let Some(t) = self.m.lets.get(name) {
            let t = t.clone();
            return self.eval_text(&t);
        }
        if let Some((ty, _)) = self.m.registers.get(name) {
            let ty = ty.trim().to_string();
            let cfg: u128 = C::reg_config(name);
            if let Some((w, _)) = self.m.bitfields.get(&ty) {
                return Ok(V::Bf(ty.as_str().into(), Box::new(V::Bits(*w, cfg))));
            }
            if let Some(w) = ty
                .strip_prefix("bits(")
                .and_then(|s| s.strip_suffix(')'))
                .and_then(|s| s.parse::<u32>().ok())
            {
                return Ok(V::Bits(w, cfg));
            }
            if let Some((n, w)) = vector_of_bits(&ty) {
                return Ok(V::tuple(vec![V::Undef(Some(w)); n]));
            }
        }
        fail(format!("unconfigured register {name}"))
    }

    /// Sets the value a later read of register `name` gives in this run,
    /// emitting nothing.
    pub fn set_reg(&mut self, name: &str, v: V) {
        self.regs.insert(name.to_string(), v);
    }

    /// Forgets the value of register `name`, so the next read takes its
    /// initial value again (from [`Cpu::init_reg`]).
    pub fn forget_reg(&mut self, name: &str) {
        self.regs.remove(name);
    }

    fn eval_text(&mut self, t: &str) -> R<V> {
        let e = self.m.parse_expr(t).map_err(err)?;
        self.eval(&e, None)
    }

    fn assign_name(&mut self, name: &str, v: V) -> R<()> {
        if self.locals.contains_key(name) {
            self.locals.insert(name.to_string(), v);
            return Ok(());
        }
        if let Some(r) = C::assign_reg(self, name, &v) {
            return r;
        }
        if self.m.registers.contains_key(name) || C::is_register(name) {
            self.regs.insert(name.to_string(), v);
            return Ok(());
        }
        self.bind(name, v);
        Ok(())
    }

    /// Runs `then` under the extra condition `cond` and merges its effects
    /// on locals and registers back, as an `if` without `else` does; for
    /// cut code that evaluates model functions on one path.
    pub fn run_if(&mut self, cond: &V, then: &mut dyn FnMut(&mut Self) -> R<V>) -> R<V> {
        self.run_branch(cond, then, &mut |_| Ok(V::Unit))
    }

    fn run_branch(
        &mut self,
        cond: &V,
        then: &mut dyn FnMut(&mut Self) -> R<V>,
        other: &mut dyn FnMut(&mut Self) -> R<V>,
    ) -> R<V> {
        let g0 = self.guard.clone();
        let (l0, r0) = (self.locals.clone(), self.regs.clone());
        self.guard = self.guard_and(&g0, cond)?;
        let gt0 = self.guard.clone();
        let vt = if self.guard.dead {
            V::Undef(None)
        } else {
            then(self)?
        };
        let gt = self.guard.clone();
        let (lt, rt) = (
            std::mem::replace(&mut self.locals, l0.clone()),
            std::mem::replace(&mut self.regs, r0.clone()),
        );
        self.guard = g0.clone();
        let nc = self.not(cond)?;
        self.guard = self.guard_and(&g0, &nc)?;
        let ge0 = self.guard.clone();
        let ve = if self.guard.dead {
            V::Undef(None)
        } else {
            other(self)?
        };
        let ge = self.guard.clone();
        let (le, re) = (
            std::mem::take(&mut self.locals),
            std::mem::take(&mut self.regs),
        );
        if gt.dead && ge.dead {
            self.locals = le;
            self.regs = re;
            self.guard = Guard::never();
            return Ok(V::Undef(None));
        }
        if gt.dead {
            self.locals = le;
            self.regs = re;
            self.guard = ge;
            return Ok(ve);
        }
        if ge.dead {
            self.locals = lt;
            self.regs = rt;
            self.guard = gt;
            return Ok(vt);
        }
        let outer = g0.s.as_ref().map(|(_, d)| *d).unwrap_or(0);
        let arms = Arms {
            l0: &l0,
            r0: &r0,
            then: (lt, rt, vt),
            other: (le, re, ve),
        };
        let guards = [&g0, &gt, &ge, &gt0, &ge0];
        match self.merge_branch(cond, arms, guards) {
            Err(E::Split(d)) if outer != 0 && outer & !d != 0 => {
                Err(E::Split(crate::ops::top_bit(outer)))
            }
            r => r,
        }
    }

    /// Joins the two arms of [`Gen::run_branch`]. A join that needs fixed
    /// bits fixes those of the enclosing static condition first (the
    /// caller's rule), so nested decode matches split outside in.
    fn merge_branch(&mut self, cond: &V, arms: Arms<'_>, guards: [&Guard; 5]) -> R<V> {
        let Arms {
            l0,
            r0,
            then: (lt, rt, vt),
            other: (le, re, ve),
        } = arms;
        let [g0, gt, ge, gt0, ge0] = guards;
        let mut ml = HashMap::new();
        let mut names: Vec<&String> = l0.keys().collect();
        names.sort();
        for k in names {
            let v0 = &l0[k];
            let a = lt.get(k).unwrap_or(v0);
            let d = le.get(k).unwrap_or(v0);
            let v = if a == d {
                a.clone()
            } else {
                self.select(cond, a, d)?
            };
            ml.insert(k.clone(), v);
        }
        let mut keys: Vec<String> = rt.keys().chain(re.keys()).cloned().collect();
        keys.sort();
        keys.dedup();
        let mut mr = HashMap::new();
        for k in keys {
            let a = match rt.get(&k).or(r0.get(&k)) {
                Some(v) => v.clone(),
                None => self.init_reg(&k)?,
            };
            let d = match re.get(&k).or(r0.get(&k)) {
                Some(v) => v.clone(),
                None => self.init_reg(&k)?,
            };
            let v = if a == d {
                a
            } else {
                self.select(cond, &a, &d)?
            };
            mr.insert(k, v);
        }
        self.locals = ml;
        self.regs = mr;
        self.guard = if gt == gt0 && ge == ge0 {
            g0.clone()
        } else {
            self.guard_or(gt, ge)?
        };
        match self.select(cond, &vt, &ve) {
            Ok(v) => Ok(v),
            Err(E::Fail(m)) => Ok(V::Poison(
                format!("the arms of a branch do not join: {m}").into(),
            )),
            Err(e) => Err(e),
        }
    }

    /// Evaluates an expression; `hint` is the expected width, when known.
    pub fn eval(&mut self, e: &Expr, hint: Option<u32>) -> R<V> {
        if self.guard.dead {
            return Ok(V::Undef(None));
        }
        self.steps += 1;
        if self.steps > 2_000_000 {
            return fail("step budget");
        }
        match e {
            Expr::Lit(l) => Ok(lit(l)),
            Expr::Id(n) => self.lookup(n),
            Expr::Undefined => match C::undefined(self, hint) {
                Some(r) => r,
                None => Ok(V::Undef(hint)),
            },
            Expr::Typed(x, t) => {
                let w = self.type_width(t);
                self.eval(x, w.or(hint))
            }
            Expr::Tuple(xs) => {
                let mut out = Vec::new();
                for x in xs {
                    out.push(self.eval(x, None)?);
                }
                Ok(V::tuple(out))
            }
            Expr::Block(ss) => {
                self.push();
                let mut v = V::Unit;
                let mut r = Ok(());
                for (i, s) in ss.iter().enumerate() {
                    if self.guard.dead {
                        break;
                    }
                    let res = match s {
                        Stmt::Expr(e) if i + 1 == ss.len() => self.eval(e, hint),
                        s => self.stmt(s),
                    };
                    match res {
                        Ok(x) => v = x,
                        Err(e) => {
                            r = Err(e);
                            break;
                        }
                    }
                }
                self.pop();
                r.map(|_| v)
            }
            Expr::LetIn(p, x, body) => {
                let hint = self.pat_hint(p);
                let v = self.eval(x, hint)?;
                self.push();
                let r = self.bind_pat(p, v).and_then(|_| self.eval(body, hint));
                self.pop();
                r
            }
            Expr::If(c, t, el) => {
                let c = self.eval(c, None)?;
                let c = self.truth(&c)?;
                match c {
                    V::Bool(true) => self.eval(t, hint),
                    V::Bool(false) => match el {
                        Some(x) => self.eval(x, hint),
                        None => Ok(V::Unit),
                    },
                    _ => self.run_branch(&c, &mut |g| g.eval(t, hint), &mut |g| match el {
                        Some(x) => g.eval(x, hint),
                        None => Ok(V::Unit),
                    }),
                }
            }
            Expr::Match(x, arms) => {
                let v = self.eval(x, None)?;
                // Matching a name whose value is not concrete against
                // literal arms: inside each arm the name is that literal,
                // so a width or size it gives is concrete there.
                let prev = self.refine.take();
                if let Expr::Id(n) = x.as_ref()
                    && !v.is_concrete()
                    && matches!(v.kind(), Kind::Int | Kind::Bits)
                {
                    self.refine = Some(n.clone());
                }
                let r = self.match_arms(&v, arms, hint);
                self.refine = prev;
                r
            }
            Expr::Foreach {
                var,
                from,
                dir,
                to,
                step,
                body,
            } => {
                let a = self.eval(from, None)?;
                let b = self.eval(to, None)?;
                let s = self.eval(step, None)?;
                let (a, b, s) = (self.cint(&a)?, self.cint(&b)?, self.cint(&s)?);
                let mut i = a;
                loop {
                    let go = match dir {
                        Dir::Up => i <= b,
                        Dir::Down => i >= b,
                    };
                    if !go || self.guard.dead {
                        break;
                    }
                    if self.roll && self.roll_loop(var, i, *dir, b, s, body)? {
                        break;
                    }
                    self.push();
                    self.bind(var, V::Int(i));
                    let r = self.eval(body, None);
                    self.pop();
                    r?;
                    i = match dir {
                        Dir::Up => i + s,
                        Dir::Down => i - s,
                    };
                }
                Ok(V::Unit)
            }
            Expr::While(c, body) => {
                let mut unrolled = 0;
                while !self.guard.dead {
                    let c = self.eval(c, None)?;
                    if self.guard.dead {
                        break;
                    }
                    let c = self.truth(&c)?;
                    match c {
                        V::D(..) if unrolled < C::LOOP_UNROLL => {
                            unrolled += 1;
                            self.run_if(&c, &mut |g| g.eval(body, None))?;
                        }
                        V::D(..) if C::LOOP_UNROLL > 0 => break,
                        c => {
                            if !self.cbool(&c)? {
                                break;
                            }
                            self.eval(body, None)?;
                        }
                    }
                }
                Ok(V::Unit)
            }
            Expr::Repeat(body, c) => {
                while !self.guard.dead {
                    self.eval(body, None)?;
                    if self.guard.dead {
                        break;
                    }
                    let c = self.eval(c, None)?;
                    if self.guard.dead || self.cbool(&c)? {
                        break;
                    }
                }
                Ok(V::Unit)
            }
            Expr::Return(x) => {
                let v = self.eval(x, hint)?;
                if !self.guard.dead {
                    let g = self.guard.clone();
                    self.frames
                        .last_mut()
                        .ok_or_else(|| err("return outside a function"))?
                        .push((g, v));
                }
                self.guard = Guard::never();
                Ok(V::Undef(None))
            }
            Expr::Throw(x) => {
                let v = self.eval(x, None)?;
                if let Some(r) = C::throw(self, &v) {
                    r?;
                    return Ok(V::Undef(None));
                }
                let kind = match &v {
                    V::Union(c, _) => match c.as_ref() {
                        "Error_Undefined" | "Error_ReservedEncoding" => "Undefined",
                        "Error_Unpredictable" | "Error_ConstrainedUnpredictable" => "Unpredictable",
                        "Error_See" => {
                            self.see()?;
                            return Ok(V::Undef(None));
                        }
                        c => return fail(format!("throw {c}")),
                    },
                    _ => return fail(format!("throw {v:?}")),
                };
                self.throw(kind)?;
                Ok(V::Undef(None))
            }
            Expr::Exit => fail("exit"),
            Expr::Try(x, _) => self.eval(x, hint),
            Expr::Struct(fs) => {
                let mut f = Vec::new();
                for (k, x) in fs {
                    f.push((k.clone(), self.eval(x, None)?));
                }
                let names: BTreeSet<&str> = f.iter().map(|(k, _)| k.as_str()).collect();
                let mut ty = "?".to_string();
                let mut snames: Vec<&String> = self.m.structs.keys().collect();
                snames.sort();
                for sn in snames {
                    let fields = &self.m.structs[sn];
                    let fnames: BTreeSet<&str> = fields.iter().map(|(k, _)| k.as_str()).collect();
                    if fnames == names {
                        ty = sn.clone();
                        break;
                    }
                }
                Ok(V::Struct(ty.as_str().into(), Rc::new(f)))
            }
            Expr::SUpdate(base, fs) => {
                let base = self.eval(base, None)?;
                let V::Struct(t, f) = base else {
                    return fail("struct update of a non-struct");
                };
                let mut f = (*f).clone();
                for (k, x) in fs {
                    let v = self.eval(x, None)?;
                    match f.iter_mut().find(|(n, _)| n == k) {
                        Some(slot) => slot.1 = v,
                        None => f.push((k.clone(), v)),
                    }
                }
                Ok(V::Struct(t, Rc::new(f)))
            }
            Expr::VecLit(xs) => {
                let mut out: Option<V> = None;
                for x in xs {
                    let v = self.eval(x, None)?;
                    let v = self.bitify(&v)?;
                    out = Some(match out {
                        None => v,
                        Some(o) => self.concat(&o, &v)?,
                    });
                }
                out.ok_or_else(|| err("empty vector literal"))
            }
            Expr::VUpdate(base, ups) => {
                let mut b = self.eval(base, None)?;
                for (a, lo, val) in ups {
                    let v = self.eval(val, None)?;
                    if let V::Bf(ty, bits) = &b
                        && let Expr::Id(f) = a
                    {
                        let (hi, lo) = self.bf_field(ty, f)?;
                        let nb = self.set_slice(bits, hi, lo, &v)?;
                        b = V::Bf(ty.clone(), Box::new(nb));
                        continue;
                    }
                    let hi = self.eval(a, None)?;
                    let lo = match lo {
                        Some(l) => self.eval(l, None)?,
                        None => hi.clone(),
                    };
                    let (hi, lo) = (self.cint(&hi)? as u32, self.cint(&lo)? as u32);
                    b = self.set_slice(&b, hi, lo, &v)?;
                }
                Ok(b)
            }
            Expr::Field(base, f) => {
                if let Some(r) = C::read_field(self, base, f) {
                    return r;
                }
                let base = self.eval(base, None)?;
                self.field(&base, f)
            }
            Expr::Index(base, i) => {
                if let Some(r) = C::read_index(self, base, i) {
                    return r;
                }
                let bv = self.eval(base, None)?;
                if let V::Bf(ty, bits) = &bv
                    && let Expr::Id(f) = i.as_ref()
                    && let Some((_, fs)) = self.m.bitfields.get(ty.as_ref())
                    && fs.contains_key(f)
                {
                    let (hi, lo) = fs[f];
                    let bits = bits.clone();
                    return self.extract(&bits, &V::Int(i128::from(lo)), hi - lo + 1);
                }
                let iv = self.eval(i, None)?;
                if let V::Tuple(xs) = &bv {
                    return match iv {
                        V::Int(k) if (0..xs.len() as i128).contains(&k) => {
                            Ok(xs[k as usize].clone())
                        }
                        V::S(_, _, d) if d != 0 => Err(E::Split(d)),
                        _ => fail("vector index"),
                    };
                }
                self.bit(&bv, &iv)
            }
            Expr::Slice(base, hi, lo) => {
                let bv = self.eval(base, None)?;
                let h = self.eval(hi, None)?;
                let l = self.eval(lo, None)?;
                if let (V::Int(h), V::Int(l)) = (&h, &l) {
                    if h < l {
                        return fail("empty slice");
                    }
                    return self.extract(&bv, &V::Int(*l), (h - l + 1) as u32);
                }
                let w = match self.slice_width(hi, lo) {
                    Ok(w) => w,
                    Err(E::Fail(m)) => {
                        let d = h.deps() | l.deps();
                        if d != 0 {
                            return Err(E::Split(d));
                        }
                        return fail(m);
                    }
                    Err(e) => return Err(e),
                };
                self.extract(&bv, &l, w)
            }
            Expr::Binop(op, a, b) => self.binop(op, a, b, hint),
            Expr::Call(f, args) => {
                let hints = self.arg_hints(f, args.len());
                let tvs = self.arg_tyvars(f, args.len());
                let mut vs: Vec<V> = Vec::new();
                for (i, a) in args.iter().enumerate() {
                    let mut h = hints.get(i).copied().flatten();
                    // A `bits('n)` parameter takes its width from an
                    // earlier argument of the same `'n`, as Sail infers it.
                    // `Some(x)` where an `option(bits(N))` is expected.
                    if h.is_none() && args.len() == 1 && f == "Some" {
                        h = hint;
                    }
                    if h.is_none()
                        && let Some(Some(t)) = tvs.get(i)
                    {
                        h = (0..i)
                            .find(|&k| tvs.get(k) == Some(&Some(t.clone())))
                            .and_then(|k| match &vs[k] {
                                V::Int(w) => u32::try_from(*w).ok(),
                                v => v.width(),
                            });
                        // Or from a later argument whose width is known
                        // without evaluating it: a local or a register.
                        if h.is_none() {
                            let later: Vec<usize> = (i + 1..args.len())
                                .filter(|&k| tvs.get(k) == Some(&Some(t.clone())))
                                .filter(|&k| matches!(args[k], Expr::Id(_)))
                                .collect();
                            h = later.into_iter().find_map(|k| self.lexp_hint(&args[k]));
                        }
                    }
                    vs.push(self.eval(a, h)?);
                }
                self.call(f, vs, hint)
            }
        }
    }

    /// The widths a call of `f` with `n` arguments expects of them, from
    /// its signature's concrete `bits(N)` parameters (implicit parameters
    /// skipped).
    fn arg_hints(&mut self, f: &str, n: usize) -> Vec<Option<u32>> {
        let Some(sig) = self.m.sig(f) else {
            return Vec::new();
        };
        let Some((ptys, _)) = &sig.fun else {
            return Vec::new();
        };
        let ptys: Vec<Typ> = if ptys.len() > n {
            ptys.iter().filter(|t| !is_implicit(t)).cloned().collect()
        } else {
            ptys.clone()
        };
        let save = self.out.len();
        let out = ptys
            .iter()
            .map(|t| match t {
                Typ::App(nm, a)
                    if (nm == "bits" || nm == "bitvector")
                        && matches!(a.first(), Some(TypArg::Expr(Expr::Lit(_)))) =>
                {
                    self.type_width(t)
                }
                Typ::Id(_) => self.type_width(t),
                _ => None,
            })
            .collect();
        self.out.truncate(save);
        out
    }

    /// The type variable of each `bits('n)` parameter of a call of `f` with
    /// `n` arguments (implicit parameters skipped).
    fn arg_tyvars(&self, f: &str, n: usize) -> Vec<Option<String>> {
        let Some(sig) = self.m.sig(f) else {
            return Vec::new();
        };
        let Some((ptys, _)) = &sig.fun else {
            return Vec::new();
        };
        ptys.iter()
            .filter(|t| ptys.len() <= n || !is_implicit(t))
            .map(|t| match t {
                Typ::App(nm, a)
                    if matches!(
                        nm.as_str(),
                        "bits" | "bitvector" | "implicit" | "int" | "atom"
                    ) =>
                {
                    match a.first() {
                        Some(TypArg::Expr(Expr::Id(v))) if v.starts_with('\'') => Some(v.clone()),
                        _ => None,
                    }
                }
                _ => None,
            })
            .collect()
    }

    /// The return width of `f`, when its signature gives a concrete one.
    fn ret_hint(&mut self, f: &str) -> Option<u32> {
        let sig = self.m.sig(f)?;
        let (_, r) = sig.fun.as_ref()?;
        match r {
            Typ::App(nm, a)
                if (nm == "bits" || nm == "bitvector")
                    && matches!(a.first(), Some(TypArg::Expr(Expr::Lit(_) | Expr::Id(_)))) =>
            {
                let r = r.clone();
                self.type_width(&r)
            }
            Typ::Id(_) => {
                let r = r.clone();
                self.type_width(&r)
            }
            _ => None,
        }
    }

    fn field(&mut self, base: &V, f: &str) -> R<V> {
        match base {
            V::Struct(_, fs) => fs
                .iter()
                .find(|(n, _)| n == f)
                .map(|(_, v)| v.clone())
                .ok_or_else(|| err(format!("no field {f}"))),
            V::Bf(ty, bits) => {
                if f == "bits" {
                    return Ok((**bits).clone());
                }
                let (hi, lo) = self.bf_field(ty, f)?;
                let bits = (**bits).clone();
                self.extract(&bits, &V::Int(i128::from(lo)), hi - lo + 1)
            }
            _ => fail(format!("field {f} of {base:?}")),
        }
    }

    fn bf_field(&self, ty: &str, f: &str) -> R<(u32, u32)> {
        self.m
            .bitfields
            .get(ty)
            .and_then(|(_, fs)| fs.get(f).copied())
            .ok_or_else(|| err(format!("no bitfield {ty}.{f}")))
    }

    fn slice_width(&mut self, hi: &Expr, lo: &Expr) -> R<u32> {
        let d = Expr::Binop("-".into(), Box::new(hi.clone()), Box::new(lo.clone()));
        let save = self.out.len();
        let v = self.eval(&d, None)?;
        if let V::Int(x) = v {
            self.out.truncate(save);
            return Ok((x + 1) as u32);
        }
        if let Expr::Binop(o, x, y) = hi
            && o == "+"
            && x.as_ref() == lo
            && let V::Int(y) = self.eval(y, None)?
        {
            self.out.truncate(save);
            return Ok((y + 1) as u32);
        }
        if let (Expr::Binop(o, a, b), _) = (hi, lo)
            && o == "-"
            && let Expr::Binop(p, x, y) = a.as_ref()
            && p == "+"
            && x.as_ref() == lo
        {
            let y = self.eval(y, None)?;
            let b = self.eval(b, None)?;
            if let (V::Int(y), V::Int(b)) = (y, b) {
                return Ok((y - b + 1) as u32);
            }
        }
        fail("symbolic slice width")
    }

    /// The value of a concrete integer, or a split request.
    pub fn cint(&self, v: &V) -> R<i128> {
        match v {
            V::Int(i) => Ok(*i),
            V::S(K::Int, _, d) if *d != 0 => Err(E::Split(*d)),
            _ => fail(format!("not a concrete int: {v:?}")),
        }
    }

    fn cbool(&mut self, v: &V) -> R<bool> {
        match self.truth(v)? {
            V::Bool(b) => Ok(b),
            V::S(_, _, d) if d != 0 => Err(E::Split(d)),
            v => fail(format!("not a concrete bool: {v:?}")),
        }
    }

    fn stmt(&mut self, s: &Stmt) -> R<V> {
        match s {
            Stmt::Expr(e) => self.eval(e, None),
            Stmt::Let(p, e) => {
                let hint = self.pat_hint(p);
                let v = self.eval(e, hint)?;
                self.bind_pat(p, v)?;
                Ok(V::Unit)
            }
            Stmt::Decl(lhs, t, e) => {
                let w = self.type_width(t);
                let mut v = self.eval(e, w)?;
                if let V::Undef(_) = v {
                    v = self.undef_of(t, w);
                }
                match lhs {
                    Expr::Id(n) => self.bind(n, v),
                    _ => self.assign(lhs, v)?,
                }
                Ok(V::Unit)
            }
            Stmt::Assign(lhs, e) => {
                let hint = self.lexp_hint(lhs);
                self.undef_target = match (lhs, e) {
                    (Expr::Id(n), Expr::Undefined) => Some(n.clone()),
                    _ => None,
                };
                let v = self.eval(e, hint);
                self.undef_target = None;
                let v = v?;
                self.assign(lhs, v)?;
                Ok(V::Unit)
            }
        }
    }

    fn undef_of(&mut self, t: &Typ, w: Option<u32>) -> V {
        if w.is_some() {
            return V::Undef(w);
        }
        if let Typ::Id(n) = t {
            if let Some(fields) = self.m.structs.get(n) {
                let mut f = Vec::new();
                for (k, ft) in fields.clone() {
                    let t = self.m.parse_typ(&ft).unwrap_or(Typ::Id("?".into()));
                    let w = self.type_width(&t);
                    f.push((k, self.undef_of(&t, w)));
                }
                return V::Struct(n.as_str().into(), Rc::new(f));
            }
            if let Some((bw, _)) = self.m.bitfields.get(n) {
                return V::Bf(n.as_str().into(), Box::new(V::Bits(*bw, 0)));
            }
            if n == "bool" {
                return V::Bool(false);
            }
            if n == "int" || n == "integer" || n == "nat" {
                return V::Int(0);
            }
        }
        V::Undef(None)
    }

    /// The width of a bits type, when concrete.
    pub fn type_width(&mut self, t: &Typ) -> Option<u32> {
        match t {
            Typ::App(n, args) if n == "bits" || n == "bitvector" => {
                if let Some(TypArg::Expr(e)) = args.first() {
                    let save = self.out.len();
                    let r = self.eval(e, None);
                    match r {
                        Ok(V::Int(w)) => {
                            self.out.truncate(save);
                            Some(w as u32)
                        }
                        _ => {
                            self.out.truncate(save);
                            None
                        }
                    }
                } else {
                    None
                }
            }
            Typ::Id(n) if n == "bit" => Some(1),
            Typ::Id(n) => {
                let txt = self.m.types.get(n)?;
                txt.strip_prefix("bits(")
                    .and_then(|s| s.strip_suffix(')'))
                    .and_then(|s| s.trim().parse().ok())
            }
            _ => None,
        }
    }

    fn pat_hint(&mut self, p: &Pat) -> Option<u32> {
        match p {
            Pat::Typed(_, t) => self.type_width(t),
            _ => None,
        }
    }

    fn lexp_hint(&mut self, l: &Expr) -> Option<u32> {
        if let Expr::Id(n) = l
            && let Some(v) = self.locals.get(n)
        {
            return v.width();
        }
        if let Expr::Id(n) = l
            && let Some((ty, _)) = self.m.registers.get(n)
        {
            let ty = ty.clone();
            if let Ok(t) = self.m.parse_typ(&ty) {
                if let Some(w) = self.type_width(&t) {
                    return Some(w);
                }
                if let Typ::App(o, a) = &t
                    && o == "option"
                {
                    let inner = match a.first() {
                        Some(TypArg::Typ(t)) => t.clone(),
                        Some(TypArg::Expr(Expr::Id(n))) => Typ::Id(n.clone()),
                        _ => return None,
                    };
                    return self.type_width(&inner);
                }
            }
            if let Some((w, _)) = self.m.bitfields.get(ty.trim()) {
                return Some(*w);
            }
        }
        if let Expr::Call(f, args) = l {
            return self
                .arg_hints(f, args.len() + 1)
                .get(args.len())
                .copied()
                .flatten();
        }
        if let Expr::Field(b, f) = l
            && let Expr::Id(r) = b.as_ref()
            && let Some((ty, _)) = self.m.registers.get(r)
            && let Some((_, fs)) = self.m.bitfields.get(ty.trim())
            && let Some((hi, lo)) = fs.get(f)
        {
            return Some(hi - lo + 1);
        }
        if let Expr::Slice(_, hi, lo) = l
            && let (Expr::Lit(Lit::Int(hi)), Expr::Lit(Lit::Int(lo))) = (hi.as_ref(), lo.as_ref())
            && hi >= lo
        {
            return u32::try_from(hi - lo + 1).ok();
        }
        None
    }

    fn bind_pat(&mut self, p: &Pat, v: V) -> R<()> {
        match p {
            Pat::Id(n) => {
                self.bind(n, v);
                Ok(())
            }
            Pat::Wild => Ok(()),
            Pat::Typed(q, t) => {
                let w = self.type_width(t);
                let v = if let V::Undef(_) = v {
                    self.undef_of(t, w)
                } else {
                    v
                };
                self.bind_pat(q, v)
            }
            Pat::Tuple(ps) => {
                let V::Tuple(vs) = v else {
                    return fail(format!("tuple pattern on {v:?}"));
                };
                for (q, x) in ps.iter().zip(vs.iter()) {
                    self.bind_pat(q, x.clone())?;
                }
                Ok(())
            }
            Pat::As(q, n) => {
                self.bind_pat(q, v.clone())?;
                self.bind(n, v);
                Ok(())
            }
            _ => fail(format!("bind pattern {p:?}")),
        }
    }

    fn assign(&mut self, l: &Expr, v: V) -> R<()> {
        match l {
            Expr::Id(n) => self.assign_name(n, v),
            Expr::Typed(x, _) => self.assign(x, v),
            Expr::Tuple(xs) => {
                let V::Tuple(vs) = v else {
                    return fail("tuple assign");
                };
                for (q, x) in xs.iter().zip(vs.iter()) {
                    self.assign(q, x.clone())?;
                }
                Ok(())
            }
            Expr::Binop(op, _, _) if op == "@" => {
                let mut parts = Vec::new();
                flatten_concat(l, &mut parts);
                let mut ws = Vec::new();
                for p in &parts {
                    let w = if let Expr::Field(b, f) = p
                        && let Some(w) = C::field_width(b, f)
                    {
                        w
                    } else {
                        let save = self.out.len();
                        let cur = self.eval(p, None)?;
                        self.out.truncate(save);
                        cur.width().ok_or_else(|| err("concat assign width"))?
                    };
                    ws.push(w);
                }
                let mut pos: u32 = ws.iter().sum();
                for (p, w) in parts.iter().zip(ws) {
                    pos -= w;
                    let x = self.extract(&v, &V::Int(i128::from(pos)), w)?;
                    self.assign(p, x)?;
                }
                Ok(())
            }
            Expr::Field(b, f) => {
                if let Some(r) = C::assign_field(self, b, f, &v) {
                    return r;
                }
                let base = self.eval(b, None)?;
                let nb = match base {
                    V::Struct(t, fs) => {
                        let mut fs = (*fs).clone();
                        match fs.iter_mut().find(|(n, _)| n == f) {
                            Some(s) => s.1 = v,
                            None => fs.push((f.clone(), v)),
                        }
                        V::Struct(t, Rc::new(fs))
                    }
                    V::Bf(t, bits) => {
                        if f == "bits" {
                            V::Bf(t, Box::new(v))
                        } else {
                            let (hi, lo) = self.bf_field(&t, f)?;
                            let nb = self.set_slice(&bits, hi, lo, &v)?;
                            V::Bf(t, Box::new(nb))
                        }
                    }
                    _ => return fail(format!("field assign on {base:?}")),
                };
                self.assign(b, nb)
            }
            Expr::Index(b, i) => {
                if let Some(r) = C::assign_index(self, b, i, &v) {
                    return r;
                }
                let base = self.eval(b, None)?;
                if let V::Bf(t, bits) = &base
                    && let Expr::Id(f) = i.as_ref()
                    && let Ok((hi, lo)) = self.bf_field(t, f)
                {
                    let nb = self.set_slice(bits, hi, lo, &v)?;
                    return self.assign(b, V::Bf(t.clone(), Box::new(nb)));
                }
                let iv = self.eval(i, None)?;
                if let V::Tuple(xs) = &base {
                    let k = self.cint(&iv)?;
                    if !(0..xs.len() as i128).contains(&k) {
                        return fail("vector index");
                    }
                    let mut xs = xs.to_vec();
                    xs[k as usize] = v;
                    return self.assign(b, V::tuple(xs));
                }
                if !iv.is_concrete()
                    && iv.deps() == 0
                    && let Some(bw) = base.width()
                    && bw <= 128
                {
                    // A bit at a run-time index: clear it and OR the new
                    // bit in, shifted there.
                    let one = V::Bits(bw, 1);
                    let at = self.shift(&one, &iv, "shl")?;
                    let keep = self.bits_not(&at)?;
                    let base = self.defd(&base);
                    let cleared = self.bits_op(BOp::And, &base, &keep)?;
                    let bit = self.bitify(&v)?;
                    let bit = self.extend(&bit, bw, false)?;
                    let bit = self.shift(&bit, &iv, "shl")?;
                    let nb = self.bits_op(BOp::Or, &cleared, &bit)?;
                    return self.assign(b, nb);
                }
                let i = self.cint(&iv)? as u32;
                let nb = self.set_slice(&base, i, i, &v)?;
                self.assign(b, nb)
            }
            Expr::Slice(b, hi, lo) => {
                let base = self.eval(b, None)?;
                let h = self.eval(hi, None)?;
                let lw = self.eval(lo, None)?;
                let (h, lw) = (self.cint(&h)? as u32, self.cint(&lw)? as u32);
                let nb = self.set_slice(&base, h, lw, &v)?;
                self.assign(b, nb)
            }
            Expr::Call(f, args) => {
                let mut vs = Vec::new();
                for a in args {
                    vs.push(self.eval(a, None)?);
                }
                vs.push(v);
                self.call(f, vs, None)?;
                Ok(())
            }
            _ => fail(format!("assign to {l:?}")),
        }
    }

    /// `base` with bits `hi .. lo` replaced by `v`.
    pub fn set_slice(&mut self, base: &V, hi: u32, lo: u32, v: &V) -> R<V> {
        let base = self.defd(base);
        let v = self.bitify(v)?;
        let bw = base.width().ok_or_else(|| err("set_slice base"))?;
        if hi < lo || hi >= bw {
            return fail("set_slice range");
        }
        let w = hi - lo + 1;
        let v = if v.width() == Some(w) {
            v
        } else {
            self.extract(&v, &V::Int(0), w)?
        };
        let mut out: Option<V> = None;
        if hi + 1 < bw {
            out = Some(self.extract(&base, &V::Int(i128::from(hi + 1)), bw - hi - 1)?);
        }
        out = Some(match out {
            None => v,
            Some(o) => self.concat(&o, &v)?,
        });
        if lo > 0 {
            let low = self.extract(&base, &V::Int(0), lo)?;
            out = Some(self.concat(out.as_ref().expect("set"), &low)?);
        }
        Ok(out.expect("set"))
    }

    fn match_arms(&mut self, v: &V, arms: &[Arm], hint: Option<u32>) -> R<V> {
        let Some((arm, rest)) = arms.split_first() else {
            if v.is_concrete() && v.deps() == 0 {
                return fail(format!("match failure on {v:?}"));
            }
            self.guard = Guard::never();
            return Ok(V::Undef(None));
        };
        self.push();
        let r = (|| {
            let mut c = self.pat_cond(&arm.pat, v)?;
            if c != V::Bool(false)
                && let Some(g) = &arm.guard
            {
                let gv = self.eval(g, None)?;
                c = self.and(&c, &gv)?;
            }
            match c {
                V::Bool(true) => self.eval(&arm.body, hint),
                V::Bool(false) => {
                    self.pop();
                    self.push();
                    self.match_arms(v, rest, hint)
                }
                _ => {
                    let refine = match (&self.refine, &arm.pat) {
                        (Some(n), Pat::Lit(l)) if arm.guard.is_none() => {
                            let lv = lit(l);
                            let lv = match (&lv, v.kind()) {
                                (V::Int(_), Kind::Int) | (V::Bits(..), Kind::Bits) => Some(lv),
                                _ => None,
                            };
                            lv.map(|x| (n.clone(), x))
                        }
                        _ => None,
                    };
                    self.run_branch(
                        &c,
                        &mut |g| {
                            if let Some((n, x)) = &refine {
                                g.push();
                                g.bind(n, x.clone());
                                let r = g.eval(&arm.body, hint);
                                g.pop();
                                return r;
                            }
                            g.eval(&arm.body, hint)
                        },
                        &mut |g| g.match_arms(v, rest, hint),
                    )
                }
            }
        })();
        self.pop();
        r
    }

    fn pat_cond(&mut self, p: &Pat, v: &V) -> R<V> {
        match p {
            Pat::Wild => Ok(V::Bool(true)),
            Pat::Id(n) => {
                if let Some((ty, i)) = self.m.enum_of.get(n) {
                    let e = V::Enum(ty.as_str().into(), *i);
                    return self.cmp(Cmp::Eq, v, &e);
                }
                self.bind(n, v.clone());
                Ok(V::Bool(true))
            }
            Pat::Lit(l) => {
                let l = lit(l);
                if l == V::Unit {
                    return Ok(V::Bool(true));
                }
                if let V::Undef(_) = v {
                    return Ok(V::Bool(false));
                }
                if let (V::Bits(w, x), V::S(_, _, deps)) = (&l, v)
                    && *w > 1
                    && deps.count_ones() < *w
                    && v.width() == Some(*w)
                {
                    // A value with fewer unknown word bits than its width
                    // (a decode clause written as one binary literal):
                    // bit by bit, so the bits known while generating fold.
                    // Kept only when the compare folds to a constant; the
                    // lines of a partial fold are dropped again.
                    let (mark, n, slices) = (self.out.len(), self.n, self.slices.clone());
                    let mut c = V::Bool(true);
                    for i in 0..*w {
                        let bit = self.extract(v, &V::Int(i128::from(i)), 1)?;
                        let d = self.cmp(Cmp::Eq, &bit, &V::Bits(1, x >> i & 1))?;
                        c = self.and(&c, &d)?;
                        if c == V::Bool(false) {
                            break;
                        }
                    }
                    self.out.truncate(mark);
                    self.n = n;
                    self.slices = slices;
                    if let V::Bool(_) = c {
                        return Ok(c);
                    }
                }
                let (a, b) = match (&l, v.kind()) {
                    (V::Bits(1, x), Kind::Bool) => (V::Bool(*x == 1), v.clone()),
                    _ => (l.clone(), v.clone()),
                };
                self.cmp(Cmp::Eq, &b, &a)
            }
            Pat::Typed(q, _) => self.pat_cond(q, v),
            Pat::As(q, n) => {
                let c = self.pat_cond(q, v)?;
                self.bind(n, v.clone());
                Ok(c)
            }
            Pat::Tuple(ps) => {
                let V::Tuple(vs) = v else {
                    return fail("tuple pattern");
                };
                let mut c = V::Bool(true);
                for (q, x) in ps.iter().zip(vs.iter()) {
                    let d = self.pat_cond(q, x)?;
                    c = self.and(&c, &d)?;
                }
                Ok(c)
            }
            Pat::Vec(ps) => {
                let w = v.width().ok_or_else(|| err("vector pattern width"))?;
                if ps.len() as u32 != w {
                    return fail("vector pattern width");
                }
                let mut c = V::Bool(true);
                for (i, q) in ps.iter().enumerate() {
                    if *q == Pat::Wild {
                        continue;
                    }
                    let bit = self.extract(v, &V::Int(i128::from(w - 1 - i as u32)), 1)?;
                    let d = self.pat_cond(q, &bit)?;
                    c = self.and(&c, &d)?;
                    if c == V::Bool(false) {
                        return Ok(c);
                    }
                }
                Ok(c)
            }
            Pat::Concat(ps) => {
                let w = v.width().ok_or_else(|| err("concat pattern width"))?;
                let mut ws: Vec<Option<u32>> = Vec::new();
                for q in ps {
                    ws.push(self.pat_width(q));
                }
                let unk: Vec<usize> = (0..ws.len()).filter(|i| ws[*i].is_none()).collect();
                if unk.len() > 1 {
                    return fail("concat pattern widths");
                }
                if let Some(i) = unk.first() {
                    let known: u32 = ws.iter().flatten().sum();
                    ws[*i] = Some(w - known);
                }
                let mut pos = w;
                let mut c = V::Bool(true);
                for (q, qw) in ps.iter().zip(ws) {
                    let qw = qw.expect("width");
                    pos -= qw;
                    let x = self.extract(v, &V::Int(i128::from(pos)), qw)?;
                    let d = self.pat_cond(q, &x)?;
                    c = self.and(&c, &d)?;
                    if c == V::Bool(false) {
                        return Ok(c);
                    }
                }
                Ok(c)
            }
            Pat::App(n, args) => {
                if let V::Union(c, arg) = v {
                    if c.as_ref() != n {
                        return Ok(V::Bool(false));
                    }
                    return match args.len() {
                        0 => Ok(V::Bool(true)),
                        1 => self.pat_cond(&args[0], arg),
                        _ => self.pat_cond(&Pat::Tuple(args.clone()), arg),
                    };
                }
                fail(format!("constructor pattern on {v:?}"))
            }
        }
    }

    fn pat_width(&mut self, q: &Pat) -> Option<u32> {
        match q {
            Pat::Vec(ps) => Some(ps.len() as u32),
            Pat::Lit(Lit::Bits { width, .. }) => Some(*width),
            Pat::Typed(_, t) => self.type_width(t),
            Pat::As(q, _) => self.pat_width(q),
            _ => None,
        }
    }

    fn binop(&mut self, op: &str, a: &Expr, b: &Expr, hint: Option<u32>) -> R<V> {
        match op {
            "&" | "|" => {
                let save = self.out.len();
                let x = match self.eval(a, hint) {
                    // `zero_extend(x) | 0x1`: the left operand's width is
                    // the right one's.
                    Err(E::Fail(_))
                        if hint.is_none()
                            && matches!(a, Expr::Call(f, _) if f == "zero_extend" || f == "sign_extend") =>
                    {
                        self.out.truncate(save);
                        let y = self.eval(b, None)?;
                        let x = self.eval(a, y.width())?;
                        let o = if op == "&" { BOp::And } else { BOp::Or };
                        return self.bits_op(o, &x, &y);
                    }
                    r => r?,
                };
                if x.kind() == Kind::Bits && x.width() != Some(1) || matches!(x, V::Bits(..)) {
                    let y = self.eval(b, x.width())?;
                    if y.kind() == Kind::Bits || x.width() != Some(1) {
                        let o = if op == "&" { BOp::And } else { BOp::Or };
                        return self.bits_op(o, &x, &y);
                    }
                }
                let xb = self.truth(&x)?;
                if op == "&" && xb == V::Bool(false) {
                    return Ok(V::Bool(false));
                }
                if op == "|" && xb == V::Bool(true) {
                    return Ok(V::Bool(true));
                }
                let y = self.eval(b, None)?;
                if op == "&" {
                    self.and(&xb, &y)
                } else {
                    self.or(&xb, &y)
                }
            }
            "-->" => {
                let x = self.eval(a, None)?;
                let x = self.truth(&x)?;
                if x == V::Bool(false) {
                    return Ok(V::Bool(true));
                }
                let nx = self.not(&x)?;
                let y = self.eval(b, None)?;
                self.or(&nx, &y)
            }
            _ => {
                // Sail infers the width of an implicit-width operand
                // (`sign_extend(x) + y`) from the other one: the hint goes
                // to both sides of an operator whose operands share the
                // result's width, and the first operand's width to the
                // second; when the first needs the second's, the second is
                // evaluated first.
                let same = matches!(op, "+" | "-" | "&" | "|" | "^");
                let cmpish = !same && op != "@" && !op.starts_with('*') && op != "^^";
                let ha = if same { hint } else { None };
                if !same && !cmpish {
                    let ha = if matches!(op, "<<" | ">>" | ">>_s") {
                        hint
                    } else {
                        None
                    };
                    let x = self.eval(a, ha)?;
                    let y = self.eval(b, None)?;
                    return self.call(&format!("op{op}"), vec![x, y], hint);
                }
                let mark = self.out.len();
                let (x, y) = match self.eval(a, ha) {
                    Ok(x) => {
                        let hb = if same { hint.or(x.width()) } else { x.width() };
                        let y = self.eval(b, hb)?;
                        (x, y)
                    }
                    Err(E::Fail(_)) | Err(E::NoMatch) => {
                        self.out.truncate(mark);
                        let hb = if same { hint } else { None };
                        let y = self.eval(b, hb)?;
                        let x = self.eval(a, y.width())?;
                        (x, y)
                    }
                    Err(e) => return Err(e),
                };
                self.call(
                    &format!("op{op}"),
                    vec![x, y],
                    if same { hint } else { None },
                )
            }
        }
    }

    /// Calls a function, an overload, a builtin or a cut intrinsic.
    pub fn call(&mut self, name: &str, args: Vec<V>, hint: Option<u32>) -> R<V> {
        if self.guard.dead {
            return Ok(V::Undef(None));
        }
        if let Some(r) = C::cut(self, name, &args, hint)? {
            return Ok(r);
        }
        if let Some(t) = name.strip_prefix("Mk_")
            && self.m.bitfields.contains_key(t)
            && !self.m.funcs.contains_key(name)
        {
            return Ok(V::Bf(t.into(), Box::new(args[0].clone())));
        }
        if name == "op^" && args.len() == 2 && args.iter().all(|a| a.kind() == Kind::Bool) {
            return self.cmp(Cmp::Ne, &args[0], &args[1]);
        }
        if name == "op^" && args.len() == 2 {
            if let (V::Int(a), V::Int(b)) = (&args[0], &args[1]) {
                return Ok(V::Int(a.pow(*b as u32)));
            }
            if args[0] == V::Int(2) {
                return self.builtin("pow2", &args[1..], hint)?.ok_or(E::NoMatch);
            }
        }
        if self.m.unions.contains_key(name) && !self.m.funcs.contains_key(name) {
            let a = if args.len() == 1 {
                args[0].clone()
            } else {
                V::tuple(args)
            };
            return Ok(V::Union(name.into(), Box::new(a)));
        }
        if let Some(cands) = self.m.overloads.get(name) {
            for c in cands.clone() {
                match self.try_call(&c, &args, hint, false) {
                    Err(E::NoMatch) => continue,
                    r => return r,
                }
            }
            let ks: Vec<Kind> = args.iter().map(V::kind).collect();
            return fail(format!("no overload of {name} for {ks:?}"));
        }
        self.try_call(name, &args, hint, true)
    }

    fn try_call(&mut self, name: &str, args: &[V], hint: Option<u32>, force: bool) -> R<V> {
        if self.m.overloads.contains_key(name)
            && !self.m.funcs.contains_key(name)
            && !self.m.vals.contains_key(name)
        {
            return match self.call(name, args.to_vec(), hint) {
                Err(E::Fail(m)) if m.starts_with("no overload") => Err(E::NoMatch),
                r => r,
            };
        }
        let sig = self.m.sig(name);
        let mut args = args.to_vec();
        let mut tyvars: HashMap<String, V> = HashMap::new();
        let mut ext: Option<String> = None;
        if let Some(s) = &sig {
            ext = s.extern_.clone();
            if let Some((ptys, _)) = &s.fun {
                match self.match_sig(ptys, &args, hint) {
                    Some((a, tv)) => {
                        args = a;
                        tyvars = tv;
                    }
                    None => {
                        if force {
                            let ks: Vec<Kind> = args.iter().map(V::kind).collect();
                            return fail(format!("signature mismatch {name} {ks:?}"));
                        }
                        return Err(E::NoMatch);
                    }
                }
            }
        }
        if let Some(r) = C::cut_resolved(self, name, &args, hint)? {
            return Ok(r);
        }
        if let Some(r) = self.builtin(name, &args, hint)? {
            return Ok(r);
        }
        if let Some(x) = &ext
            && !self.m.has_func(name)
        {
            for c in extern_names(x) {
                if let Some(r) = self.builtin(&c, &args, hint)? {
                    return Ok(r);
                }
            }
            return fail(format!("missing builtin {name} ({x})"));
        }
        if !self.m.has_func(name) {
            if !force {
                return Err(E::NoMatch);
            }
            return fail(format!("no definition for {name}"));
        }
        if C::outline(name)
            && let Some(v) = crate::outline::call(self, name, &args, hint)?
        {
            return Ok(v);
        }
        if let [a] = args.as_slice()
            && let Some(back) = self.m.mapping_backwards(name, a.kind() == Kind::Bits)
        {
            return self.invoke(&back, args, tyvars);
        }
        self.invoke(name, args, tyvars)
    }

    /// Runs the function `name` on `args` as [`Gen::call`] does once the
    /// call is resolved, without outlining it again.
    pub(crate) fn invoke_plain(&mut self, name: &str, args: Vec<V>) -> R<V> {
        self.invoke(name, args, HashMap::new())
    }

    /// Writes the iterations `from` through `to` (by `step`, in `dir`) of a
    /// `foreach` as one Rust loop, when every iteration makes the same
    /// builder calls: the index is a static value, and each local the
    /// body changes (the loop-carried state) is dynamic before and after
    /// the body. The loop is `let mut rlN = v;` for each carried local,
    /// `for sN in ... {`, the body once, `rlN = v;`, `}`; each iteration
    /// makes the builder calls the unrolled iteration makes. Gives `false`
    /// and leaves the run as it was when the body does not fit: the caller
    /// then writes the next iteration inline and tries again from the one
    /// after.
    fn roll_loop(
        &mut self,
        var: &str,
        from: i128,
        dir: Dir,
        to: i128,
        step: i128,
        body: &Expr,
    ) -> R<bool> {
        let count = match dir {
            Dir::Up => (to - from) / step + 1,
            Dir::Down => (from - to) / step + 1,
        };
        if count < 2 || self.guard.s.is_some() || self.guard.d.is_some() || step < 1 {
            return Ok(false);
        }
        let saved = (
            self.out.len(),
            self.n,
            self.locals.clone(),
            self.scopes.clone(),
            self.regs.clone(),
            self.used_cut.clone(),
            self.frames.clone(),
            self.guard.clone(),
            self.slices.clone(),
        );
        type Snap = (
            usize,
            usize,
            HashMap<String, V>,
            Vec<Vec<(String, Option<V>)>>,
            HashMap<String, V>,
            BTreeSet<&'static str>,
            Vec<Vec<(Guard, V)>>,
            Guard,
            HashMap<Rc<str>, (u32, u32)>,
        );
        let restore = |g: &mut Self, s: &Snap| {
            g.out.truncate(s.0);
            g.n = s.1;
            g.locals = s.2.clone();
            g.scopes = s.3.clone();
            g.regs = s.4.clone();
            g.used_cut = s.5.clone();
            g.frames = s.6.clone();
            g.guard = s.7.clone();
            g.slices = s.8.clone();
        };
        // A trial iteration names the locals the body changes.
        let ix: Rc<str> = format!("s{}", self.fresh()).into();
        self.push();
        self.bind(var, V::S(K::Int, ix.clone(), 0));
        let r = self.eval(body, None);
        self.pop();
        let mut carried: Vec<(String, K)> = Vec::new();
        let mut fits = r.is_ok() && self.frames == saved.6 && self.regs == saved.4;
        if fits {
            for (name, after) in &self.locals {
                let before = saved.2.get(name);
                if before == Some(after) {
                    continue;
                }
                match (before, after) {
                    (Some(V::D(k0, _)), V::D(k1, _)) if k0 == k1 => {
                        carried.push((name.clone(), *k0));
                    }
                    _ => fits = false,
                }
            }
            fits &= self.locals.len() == saved.2.len();
        }
        restore(self, &saved);
        if !fits || carried.is_empty() {
            return Ok(false);
        }
        carried.sort_by(|a, b| a.0.cmp(&b.0));
        // The loop itself.
        let mut names = Vec::new();
        for (name, k) in &carried {
            let cur = match self.locals.get(name) {
                Some(V::D(_, n)) => n.clone(),
                _ => return Ok(false),
            };
            let rl: Rc<str> = format!("rl{}", self.fresh()).into();
            self.line(format!("let mut {rl} = {cur};"));
            self.locals.insert(name.clone(), V::D(*k, rl.clone()));
            names.push(rl);
        }
        let ix: Rc<str> = format!("s{}", self.fresh()).into();
        let range = match dir {
            Dir::Up => format!("({from}i128..={to}i128)"),
            Dir::Down => format!("({to}i128..={from}i128).rev()"),
        };
        let range = if step == 1 {
            range
        } else {
            format!("{range}.step_by({step})")
        };
        self.line(format!("for {ix} in {range} {{"));
        self.push();
        self.bind(var, V::S(K::Int, ix, 0));
        let r = self.eval(body, None);
        self.pop();
        let mut ok = r.is_ok() && self.frames == saved.6 && self.regs == saved.4;
        let mut ends = Vec::new();
        for ((name, k), rl) in carried.iter().zip(&names) {
            match self.locals.get(name) {
                Some(V::D(k1, v)) if k1 == k => ends.push(format!("{rl} = {v};")),
                _ => ok = false,
            }
        }
        if !ok {
            restore(self, &saved);
            return Ok(false);
        }
        for e in ends {
            self.line(e);
        }
        self.line("}".into());
        for ((name, k), rl) in carried.iter().zip(names) {
            self.locals.insert(name.clone(), V::D(*k, rl));
        }
        Ok(true)
    }

    /// Whether this run read or wrote a register, or used a cut function.
    pub(crate) fn touched_state(&self) -> bool {
        !self.regs.is_empty() || !self.used_cut.is_empty()
    }

    fn match_sig(
        &mut self,
        ptys: &[Typ],
        args: &[V],
        hint: Option<u32>,
    ) -> Option<(Vec<V>, HashMap<String, V>)> {
        let mut tv = HashMap::new();
        let nimpl = ptys.iter().filter(|t| is_implicit(t)).count();
        if ptys.len() == 1 && ptys[0] == Typ::Id("unit".into()) && args.is_empty() {
            return Some((Vec::new(), tv));
        }
        let mut args = args.to_vec();
        if args.is_empty()
            && ptys.iter().filter(|t| !is_implicit(t)).count() == 1
            && ptys.iter().any(|t| *t == Typ::Id("unit".into()))
        {
            args.push(V::Unit);
        }
        if args.len() != ptys.len() {
            if args.len() + nimpl == ptys.len() && nimpl == 1 {
                let i = ptys.iter().position(is_implicit)?;
                let h = match hint {
                    Some(h) => h,
                    None => implicit_from_args(ptys, i, &args)?,
                };
                args.insert(i, V::Int(i128::from(h)));
            } else {
                return None;
            }
        }
        for (t, a) in ptys.iter().zip(args.iter()) {
            if !self.unify(t, a, &mut tv) {
                return None;
            }
        }
        Some((args, tv))
    }

    fn unify(&self, t: &Typ, a: &V, tv: &mut HashMap<String, V>) -> bool {
        let k = a.kind();
        if k == Kind::Undef {
            return true;
        }
        match t {
            Typ::Tuple(_) => k == Kind::Tuple,
            Typ::Set => k == Kind::Int,
            Typ::Id(n) => {
                if n.starts_with('\'') {
                    return true;
                }
                match n.as_str() {
                    "int" | "nat" => k == Kind::Int,
                    "bool" => k == Kind::Bool,
                    "real" => false,
                    "string" => k == Kind::Str,
                    "unit" => k == Kind::Unit,
                    "bit" => k == Kind::Bits && a.width() == Some(1),
                    _ => {
                        if self.m.enums.contains_key(n) {
                            return k == Kind::Enum(n.as_str().into());
                        }
                        if self.m.structs.contains_key(n) {
                            return k == Kind::Struct(n.as_str().into());
                        }
                        if self.m.bitfields.contains_key(n) {
                            return k == Kind::Bf(n.as_str().into());
                        }
                        if let Some(txt) = self.m.types.get(n) {
                            if txt.starts_with("bits") || txt.starts_with("bitvector") {
                                return k == Kind::Bits;
                            }
                            if txt.starts_with("int")
                                || txt.starts_with("range")
                                || txt.starts_with('{')
                            {
                                return k == Kind::Int;
                            }
                            return true;
                        }
                        if self.m.unions.values().any(|u| u == n) {
                            return k == Kind::Union;
                        }
                        true
                    }
                }
            }
            Typ::App(n, args) => match n.as_str() {
                "bits" | "bitvector" => {
                    // a bool where bits(1) goes: Sail's `cast bool_to_bits`
                    if k == Kind::Bool {
                        if let Some(TypArg::Expr(Expr::Id(v))) = args.first()
                            && v.starts_with('\'')
                        {
                            tv.insert(v.clone(), V::Int(1));
                        }
                        return true;
                    }
                    if k != Kind::Bits {
                        return false;
                    }
                    if let Some(TypArg::Expr(Expr::Id(v))) = args.first()
                        && v.starts_with('\'')
                    {
                        let w = V::Int(i128::from(a.width().unwrap_or(0)));
                        if let Some(old) = tv.get(v)
                            && *old != w
                        {
                            return false;
                        }
                        tv.insert(v.clone(), w);
                    }
                    true
                }
                "int" | "atom" | "range" | "implicit" | "nat" => k == Kind::Int,
                "bool" => k == Kind::Bool,
                "vector" => k == Kind::Bits,
                "option" => k == Kind::Union,
                _ => true,
            },
            Typ::Fun(..) => false,
        }
    }

    fn invoke(&mut self, name: &str, args: Vec<V>, _tyvars: HashMap<String, V>) -> R<V> {
        if self.m.stubs.contains(name) && !C::stub_ok(name) {
            return fail(format!("calls the stub {name}"));
        }
        let clauses = match self.m.func(name) {
            Some(Ok(c)) => c,
            Some(Err(e)) => return fail(format!("parse {name}: {e}")),
            None => return fail(format!("no function {name}")),
        };
        self.depth += 1;
        if self.depth > 300 {
            return fail("recursion depth");
        }
        let saved_l = std::mem::take(&mut self.locals);
        let saved_s = std::mem::replace(&mut self.scopes, vec![Vec::new()]);
        let g0 = self.guard.clone();
        self.frames.push(Vec::new());
        self.invocations += 1;
        self.calls.push((name.into(), self.invocations));
        let r = self.invoke_body(name, &clauses, &args);
        self.calls.pop();
        let r = match r {
            Err(E::Fail(m)) if TRACE.with(std::cell::Cell::get) => {
                Err(E::Fail(format!("{m} <- {name}")))
            }
            r => r,
        };
        self.frames.pop();
        self.guard = g0;
        self.locals = saved_l;
        self.scopes = saved_s;
        self.depth -= 1;
        r
    }

    fn invoke_body(&mut self, name: &str, clauses: &[crate::ast::Clause], args: &[V]) -> R<V> {
        if let Some(sig) = self.m.sig(name)
            && let Some((ptys, _)) = &sig.fun
        {
            for (t, a) in ptys.iter().zip(args.iter()) {
                if let Typ::App(n, targs) = t
                    && let Some(TypArg::Expr(Expr::Id(v))) = targs.first()
                    && v.starts_with('\'')
                {
                    match n.as_str() {
                        "bits" | "bitvector" => {
                            let w = a.width().unwrap_or(0);
                            self.locals.insert(v.clone(), V::Int(i128::from(w)));
                        }
                        "implicit" if !a.is_concrete() && a.deps() != 0 => {
                            return Err(E::Split(a.deps()));
                        }
                        "int" | "atom" | "implicit" | "bool" => {
                            self.locals.insert(v.clone(), a.clone());
                        }
                        _ => {}
                    }
                }
            }
        }
        let argv = match args.len() {
            0 => V::Unit,
            1 => args[0].clone(),
            _ => V::tuple(args.to_vec()),
        };
        for c in clauses {
            let mut cond = if c.params == Pat::Lit(Lit::Unit) {
                V::Bool(true)
            } else {
                self.pat_cond(&c.params, &argv)?
            };
            if cond != V::Bool(false)
                && let Some(g) = &c.guard
            {
                let gv = self.eval(g, None)?;
                cond = self.and(&cond, &gv)?;
            }
            let rh = self.ret_hint(name);
            let v = match cond {
                V::Bool(false) => {
                    self.locals.retain(|k, _| k.starts_with('\''));
                    continue;
                }
                V::Bool(true) => self.eval(&c.body, rh)?,
                _ => {
                    let rest = &clauses
                        [clauses.iter().position(|x| std::ptr::eq(x, c)).unwrap_or(0) + 1..];
                    self.run_branch(&cond, &mut |g| g.eval(&c.body, rh), &mut |g| {
                        g.clause_chain(rest, &argv, rh)
                    })?
                }
            };
            let rets = self.frames.last().expect("frame").clone();
            if rets.is_empty() {
                return Ok(v);
            }
            let live = !self.guard.dead;
            let (mut acc, rest) = if live {
                (v, &rets[..])
            } else {
                (rets[rets.len() - 1].1.clone(), &rets[..rets.len() - 1])
            };
            for (g, rv) in rest.iter().rev() {
                acc = self.gsel(g, rv, &acc)?;
            }
            return Ok(acc);
        }
        fail(format!("no clause matched for {name}"))
    }
}

impl<C: Cpu> Gen<'_, C> {
    /// The value of the first of `clauses` whose pattern and guard take
    /// `argv`, where the choice is known only at lift or run time: each
    /// clause runs under its condition and the rest under its negation. A
    /// path no clause takes never runs.
    fn clause_chain(
        &mut self,
        clauses: &[crate::ast::Clause],
        argv: &V,
        hint: Option<u32>,
    ) -> R<V> {
        let Some((c, rest)) = clauses.split_first() else {
            self.guard = Guard::never();
            return Ok(V::Undef(None));
        };
        self.push();
        let r = (|| {
            let mut cond = if c.params == Pat::Lit(Lit::Unit) {
                V::Bool(true)
            } else {
                self.pat_cond(&c.params, argv)?
            };
            if cond != V::Bool(false)
                && let Some(g) = &c.guard
            {
                let gv = self.eval(g, None)?;
                cond = self.and(&cond, &gv)?;
            }
            match cond {
                V::Bool(true) => self.eval(&c.body, hint),
                V::Bool(false) => self.clause_chain(rest, argv, hint),
                _ => self.run_branch(&cond, &mut |g| g.eval(&c.body, hint), &mut |g| {
                    g.clause_chain(rest, argv, hint)
                }),
            }
        })();
        self.pop();
        r
    }

    /// Runs one decode clause on the template's word of `word_bits` bits.
    pub fn run_decode(&mut self, c: &crate::ast::Clause, word_bits: u32) -> R<()> {
        self.frames.push(Vec::new());
        let word = V::S(
            K::Bits(word_bits),
            "w".into(),
            !self.known & mask(word_bits) as u64,
        );
        let mut args = C::decode_args(word);
        let argv = match args.len() {
            1 => args.remove(0),
            _ => V::tuple(args),
        };
        let cond = self.pat_cond(&c.params, &argv)?;
        if cond != V::Bool(true) {
            return fail(format!("decode clause pattern is {cond:?}"));
        }
        if let Some(g) = &c.guard {
            let gv = self.eval(g, None)?;
            if !self.cbool(&gv)? {
                return fail("decode clause guard is false");
            }
        }
        self.eval(&c.body, None)?;
        Ok(())
    }
}

fn is_implicit(t: &Typ) -> bool {
    matches!(t, Typ::App(n, _) if n == "implicit")
}

fn flatten_concat(l: &Expr, out: &mut Vec<Expr>) {
    if let Expr::Binop(op, a, b) = l
        && op == "@"
    {
        flatten_concat(a, out);
        flatten_concat(b, out);
        return;
    }
    out.push(l.clone());
}

/// The value of a literal.
pub fn lit(l: &Lit) -> V {
    match l {
        Lit::Unit => V::Unit,
        Lit::Bool(b) => V::Bool(*b),
        Lit::Bit(b) => V::Bits(1, u128::from(*b)),
        Lit::Int(i) => V::Int(*i),
        Lit::Bits { width, value } => V::Bits(*width, *value),
        Lit::Wide(ps) => V::Wide(Rc::new(ps.iter().map(|p| V::Bits(128, *p)).collect())),
        Lit::Real(r) => V::Str(r.as_str().into()),
        Lit::Str(s) => V::Str(s.as_str().into()),
    }
}

/// The length and element width of a register type `vector(N, bits(W))`.
fn vector_of_bits(ty: &str) -> Option<(usize, u32)> {
    let inner = ty.strip_prefix("vector(")?.strip_suffix(')')?;
    let (n, el) = inner.split_once(',')?;
    let w = el.trim().strip_prefix("bits(")?.strip_suffix(')')?;
    Some((n.trim().parse().ok()?, w.trim().parse().ok()?))
}

/// The builtin names an extern declaration names.
pub fn extern_names(ext: &str) -> Vec<String> {
    let mut out = Vec::new();
    let mut rest = ext;
    while let Some(i) = rest.find('"') {
        let after = &rest[i + 1..];
        let Some(j) = after.find('"') else { break };
        out.push(after[..j].to_string());
        rest = &after[j + 1..];
    }
    out
}

impl<C: Cpu> Gen<'_, C> {
    /// Applies the integer operation `op` (used by builtins).
    pub fn iop(&mut self, op: IOp, a: &V, b: &V) -> R<V> {
        self.int_op(op, a, b)
    }
}

/// The width an implicit parameter (position `i` of `ptys`) takes from
/// another argument of type `bits` of the same type variable, as Sail
/// infers it; `args` leave out the implicit one.
fn implicit_from_args(ptys: &[Typ], i: usize, args: &[V]) -> Option<u32> {
    let tv = |t: &Typ| match t {
        Typ::App(_, a) => match a.first() {
            Some(TypArg::Expr(Expr::Id(v))) => Some(v.clone()),
            _ => None,
        },
        _ => None,
    };
    let want = tv(&ptys[i])?;
    ptys.iter()
        .enumerate()
        .filter(|(k, _)| *k != i)
        .zip(args)
        .find_map(|((_, t), a)| match t {
            Typ::App(n, _) if n == "bits" && tv(t).as_ref() == Some(&want) => a.width(),
            _ => None,
        })
}
