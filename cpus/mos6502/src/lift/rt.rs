//! What the generated templates call: the guest state as the instruction
//! sees it while it runs, its bus cycles, its clock and its exit. The
//! hand-written side of the cut line (`cpus/mos6502/gen/src/cut.rs`); it
//! holds no instruction semantics.
//!
//! A template that calls `decide` lifts as more than one block, each named
//! by the outcomes of the decisions on its path (`super::path_addr`). A
//! block runs from the decision that starts it (the instruction's start
//! for the first) to the next decision, whose condition it leaves to run
//! time: when the path not taken makes no bus cycle and no decision of its
//! own, its register writes and clock come under the condition being
//! false and the block exits to the taken path when it is true; otherwise
//! the block ends at the decision and exits to one block for each
//! outcome.

use relift_ir::{BinOp, Builder, Endian, Flow, IoKind, Next, Op, Reg, UnOp, Value, Width};

use super::{JAM, POLL, STP, WAI, path_addr};
use crate::regs;

/// Why a template did not lift: never, as the model throws no exception.
pub type LiftError = core::convert::Infallible;

/// Where a branch goes.
#[derive(Clone, Copy, Debug)]
pub enum Target {
    /// A known address.
    Const(u16),
    /// A computed address.
    Dynamic(Value),
}

/// The kind of a branch.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    /// A jump.
    Jump,
    /// A call returning to the next instruction.
    Call,
    /// A return.
    Return,
}

enum Active {
    Always,
    Never,
    If(Value),
}

/// The guest state of one instruction while its template runs.
pub struct St {
    bytes: [u8; 8],
    pc: u16,
    path: Vec<bool>,
    seen: usize,
    split: bool,
    need_split: bool,
    cond: Option<(Value, Value)>,
    elapsed: u32,
    guarded: Vec<(u32, Value)>,
    cur: Vec<Option<Value>>,
    exit: Option<(Target, Option<Value>, Kind)>,
    jam: bool,
    bad: Option<&'static str>,
    /// The instruction bytes fetched: offset from PC and cycle.
    pub fetches: Vec<(u16, u32)>,
    len: u16,
    looped: bool,
}

/// How an instruction left off.
pub struct Finished {
    /// Where execution goes.
    pub next: Next,
    /// The transfer kind.
    pub flow: Flow,
    /// The instruction length in bytes.
    pub len: u16,
    /// The template made a decision.
    pub decided: bool,
    /// The instruction transfers control (a branch, jump, call, return,
    /// interrupt or JAM), as opposed to a decision about its own cycles.
    pub transfer: bool,
}

/// What `g` is when the block's operations fix it.
fn known(b: &Builder, g: Value) -> Option<bool> {
    match b.op(g)? {
        Op::Const(k) => Some(k.get() & 1 != 0),
        Op::Un(UnOp::Not, x) => known(b, *x).map(|v| !v),
        Op::Bin(BinOp::And, x, y) => match (known(b, *x), known(b, *y)) {
            (Some(false), _) | (_, Some(false)) => Some(false),
            (Some(true), Some(true)) => Some(true),
            _ => None,
        },
        Op::Bin(BinOp::Or, x, y) => match (known(b, *x), known(b, *y)) {
            (Some(true), _) | (_, Some(true)) => Some(true),
            (Some(false), Some(false)) => Some(false),
            _ => None,
        },
        _ => None,
    }
}

impl St {
    /// The state for the block of the instruction `bytes` at `pc` that the
    /// decision outcomes `path` start (none: the instruction's start).
    /// `split` ends the block at its own decision, with one exit for each
    /// outcome.
    pub fn new(bytes: [u8; 8], pc: u16, path: &[bool], split: bool) -> St {
        St {
            bytes,
            pc,
            path: path.to_vec(),
            seen: 0,
            split,
            need_split: false,
            cond: None,
            elapsed: 0,
            guarded: Vec::new(),
            cur: Vec::new(),
            exit: None,
            jam: false,
            bad: None,
            fetches: Vec::new(),
            len: 1,
            looped: false,
        }
    }

    /// The address an interrupt entry returns to.
    pub fn ret(&mut self, b: &mut Builder) -> Value {
        self.get(b, regs::PC)
    }

