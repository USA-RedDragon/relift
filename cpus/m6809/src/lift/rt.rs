//! What the generated templates call: the guest state as the instruction
//! sees it while it runs, its bus cycles, its clock and its exit. The
//! hand-written side of the cut line (`cpus/m6809/gen/src/cut.rs`); it
//! holds no instruction semantics.
//!
//! The 6809 numbers its cycles itself: the opcode fetch is cycle 0, and
//! every bus access (an instruction byte, a read, a write, a dummy read)
//! and every [`St::idle`] takes the next cycle, in the order the template
//! makes them. The total is the count at the end.
//!
//! A template that calls `decide` lifts as three blocks. The head runs up
//! to the decision and exits to the block of the outcome; the block for a
//! true condition and the block for a false one each redo the template
//! with everything before the decision suppressed and run what follows it.
//! What follows the decision therefore reads registers, never a value
//! bound before it.
//!
//! SYNC and CWAI stop the CPU. SYNC lifts as two blocks like a decision:
//! the head runs up to the intrinsic [`WAIT_SYNC`], and the block at the
//! address plus [`HALF`] runs the cycle after it. CWAI ends its block at the
//! intrinsic [`WAIT_CWAI`], whose result (the vector address) goes to the
//! `vec` register, and goes on at the wake-up entry.

use relift_ir::{BinOp, Builder, Endian, Flow, IoKind, Next, Op, Reg, UnOp, Value, Width};

use super::{ENTRY, HALF, OTHER, WAIT_CWAI, WAIT_SYNC};

/// The wake-up entry's code, which follows CWAI.
const WAKE: u64 = 4;

#[derive(Clone, Copy, PartialEq, Eq)]
enum Stop {
    None,
    Sync,
    Cwai,
}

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

/// Which part of an instruction a block is.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Phase {
    /// The whole instruction, or up to its decision.
    Head,
    /// What follows a decision whose condition is true.
    Then,
    /// What follows a decision whose condition is false.
    Else,
}

enum Active {
    Always,
    Never,
    If(Value),
}

/// The guest state of one instruction while its template runs.
pub struct St {
    bytes: Vec<u8>,
    pre: u16,
    stop: Stop,
    pc: u16,
    phase: Phase,
    decided: bool,
    cond: Option<Value>,
    cyc: u32,
    elapsed: u32,
    cur: Vec<Option<Value>>,
    exit: Option<(Target, Option<Value>, Kind)>,
    bad: Option<&'static str>,
    /// The instruction bytes fetched: offset from PC and cycle.
    pub fetches: Vec<(u16, u32)>,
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
    /// The template made a decision.
    pub decided: bool,
    /// A sync point forced (`Some(true)`) or forbidden (`Some(false)`).
    pub sync: Option<bool>,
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
    /// The state for the instruction `bytes` at `pc`, in `phase`, with `pre`
    /// prefix and opcode bytes after the first byte.
    pub fn new(bytes: &[u8], pre: u16, pc: u16, phase: Phase) -> St {
        St {
            bytes: bytes.to_vec(),
            pre,
            stop: Stop::None,
            pc,
            phase,
            decided: false,
            cond: None,
            cyc: 0,
            elapsed: 0,
            cur: Vec::new(),
            exit: None,
            bad: None,
            fetches: Vec::new(),
            len: 1,
        }
    }

    /// The instruction's address.
    pub fn pc(&self) -> u128 {
        u128::from(self.pc)
    }

    /// The number of prefix bytes and the opcode byte after the first byte.
    pub fn pre(&self) -> u128 {
        u128::from(self.pre)
    }

    /// Fetches those bytes, one cycle each.
    pub fn skip(&mut self, b: &Builder) {
        for off in 1..=self.pre {
            self.fetched(b, u128::from(self.pc.wrapping_add(off)), None);
        }
    }

    /// The stop of SYNC: the head ends here, and the block at the address
    /// plus [`HALF`] goes on.
    pub fn wait_sync(&mut self, b: &mut Builder) {
        if self.decided {
            self.bad = Some("a second stop");
        }
        self.decided = true;
        match self.phase {
            Phase::Head => {
                self.stop = Stop::Sync;
                let at = self.cyc;
                self.charge_to(b, at);
                b.intrinsic(WAIT_SYNC, &[], None);
            }
            Phase::Then => self.elapsed = self.cyc,
            Phase::Else => self.bad = Some("the second block of a stop"),
        }
    }

    /// The stop of CWAI: gives the vector address of the line that ended it.
    pub fn wait_cwai(&mut self, b: &mut Builder) -> Value {
        if self.stop != Stop::None {
            self.bad = Some("a second stop");
        }
        self.stop = Stop::Cwai;
        let at = self.cyc;
        self.charge_to(b, at);
        b.intrinsic(WAIT_CWAI, &[], Some(Width::W16))
    }

    fn after(&self) -> u64 {
        u64::from(self.pc.wrapping_add(self.len))
    }

    /// The instruction byte at `addr`.
    pub fn fetch(&self, addr: u128) -> u128 {
        let off = (addr as u16).wrapping_sub(self.pc);
        u128::from(self.bytes.get(usize::from(off)).copied().unwrap_or(0))
    }

