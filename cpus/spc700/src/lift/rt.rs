//! What the generated templates call: the guest state as the instruction
//! sees it while it runs, its bus cycles, its clock and its exit. The
//! hand-written side of the cut line (`cpus/spc700/gen/src/cut.rs`); it
//! holds no instruction semantics.
//!
//! Each cycle advances the clock by one after its access, so an access
//! sees the cycles before it. Only internal cycles may depend on run-time
//! state (`TickIf`); every memory cycle and every instruction fetch is
//! unconditional, and the fetches come before the first internal cycle
//! that depends on run-time state, so their cycle is known at lift time.

use relift_ir::{BinOp, Builder, Endian, Flow, IoKind, Next, Op, Reg, UnOp, Value, Width};

use super::{IDLE, SLEEP, STOP};

/// Why a template did not lift: never, as the model throws no exception.
pub type LiftError = core::convert::Infallible;

/// Where a branch goes.
#[derive(Clone, Copy, Debug)]
pub enum Target {
    /// A known address.
    Const(u32),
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
    bytes: [u8; 4],
    pc: u16,
    trace: bool,
    cycle: u32,
    dynamic: bool,
    cur: Vec<Option<Value>>,
    exit: Option<(Target, Option<Value>, Kind)>,
    halts: bool,
    bad: Option<&'static str>,
    /// The instruction bytes fetched: offset from PC and cycle.
    pub fetches: Vec<(u16, u32)>,
    /// The dummy reads: offset from PC and cycle.
    pub dummies: Vec<(u16, u32)>,
    len: u16,
}

/// How an instruction left off.
pub struct Finished {
    /// Where execution goes.
    pub next: Next,
    /// The transfer kind.
    pub flow: Flow,
    /// The instruction length in bytes.
    pub len: u16,
    /// The block calls SLEEP or STOP.
    pub halts: bool,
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
    /// The state for the instruction `bytes` at `pc`; `trace` makes every
    /// internal cycle visible as an intrinsic.
    pub fn new(bytes: [u8; 4], pc: u16, trace: bool) -> St {
        St {
            bytes,
            pc,
            trace,
            cycle: 0,
            dynamic: false,
            cur: Vec::new(),
            exit: None,
            halts: false,
            bad: None,
            fetches: Vec::new(),
            dummies: Vec::new(),
            len: 1,
        }
    }

    /// The instruction's address.
    pub fn pc(&self) -> u128 {
        u128::from(self.pc)
    }

    fn offset(&self, addr: u128) -> u16 {
        (addr as u16).wrapping_sub(self.pc)
    }

    /// The instruction byte at `addr`.
    pub fn fetch(&self, addr: u128) -> u128 {
        let off = self.offset(addr);
        u128::from(self.bytes.get(usize::from(off)).copied().unwrap_or(0))
    }

    fn active(&mut self, b: &Builder, g: Option<Value>) -> Active {
        let Some(g) = g else {
            return Active::Always;
        };
        match known(b, g) {
            Some(true) => Active::Always,
            Some(false) => Active::Never,
            None => Active::If(g),
        }
    }

    fn step(&mut self, b: &mut Builder) {
        b.tick(1);
        self.cycle += 1;
    }

    fn lift_time(&mut self, b: &Builder, g: Option<Value>) -> bool {
        match self.active(b, g) {
            Active::Never => return false,
            Active::If(_) => self.bad = Some("an instruction read under a run-time condition"),
            Active::Always => {}
        }
        if self.dynamic {
            self.bad = Some("an instruction read after a run-time cycle");
        }
        true
    }

    /// Records the fetch of the instruction byte at `addr`.
    pub fn fetched(&mut self, b: &mut Builder, addr: u128, g: Option<Value>) {
        if !self.lift_time(b, g) {
            return;
        }
        let off = self.offset(addr);
        self.len = self.len.max(off + 1);
        self.fetches.push((off, self.cycle));
        self.step(b);
    }