    /// The instruction's address.
    pub fn pc(&self) -> u128 {
        u128::from(self.pc)
    }

    fn after(&self) -> u64 {
        u64::from(self.pc.wrapping_add(self.len))
    }

    /// The instruction byte at `addr`.
    pub fn fetch(&self, addr: u128) -> u128 {
        let off = (addr as u16).wrapping_sub(self.pc);
        u128::from(self.bytes.get(usize::from(off)).copied().unwrap_or(0))
    }

    /// The instruction byte at `addr` in a live template: the opcode as
    /// lifted, an operand byte read from memory in cycle `k` when the
    /// instruction runs. Live templates are only used without continuations.
    pub fn live(&mut self, b: &mut Builder, addr: u128, k: u32, g: Option<Value>) -> Value {
        let off = (addr as u16).wrapping_sub(self.pc);
        if off == 0 {
            return b.konst(Width::W8, self.fetch(addr));
        }
        let a = b.konst(Width::W16, addr & 0xFFFF);
        let _ = self.bus(b, k, g);
        b.io_load(a, Width::W8, Endian::Little, IoKind::Any)
    }

    /// Records the fetch of the instruction byte at `addr` in cycle `k`.
    pub fn fetched(&mut self, addr: u128, k: u32, g: Option<Value>) {
        if g.is_some() {
            self.bad = Some("an instruction fetch under a run-time condition");
        }
        let off = (addr as u16).wrapping_sub(self.pc);
        self.len = self.len.max(off + 1);
        if self.path.is_empty() {
            self.fetches.push((off, k));
        }
    }

    /// The block has reached the decision that starts it.
    pub fn entered(&self) -> bool {
        self.seen >= self.path.len()
    }

    /// The path not taken of this block's decision needs a block of its
    /// own: it makes a bus cycle, a branch or a decision.
    pub fn need_split(&self) -> bool {
        self.need_split
    }

    fn active(&mut self, b: &Builder, g: Option<Value>) -> Active {
        if !self.entered() || (self.split && self.cond.is_some()) {
            return Active::Never;
        }
        let Some(g) = g else {
            return Active::Always;
        };
        match known(b, g) {
            Some(true) => Active::Always,
            Some(false) => Active::Never,
            None => Active::If(g),
        }
    }

    /// Whether this is the block not taken, after its decision.
    fn after_decision(&self) -> bool {
        self.cond.is_some()
    }

    /// The current value of `r`.
    pub fn get(&mut self, b: &mut Builder, r: Reg) -> Value {
        if let Some(Some(v)) = self.cur.get(r.index()) {
            return *v;
        }
        b.get(r)
    }

    /// Writes `v` to `r`, under the condition `g` when given.
    pub fn set(&mut self, b: &mut Builder, r: Reg, v: Value, g: Option<Value>) {
        let mut v = match self.active(b, g) {
            Active::Always => v,
            Active::Never => return,
            Active::If(g) => {
                let old = self.get(b, r);
                b.select(g, v, old)
            }
        };
        if self.after_decision()
            && let Some((c, _)) = self.cond
        {
            let old = self.get(b, r);
            v = b.select(c, old, v);
        }
        b.set(r, v);
        if self.cur.len() <= r.index() {
            self.cur.resize(r.index() + 1, None);
        }
        self.cur[r.index()] = Some(v);
    }

    fn charge_to(&mut self, b: &mut Builder, k: u32) {
        if k > self.elapsed {
            b.tick(k - self.elapsed);
            self.elapsed = k;
        }
    }

    fn bus(&mut self, b: &mut Builder, k: u32, g: Option<Value>) -> bool {
        if !self.entered() {
            self.elapsed = self.elapsed.max(k);
            return false;
        }
        match self.active(b, g) {
            Active::Always if self.after_decision() => {
                self.need_split = true;
                false
            }
            Active::Always => {
                self.charge_to(b, k);
                true
            }
            Active::Never => false,
            Active::If(_) => {
                self.bad = Some("a bus cycle under a run-time condition");
                false
            }
        }
    }

    /// Reads the byte at `addr` in cycle `k`.
    pub fn read(&mut self, b: &mut Builder, addr: Value, k: u32, g: Option<Value>) -> Value {
        if !self.bus(b, k, g) {
            return b.konst(Width::W8, 0);
        }
        b.io_load(addr, Width::W8, Endian::Little, IoKind::Any)
    }

