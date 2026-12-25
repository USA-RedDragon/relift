//! What the generated templates call: the guest state as the instruction
//! sees it while it runs, its bus cycles, its clock and its exit. The
//! hand-written side of the cut line (`cpus/cp1610/gen/src/cut.rs`); it
//! holds no instruction semantics.

use relift_ir::{Builder, Endian, Flow, IoKind, Next, Op, Reg, UnOp, Value, Width};

use super::{BEXT, DBD, HLT, SIN, TCI};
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

/// A CPU pin an instruction drives.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Pin {
    /// HLT: HALT after the next instruction.
    Halt,
    /// TCI: the terminate-current-interrupt pulse.
    Tci,
    /// SIN: the PCIT pulse of a software interrupt.
    Sin,
}

enum Active {
    Always,
    Never,
    If(Value),
}

/// The guest state of one instruction while its template runs.
pub struct St {
    words: [u16; 3],
    pc: u16,
    elapsed: u32,
    guarded: Vec<(u32, Value)>,
    cur: Vec<Option<Value>>,
    exit: Option<(Target, Option<Value>, Kind)>,
    bad: Option<&'static str>,
    /// The instruction words fetched: offset from PC and cycle.
    pub fetches: Vec<(u16, u32)>,
    len: u16,
    /// SDBD: the block exits to the next instruction lifted after SDBD.
    pub prefix: bool,
    /// No interrupt may follow the instruction.
    pub no_interrupt: bool,
}

/// How an instruction left off.
pub struct Finished {
    /// Where execution goes.
    pub next: Next,
    /// The transfer kind.
    pub flow: Flow,
    /// The instruction length in words.
    pub len: u16,
}

/// What `g` is when the block's operations fix it.
fn known(b: &Builder, g: Value) -> Option<bool> {
    match b.op(g)? {
        Op::Const(k) => Some(k.get() & 1 != 0),
        Op::Un(UnOp::Not, x) => known(b, *x).map(|v| !v),
        _ => None,
    }
}

impl St {
    /// The state for the instruction `words` at `pc`.
    pub fn new(words: [u16; 3], pc: u16) -> St {
        St {
            words,
            pc,
            elapsed: 0,
            guarded: Vec::new(),
            cur: Vec::new(),
            exit: None,
            bad: None,
            fetches: Vec::new(),
            len: 1,
            prefix: false,
            no_interrupt: false,
        }
    }

    /// The address the interrupt entry returns to.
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

    fn grow(&mut self, addr: u128) {
        let off = (addr as u16).wrapping_sub(self.pc);
        if off < 3 {
            self.len = self.len.max(off + 1);
        } else {
            self.bad = Some("an instruction longer than three words");
        }
    }

    /// The instruction word at `addr`.
    pub fn fetch(&self, addr: u128) -> u128 {
        let off = (addr as u16).wrapping_sub(self.pc);
        u128::from(self.words.get(usize::from(off)).copied().unwrap_or(0))
    }

    /// Records the fetch of the instruction word at `addr` in cycle `k`.
    pub fn fetched(&mut self, addr: u128, k: u32, g: Option<Value>) {
        if g.is_some() {
            self.bad = Some("an instruction fetch under a run-time condition");
        }
        self.grow(addr);
        let off = (addr as u16).wrapping_sub(self.pc);
        self.fetches.push((off, k));
    }

    /// The word at `addr` belongs to the instruction without being
    /// fetched (MVOI writes it).
    pub fn extent(&mut self, addr: u128) {
        self.grow(addr);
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

    fn charge_to(&mut self, b: &mut Builder, k: u32) {
        if k > self.elapsed {
            b.tick(k - self.elapsed);
            self.elapsed = k;
        }
    }

    fn bus(&mut self, b: &mut Builder, k: u32, g: Option<Value>) -> bool {
        match self.active(b, g) {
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

    /// Reads the word at `addr` in cycle `k`.
    pub fn read(&mut self, b: &mut Builder, addr: Value, k: u32, g: Option<Value>) -> Value {
        if !self.bus(b, k, g) {
            return b.konst(Width::W16, 0);
        }
        b.io_load(addr, Width::W16, Endian::Little, IoKind::Any)
    }

    /// Writes the word `v` to `addr` in cycle `k`.
    pub fn write(&mut self, b: &mut Builder, addr: Value, v: Value, k: u32, g: Option<Value>) {
        if self.bus(b, k, g) {
            b.io_store(addr, v, Endian::Little, IoKind::Any);
        }
    }

    /// The instruction takes `n` cycles in all.
    pub fn cycles(&mut self, b: &mut Builder, n: u32, g: Option<Value>) {
        match self.active(b, g) {
            Active::Never => {}
            Active::Always => self.charge_to(b, n),
            Active::If(g) => self.guarded.push((n, g)),
        }
    }

    /// The BEXT condition line `e` (0 to 15).
    pub fn external(&mut self, b: &mut Builder, e: u128) -> Value {
        let e = b.konst(Width::W8, e & 0xF);
        b.intrinsic(BEXT, &[e], Some(Width::W1))
    }

    /// Drives `pin`.
    pub fn pin(&mut self, b: &mut Builder, pin: Pin, g: Option<Value>) {
        if let Active::Always = self.active(b, g) {
            let name = match pin {
                Pin::Halt => HLT,
                Pin::Tci => TCI,
                Pin::Sin => SIN,
            };
            b.intrinsic(name, &[], None);
        }
    }

    /// SDBD: the next instruction is lifted with the latch set.
    pub fn prefix(&mut self) {
        self.prefix = true;
    }

    /// No interrupt may follow the instruction.
    pub fn no_interrupt(&mut self) {
        self.no_interrupt = true;
    }

    /// Records a branch to `t`, taken when `g` is 1 (always without `g`).
    pub fn branch(&mut self, b: &mut Builder, t: Target, k: Kind, g: Option<Value>) {
        match self.active(b, g) {
            Active::Never => {}
            Active::Always => self.exit = Some((t, None, k)),
            Active::If(g) => self.exit = Some((t, Some(g), k)),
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
        if !self.guarded.is_empty() {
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
        let len = self.len;
        let fin = |next, flow| Finished { next, flow, len };
        if self.prefix {
            return Ok(fin(Next::Const(DBD | after), Flow::Jump));
        }
        let (next, kind) = match self.exit {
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
        Ok(fin(next, flow))
    }
}