    /// Records the dummy read of the byte at `addr`, after a one-byte
    /// opcode; it is not part of the instruction.
    pub fn dummy(&mut self, b: &mut Builder, addr: u128, g: Option<Value>) {
        if !self.lift_time(b, g) {
            return;
        }
        let off = self.offset(addr);
        self.dummies.push((off, self.cycle));
        self.step(b);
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
        let v = match self.active(b, g) {
            Active::Always => v,
            Active::Never => return,
            Active::If(g) => {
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

    fn memory(&mut self, b: &Builder, g: Option<Value>) -> bool {
        match self.active(b, g) {
            Active::Always => true,
            Active::Never => false,
            Active::If(_) => {
                self.bad = Some("a memory cycle under a run-time condition");
                false
            }
        }
    }

    /// Reads the byte at `addr`.
    pub fn read(&mut self, b: &mut Builder, addr: Value, g: Option<Value>) -> Value {
        if !self.memory(b, g) {
            return b.konst(Width::W8, 0);
        }
        let v = b.io_load(addr, Width::W8, Endian::Little, IoKind::Any);
        self.step(b);
        v
    }

    /// Writes the byte `v` to `addr`.
    pub fn write(&mut self, b: &mut Builder, addr: Value, v: Value, g: Option<Value>) {
        if !self.memory(b, g) {
            return;
        }
        b.io_store(addr, v, Endian::Little, IoKind::Any);
        self.step(b);
    }

    /// An internal cycle.
    pub fn idle(&mut self, b: &mut Builder, g: Option<Value>) {
        let cond = match self.active(b, g) {
            Active::Never => return,
            Active::Always => None,
            Active::If(c) => Some(c),
        };
        if self.trace {
            let on = cond.unwrap_or_else(|| b.konst(Width::W1, 1));
            b.intrinsic(IDLE, &[on], None);
        }
        match cond {
            None => self.step(b),
            Some(c) => {
                b.tick_if(c, 1);
                self.dynamic = true;
            }
        }
    }

    fn halt(&mut self, b: &mut Builder, name: &'static str, g: Option<Value>) {
        match self.active(b, g) {
            Active::Never => {}
            Active::If(_) => self.bad = Some("SLEEP or STOP under a run-time condition"),
            Active::Always => {
                let at = b.konst(Width::W16, u128::from(self.pc));
                b.intrinsic(name, &[at], None);
                self.halts = true;
            }
        }
    }

    /// `SLEEP`: the per-CPU layer repeats the halt round.
    pub fn sleep(&mut self, b: &mut Builder, g: Option<Value>) {
        self.halt(b, SLEEP, g);
    }

    /// `STOP`: the per-CPU layer repeats the halt round until reset.
    pub fn stop(&mut self, b: &mut Builder, g: Option<Value>) {
        self.halt(b, STOP, g);
    }

    /// Records a branch to `t`, taken when `g` is 1 (always without `g`).
    pub fn branch(&mut self, b: &mut Builder, t: Target, k: Kind, g: Option<Value>) {
        match self.active(b, g) {
            Active::Never => {}
            Active::Always => self.exit = Some((t, None, k)),
            Active::If(g) => self.exit = Some((t, Some(g), k)),
        }
    }

    /// Gives the exit.
    ///
    /// # Errors
    ///
    /// The template did something `St` cannot express.
    pub fn finish(self, b: &mut Builder) -> Result<Finished, &'static str> {
        if let Some(e) = self.bad {
            return Err(e);
        }
        let after = u64::from(self.pc.wrapping_add(self.len));
        let wide = |b: &mut Builder, v: Value| -> Value {
            match b.width(v) {
                Width::W16 => v,
                _ => b.zext(v, Width::W16),
            }
        };
        let (next, kind) = match self.exit {
            None => (Next::Const(after), Kind::Jump),
            Some((Target::Const(c), None, k)) => (Next::Const(u64::from(c & 0xFFFF)), k),
            Some((Target::Dynamic(v), None, k)) => (Next::Dynamic(wide(b, v)), k),
            Some((Target::Const(c), Some(g), Kind::Jump)) => (
                Next::Select {
                    cond: g,
                    taken: u64::from(c & 0xFFFF),
                    not_taken: after,
                },
                Kind::Jump,
            ),
            Some((Target::Dynamic(v), Some(g), Kind::Jump)) => {
                let v = wide(b, v);
                let n = b.konst(Width::W16, u128::from(after));
                (Next::Dynamic(b.select(g, v, n)), Kind::Jump)
            }
            Some((_, Some(_), _)) => return Err("a call or return under a run-time condition"),
        };
        let flow = match kind {
            Kind::Jump => Flow::Jump,
            Kind::Call => Flow::Call { ret: after },
            Kind::Return => Flow::Return,
        };
        Ok(Finished {
            next,
            flow,
            len: self.len,
            halts: self.halts,
        })
    }
}

/// `x << n` within `w` bits, 0 once `n` reaches 128 or is negative.
pub fn shl(x: u128, n: i128, w: u32) -> u128 {
    let v = u32::try_from(n)
        .ok()
        .and_then(|n| x.checked_shl(n))
        .unwrap_or(0);
    if w >= 128 { v } else { v & ((1u128 << w) - 1) }
}

/// The low `w` bits of `x` sign-extended to `n` bits.
pub fn sext(x: u128, w: u32, n: u32) -> u128 {
    let s = 128 - w;
    let v = (((x << s) as i128) >> s) as u128;
    if n >= 128 { v } else { v & ((1u128 << n) - 1) }
}
