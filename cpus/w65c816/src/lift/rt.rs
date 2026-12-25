//! What the generated templates call: the guest state as the instruction
//! sees it while it runs, its bus cycles, its clock and its exit. The
//! hand-written side of the cut line (`cpus/w65c816/gen/src/cut.rs`); it
//! holds no instruction semantics.
//!
//! Each cycle advances the clock by one after its access, so an access
//! sees the cycles before it. Only internal cycles may depend on run-time
//! state (`TickIf`); every memory cycle and every instruction fetch is
//! unconditional, and the fetches come before the first internal cycle
//! that depends on run-time state, so their cycle is known at lift time.
//!
//! The exit carries the mode of the next block: the template set's own,
//! or the new E, M and X an instruction wrote to `fe`, `fm` and `fx`.

use relift_ir::{BinOp, Builder, Endian, Flow, IoKind, Next, Op, Reg, UnOp, Value, Width};

use super::{CYCLE, IDLE, MODE_SHIFT, STP, WAI};
use crate::{Mode, regs};

/// Why a template did not lift: never, as the model throws no exception.
pub type LiftError = core::convert::Infallible;

/// Where a branch goes.
#[derive(Clone, Copy, Debug)]
pub enum Target {
    /// A known 24-bit address.
    Const(u32),
    /// A computed 24-bit address.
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
    pc: u32,
    mode: Mode,
    trace: bool,
    cycle: u32,
    dynamic: bool,
    cur: Vec<Option<Value>>,
    exit: Option<(Target, Option<Value>, Kind)>,
    halts: bool,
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
    /// The block calls WAI or STP.
    pub halts: bool,
    /// The block writes E, M or X.
    pub mode_change: bool,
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
    /// The state for the instruction `bytes` at the 24-bit address `pc`
    /// in `mode`; `trace` makes every internal cycle and the kind of every
    /// memory cycle visible as intrinsics.
    pub fn new(bytes: [u8; 4], pc: u32, mode: Mode, trace: bool) -> St {
        St {
            bytes,
            pc,
            mode,
            trace,
            cycle: 0,
            dynamic: false,
            cur: Vec::new(),
            exit: None,
            halts: false,
            bad: None,
            fetches: Vec::new(),
            len: 1,
        }
    }

    /// The address an interrupt entry returns to.
    pub fn ret(&mut self, b: &mut Builder) -> Value {
        self.get(b, regs::PC)
    }

    /// The instruction's 24-bit address.
    pub fn pc(&self) -> u128 {
        u128::from(self.pc)
    }