    /// Reads the instruction byte at `addr` from memory in cycle `k` when
    /// the instruction runs, when `on`, the lift-time condition of the
    /// path the read is on.
    pub fn operand(
        &mut self,
        b: &mut Builder,
        addr: u128,
        k: u32,
        g: Option<Value>,
        on: bool,
    ) -> Value {
        if !on {
            return b.konst(Width::W8, 0);
        }
        let off = (addr as u16).wrapping_sub(self.pc);
        self.len = self.len.max(off + 1);
        let a = b.konst(Width::W16, addr & 0xFFFF);
        self.read(b, a, k, g)
    }

    /// Reads the byte at `addr` in cycle `k` when `on`, the lift-time
    /// condition of the path the read is on.
    pub fn read_if(
        &mut self,
        b: &mut Builder,
        addr: Value,
        k: u32,
        g: Option<Value>,
        on: bool,
    ) -> Value {
        if !on {
            return b.konst(Width::W8, 0);
        }
        self.read(b, addr, k, g)
    }

    /// Writes the byte `v` to `addr` in cycle `k`.
    pub fn write(&mut self, b: &mut Builder, addr: Value, v: Value, k: u32, g: Option<Value>) {
        if self.bus(b, k, g) {
            b.io_store(addr, v, Endian::Little, IoKind::Any);
        }
    }

    /// The instruction takes `n` cycles in all.
    pub fn cycles(&mut self, b: &mut Builder, n: u32, g: Option<Value>) {
        let not_taken = self.cond.map(|(_, n)| n);
        match (self.active(b, g), self.after_decision(), not_taken) {
            (Active::Never, _, _) => {}
            (Active::Always, true, Some(nc)) => self.guarded.push((n, nc)),
            (Active::If(g), true, Some(nc)) => {
                let both = b.and(g, nc);
                self.guarded.push((n, both));
            }
            (Active::Always, _, _) => self.charge_to(b, n),
            (Active::If(g), _, _) => self.guarded.push((n, g)),
        }
    }

    /// A condition the bus cycles depend on. The block not taken goes on
    /// as if it is false; the taken block as if it is true.
    pub fn decide(&mut self, b: &mut Builder, c: Value) -> Value {
        let i = self.seen;
        self.seen += 1;
        if let Some(&o) = self.path.get(i) {
            return b.konst(Width::W1, u128::from(o));
        }
        if self.cond.is_some() {
            if !self.split {
                self.need_split = true;
            }
        } else {
            let nc = b.not(c);
            self.cond = Some((c, nc));
        }
        b.konst(Width::W1, 0)
    }

    /// A decision whose taken path is this block itself, from its start: a
    /// loop (the HuC6280 block transfers). Otherwise as [`St::decide`].
    pub fn decide_loop(&mut self, b: &mut Builder, c: Value) -> Value {
        let fresh = self.seen >= self.path.len() && self.cond.is_none();
        let v = self.decide(b, c);
        if fresh {
            self.looped = true;
        }
        v
    }

    /// The clock has reached cycle `k`: charges up to it here (before the
    /// block's start, only counts it).
    pub fn tick_to(&mut self, b: &mut Builder, k: u32, g: Option<Value>) {
        if !self.entered() {
            self.elapsed = self.elapsed.max(k);
            return;
        }
        if let Active::Always = self.active(b, g)
            && !self.after_decision()
        {
            self.charge_to(b, k);
        }
    }

    /// Records a branch to `t`, taken when `g` is 1 (always without `g`).
    pub fn branch(&mut self, b: &mut Builder, t: Target, k: Kind, g: Option<Value>) {
        match self.active(b, g) {
            Active::Never => {}
            Active::Always if self.after_decision() => self.need_split = true,
            Active::Always => self.exit = Some((t, None, k)),
            Active::If(g) => self.exit = Some((t, Some(g), k)),
        }
    }

    /// `JAM`: the per-CPU layer stops the CPU.
    pub fn jam(&mut self, b: &mut Builder, g: Option<Value>) {
        if let Active::Always = self.active(b, g) {
            b.intrinsic(JAM, &[], None);
            self.jam = true;
        }
    }