    /// Fetches the instruction byte at `addr` in the next cycle.
    pub fn fetched(&mut self, b: &Builder, addr: u128, g: Option<Value>) {
        if self.skipped(b, g) {
            return;
        }
        if g.is_some() {
            self.bad = Some("an instruction fetch under a run-time condition");
        }
        let off = (addr as u16).wrapping_sub(self.pc);
        self.len = self.len.max(off + 1);
        if self.phase == Phase::Head {
            self.fetches.push((off, self.cyc));
        }
        self.cyc += 1;
    }

    /// Counts the instruction byte at `addr` in the length without a cycle.
    pub fn consumed(&mut self, addr: u128) {
        let off = (addr as u16).wrapping_sub(self.pc);
        self.len = self.len.max(off + 1);
    }

    fn active(&mut self, b: &Builder, g: Option<Value>) -> Active {
        let live = match self.phase {
            Phase::Head => !self.decided,
            Phase::Then | Phase::Else => self.decided,
        };
        if !live {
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

    fn skipped(&self, b: &Builder, g: Option<Value>) -> bool {
        g.is_some_and(|g| known(b, g) == Some(false))
    }

    fn bus(&mut self, b: &mut Builder, g: Option<Value>) -> bool {
        if self.skipped(b, g) {
            return false;
        }
        let k = self.cyc;
        self.cyc += 1;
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

    /// Reads the byte at `addr` in the next cycle.
    pub fn read(&mut self, b: &mut Builder, addr: Value, g: Option<Value>) -> Value {
        if !self.bus(b, g) {
            return b.konst(Width::W8, 0);
        }
        b.io_load(addr, Width::W8, Endian::Little, IoKind::Any)
    }

    /// Reads the byte at `addr` in the next cycle when `on`, the lift-time
    /// condition of the path the read is on.
    pub fn read_if(&mut self, b: &mut Builder, addr: Value, g: Option<Value>, on: bool) -> Value {
        if !on {
            return b.konst(Width::W8, 0);
        }
        self.read(b, addr, g)
    }

    /// Writes the byte `v` to `addr` in the next cycle.
    pub fn write(&mut self, b: &mut Builder, addr: Value, v: Value, g: Option<Value>) {
        if self.bus(b, g) {
            b.io_store(addr, v, Endian::Little, IoKind::Any);
        }
    }

    /// `n` cycles without a bus access.
    pub fn idle(&mut self, b: &Builder, n: u32, g: Option<Value>) {
        if !self.skipped(b, g) {
            self.cyc += n;
        }
    }

    /// A condition the bus cycles after it depend on. The head ends here;
    /// the block of the outcome goes on from here.
    pub fn decide(&mut self, b: &mut Builder, c: Value) -> Value {
        if self.decided {
            self.bad = Some("a second decision");
        }
        self.decided = true;
        match self.phase {
            Phase::Head => {
                self.cond = Some(c);
                let at = self.cyc;
                self.charge_to(b, at);
                b.konst(Width::W1, 0)
            }
            Phase::Then => {
                self.elapsed = self.cyc;
                b.konst(Width::W1, 1)
            }
            Phase::Else => {
                self.elapsed = self.cyc;
                b.konst(Width::W1, 0)
            }
        }
    }

    /// The interrupt entry's return address (its PC register).
    pub fn ret(&mut self, b: &mut Builder) -> Value {
        self.get(b, crate::regs::PC)
    }

    /// Records a branch to `t`, taken when `g` is 1 (always without `g`).
    pub fn branch(&mut self, b: &mut Builder, t: Target, k: Kind, g: Option<Value>) {
        match self.active(b, g) {
            Active::Never => {}
            Active::Always => self.exit = Some((t, None, k)),
            Active::If(g) => self.exit = Some((t, Some(g), k)),
        }
    }

    /// Charges the rest of the clock and gives the exit.
    ///
    /// # Errors
    ///
    /// The template did something `St` cannot express.
    pub fn finish(mut self, b: &mut Builder) -> Result<Finished, &'static str> {
        if let Some(e) = self.bad {
            return Err(e);
        }
        if !(self.phase == Phase::Head && self.decided) {
            let end = self.cyc;
            self.charge_to(b, end);
        }
        let after = self.after();
        let fin = |next, flow, s: &St| Finished {
            next,
            flow,
            len: s.len,
            decided: s.decided,
            sync: match (s.stop, s.phase) {
                (Stop::Cwai, _) => Some(false),
                (_, Phase::Then) if s.decided => Some(true),
                _ => None,
            },
        };
        match (self.stop, self.phase) {
            (Stop::Cwai, _) => {
                let next = Next::Const(ENTRY | WAKE);
                return Ok(fin(next, Flow::Jump, &self));
            }
            (Stop::Sync, Phase::Head) => {
                let next = Next::Const(HALF | u64::from(self.pc));
                return Ok(fin(next, Flow::Jump, &self));
            }
            _ => {}
        }
        if let (Phase::Head, Some(c)) = (self.phase, self.cond) {
            let next = Next::Select {
                cond: c,
                taken: HALF | u64::from(self.pc),
                not_taken: OTHER | u64::from(self.pc),
            };
            return Ok(fin(next, Flow::Jump, &self));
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
        Ok(fin(next, flow, &self))
    }
}

/// The low `w` bits of `x` sign-extended to `n` bits.
pub fn sext(x: u128, w: u32, n: u32) -> u128 {
    let s = 128 - w;
    let v = (((x << s) as i128) >> s) as u128;
    if n >= 128 { v } else { v & ((1u128 << n) - 1) }
}