    fn offset(&self, addr: u128) -> u16 {
        (addr as u16).wrapping_sub(self.pc as u16)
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

    /// Records the fetch of the instruction byte at `addr`.
    pub fn fetched(&mut self, b: &mut Builder, addr: u128, g: Option<Value>) {
        match self.active(b, g) {
            Active::Never => return,
            Active::If(_) => self.bad = Some("an instruction fetch under a run-time condition"),
            Active::Always => {}
        }
        if self.dynamic {
            self.bad = Some("an instruction fetch after a run-time cycle");
        }
        let off = self.offset(addr);
        self.len = self.len.max(off + 1);
        self.fetches.push((off, self.cycle));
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

    fn memory(&mut self, b: &mut Builder, kind: u32, g: Option<Value>) -> bool {
        match self.active(b, g) {
            Active::Always => {
                if self.trace {
                    let k = b.konst(Width::W8, u128::from(kind));
                    b.intrinsic(CYCLE, &[k], None);
                }
                true
            }
            Active::Never => false,
            Active::If(_) => {
                self.bad = Some("a memory cycle under a run-time condition");
                false
            }
        }
    }

    fn wide(b: &mut Builder, addr: Value) -> Value {
        b.zext(addr, Width::W32)
    }

    /// Reads the byte at `addr`, a cycle of `kind`.
    pub fn read(&mut self, b: &mut Builder, addr: Value, kind: u32, g: Option<Value>) -> Value {
        if !self.memory(b, kind, g) {
            return b.konst(Width::W8, 0);
        }
        let a = Self::wide(b, addr);
        let v = b.io_load(a, Width::W8, Endian::Little, IoKind::Any);
        self.step(b);
        v
    }

    /// Writes the byte `v` to `addr`, a cycle of `kind`.
    pub fn write(&mut self, b: &mut Builder, addr: Value, v: Value, kind: u32, g: Option<Value>) {
        if !self.memory(b, kind, g) {
            return;
        }
        let a = Self::wide(b, addr);
        b.io_store(a, v, Endian::Little, IoKind::Any);
        self.step(b);
    }

    /// An internal cycle with `addr` on the bus, of `kind`.
    pub fn idle(&mut self, b: &mut Builder, addr: Value, kind: u32, g: Option<Value>) {
        let cond = match self.active(b, g) {
            Active::Never => return,
            Active::Always => None,
            Active::If(c) => Some(c),
        };
        if self.trace {
            let on = cond.unwrap_or_else(|| b.konst(Width::W1, 1));
            let k = b.konst(Width::W8, u128::from(kind));
            b.intrinsic(IDLE, &[on, addr, k], None);
        }
        match cond {
            None => self.step(b),
            Some(c) => {
                b.tick_if(c, 1);
                self.dynamic = true;
            }
        }
    }

    /// The internal cycle over the instruction byte at `addr`, which is
    /// part of the instruction.
    pub fn skip(&mut self, b: &mut Builder, addr: u128, g: Option<Value>) {
        let off = self.offset(addr);
        self.len = self.len.max(off + 1);
        let a = b.konst(Width::new(24), addr & 0xFF_FFFF);
        self.idle(b, a, 0, g);
    }

    fn halt(&mut self, b: &mut Builder, name: &'static str, g: Option<Value>) {
        match self.active(b, g) {
            Active::Never => {}
            Active::If(_) => self.bad = Some("WAI or STP under a run-time condition"),
            Active::Always => {
                b.intrinsic(name, &[], None);
                self.halts = true;
                self.step(b);
            }
        }
    }

    /// `WAI`: the per-CPU layer waits for an interrupt.
    pub fn wai(&mut self, b: &mut Builder, g: Option<Value>) {
        self.halt(b, WAI, g);
    }

    /// `STP`: the per-CPU layer stops the CPU until RESET.
    pub fn stp(&mut self, b: &mut Builder, g: Option<Value>) {
        self.halt(b, STP, g);
    }

    /// Records a branch to `t`, taken when `g` is 1 (always without `g`).
    pub fn branch(&mut self, b: &mut Builder, t: Target, k: Kind, g: Option<Value>) {
        match self.active(b, g) {
            Active::Never => {}
            Active::Always => self.exit = Some((t, None, k)),
            Active::If(g) => self.exit = Some((t, Some(g), k)),
        }
    }

    fn mode_reg(&mut self, b: &mut Builder, r: Reg, now: bool) -> Value {
        match self.cur.get(r.index()) {
            Some(Some(v)) => *v,
            _ => b.konst(Width::W1, u128::from(now)),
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
        let mut s = self;
        let changed = [regs::FE, regs::FM, regs::FX]
            .iter()
            .any(|r| matches!(s.cur.get(r.index()), Some(Some(_))));
        let fe = s.mode_reg(b, regs::FE, s.mode.e);
        let fm = s.mode_reg(b, regs::FM, s.mode.m);
        let fx = s.mode_reg(b, regs::FX, s.mode.x);
        let bits = match (known(b, fe), known(b, fm), known(b, fx)) {
            (Some(e), Some(m), Some(x)) => Ok(Mode::from_bits(
                u8::from(e) << 2 | u8::from(m) << 1 | u8::from(x),
            )
            .ok_or("emulation mode with M or X clear")?
            .bits()
                | 8),
            _ => {
                let mx = b.concat(fm, fx);
                let emx = b.concat(fe, mx);
                let one = b.konst(Width::W1, 1);
                Err(b.concat(one, emx))
            }
        };
        let after24 = s.pc & 0xFF_0000 | u32::from((s.pc as u16).wrapping_add(s.len));
        let addr = |b: &mut Builder, v: Value| -> Value {
            match bits {
                Ok(m) => {
                    let w = b.zext(v, Width::W32);
                    let k = b.konst(Width::W32, u128::from(m) << MODE_SHIFT);
                    b.or(w, k)
                }
                Err(mv) => {
                    let c = b.concat(mv, v);
                    b.zext(c, Width::W32)
                }
            }
        };
        let konst = |b: &mut Builder, c: u32| -> Next {
            match bits {
                Ok(m) => Next::Const(u64::from(m) << MODE_SHIFT | u64::from(c)),
                Err(_) => {
                    let v = b.konst(Width::new(24), u128::from(c));
                    Next::Dynamic(addr(b, v))
                }
            }
        };
        let after = match bits {
            Ok(m) => u64::from(m) << MODE_SHIFT | u64::from(after24),
            Err(_) => u64::from(after24),
        };
        let (next, kind) = match s.exit.take() {
            None => (konst(b, after24), Kind::Jump),
            Some((Target::Const(c), None, k)) => (konst(b, c), k),
            Some((Target::Dynamic(v), None, k)) => (Next::Dynamic(addr(b, v)), k),
            Some((t, Some(g), k)) => {
                if k != Kind::Jump {
                    return Err("a call or return under a run-time condition");
                }
                match (t, bits) {
                    (Target::Const(c), Ok(m)) => (
                        Next::Select {
                            cond: g,
                            taken: u64::from(m) << MODE_SHIFT | u64::from(c),
                            not_taken: after,
                        },
                        k,
                    ),
                    (t, _) => {
                        let tv = match t {
                            Target::Const(c) => b.konst(Width::new(24), u128::from(c)),
                            Target::Dynamic(v) => v,
                        };
                        let nv = b.konst(Width::new(24), u128::from(after24));
                        let v = b.select(g, tv, nv);
                        (Next::Dynamic(addr(b, v)), k)
                    }
                }
            }
        };
        let flow = match kind {
            Kind::Jump => Flow::Jump,
            Kind::Call => Flow::Call { ret: after },
            Kind::Return => Flow::Return,
        };
        Ok(Finished {
            next,
            flow,
            len: s.len,
            halts: s.halts,
            mode_change: changed,
        })
    }
}

/// The low `w` bits of `x` sign-extended to `n` bits.
pub fn sext(x: u128, w: u32, n: u32) -> u128 {
    let s = 128 - w;
    let v = (((x << s) as i128) >> s) as u128;
    if n >= 128 { v } else { v & ((1u128 << n) - 1) }
}