    /// WDC `STP`: the per-CPU layer stops the clock until RESET.
    pub fn stop(&mut self, b: &mut Builder, g: Option<Value>) {
        if let Active::Always = self.active(b, g) {
            b.intrinsic(STP, &[], None);
            self.jam = true;
        }
    }

    /// WDC `WAI`: the per-CPU layer waits for an interrupt.
    pub fn wait(&mut self, b: &mut Builder, g: Option<Value>) {
        if let Active::Always = self.active(b, g) {
            b.intrinsic(WAI, &[], None);
        }
    }

    /// CLI, SEI and PLP: the interrupt poll at the end of the instruction
    /// sees `i`, the I flag from before it.
    pub fn poll(&mut self, b: &mut Builder, i: Value, g: Option<Value>) {
        if let Active::Always = self.active(b, g) {
            b.intrinsic(POLL, &[i], None);
        }
    }

    /// Charges the run-time part of the clock and gives the exit.
    ///
    /// # Errors
    ///
    /// The template did something `St` cannot express.
    pub fn finish(mut self, b: &mut Builder) -> Result<Finished, &'static str> {
        if let Some(e) = self.bad {
            return Err(e);
        }
        let at = self.elapsed;
        if self.after_decision() {
            for (n, g) in std::mem::take(&mut self.guarded) {
                if n > at {
                    b.tick_if(g, n - at);
                }
            }
        } else if !self.guarded.is_empty() {
            let base = self.guarded.iter().map(|(n, _)| *n).min().unwrap_or(0);
            self.charge_to(b, base);
            let at = self.elapsed;
            for (n, g) in std::mem::take(&mut self.guarded) {
                if n > at {
                    b.tick_if(g, n - at);
                }
            }
        }
        let after = self.after();
        let fin = |next, flow, s: &St| Finished {
            next,
            flow,
            len: s.len,
            decided: s.cond.is_some(),
            transfer: s.exit.is_some() || s.jam,
        };
        if self.jam {
            return Ok(fin(Next::Const(u64::from(self.pc)), Flow::Jump, &self));
        }
        if let Some((c, _)) = self.cond {
            let mut q = self.path.clone();
            q.push(true);
            let taken = if self.looped {
                path_addr(self.pc, &self.path)
            } else {
                path_addr(self.pc, &q)
            };
            let not_taken = if self.split {
                q.pop();
                q.push(false);
                path_addr(self.pc, &q)
            } else {
                after
            };
            let next = Next::Select {
                cond: c,
                taken,
                not_taken,
            };
            return Ok(fin(next, Flow::Jump, &self));
        }
        let exit = match self.exit {
            Some((Target::Dynamic(v), g, k)) if b.width(v) != b.addr_width() => {
                let w = b.addr_width();
                Some((Target::Dynamic(b.zext(v, w)), g, k))
            }
            e => e,
        };
        let (next, kind) = match exit {
            None => (Next::Const(after), Kind::Jump),
            Some((Target::Const(c), None, k)) => (Next::Const(u64::from(c)), k),
            Some((Target::Dynamic(v), None, k)) => (Next::Dynamic(v), k),
            Some((Target::Const(c), Some(g), k)) => (
                Next::Select {
                    cond: g,
                    taken: u64::from(c),
                    not_taken: after,
                },
                k,
            ),
            Some((Target::Dynamic(v), Some(g), Kind::Jump)) => {
                let w = b.width(v);
                let n = b.konst(w, u128::from(after));
                (Next::Dynamic(b.select(g, v, n)), Kind::Jump)
            }
            Some((Target::Dynamic(_), Some(_), _)) => {
                return Err("a computed call or return under a run-time condition");
            }
        };
        let flow = match kind {
            Kind::Jump => Flow::Jump,
            Kind::Call => Flow::Call { ret: after },
            Kind::Return => Flow::Return,
        };
        Ok(fin(next, flow, &self))
    }
}

/// The low `w` bits of `x` sign-extended to `n` bits.
pub fn sext(x: u128, w: u32, n: u32) -> u128 {
    let s = 128 - w;
    let v = (((x << s) as i128) >> s) as u128;
    if n >= 128 { v } else { v & ((1u128 << n) - 1) }
}
