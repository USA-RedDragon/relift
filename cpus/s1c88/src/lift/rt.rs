//! What the generated templates call: the guest state as the instruction
//! sees it while it runs, its bus accesses at their clocks, its clock and
//! its exit. The hand-written side of the cut line
//! (`cpus/s1c88/gen/src/cut.rs`); it holds no instruction semantics.
//!
//! The model branches to logical addresses; `St` makes them block
//! addresses ([`block`](super::block)) from the bank CB holds when the
//! branch is taken.

use relift_ir::{Builder, CmpOp, Endian, Flow, IoKind, Next, Reg, Value, Width};

use super::{HALF, HALT, LEVEL, SLEEP};
use crate::regs;

/// The most bytes one instruction has.
pub const MAX_LEN: usize = 4;

/// Where a branch goes, as a logical address.
#[derive(Clone, Copy, Debug)]
pub enum Target {
    /// A known address.
    Const(u16),
    /// A computed address (16 bits).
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

/// A block address: known, or computed (32 bits).
#[derive(Clone, Copy)]
enum Addr {
    Const(u64),
    Dyn(Value),
}

/// The guest state of one instruction while its template runs.
pub struct St {
    bytes: [u8; MAX_LEN],
    pc: u16,
    bank: u8,
    taken: bool,
    live: bool,
    cond: Option<Value>,
    elapsed: u32,
    guarded: Vec<(u32, Value)>,
    cur: Vec<Option<Value>>,
    exit: Option<(Addr, Option<Value>, Kind)>,
    bad: Option<&'static str>,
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
    /// Clocks charged so far.
    pub elapsed: u32,
    /// The instruction is a conditional call or DIV, two blocks.
    pub split: bool,
}

impl St {
    /// The state for the instruction `bytes` at logical address `pc` of
    /// the block in bank `bank`; `taken` lifts the taken continuation of a
    /// conditional call (or of DIV's zero divide), which starts with
    /// `elapsed` clocks charged.
    pub fn new(bytes: [u8; MAX_LEN], pc: u16, bank: u8, taken: bool, elapsed: u32) -> St {
        St {
            bytes,
            pc,
            bank,
            taken,
            live: !taken,
            cond: None,
            elapsed,
            guarded: Vec::new(),
            cur: Vec::new(),
            exit: None,
            bad: None,
            len: 1,
        }
    }

    /// The logical address an exception entry returns to.
    pub fn ret(&mut self, b: &mut Builder) -> Value {
        self.get(b, regs::PC)
    }

    /// The instruction's logical address.
    pub fn pc(&self) -> u128 {
        u128::from(self.pc)
    }

    /// The instruction byte at logical address `addr`.
    pub fn fetch(&self, addr: u128) -> u128 {
        let off = (addr as u16).wrapping_sub(self.pc);
        u128::from(self.bytes.get(usize::from(off)).copied().unwrap_or(0))
    }

    /// Records the fetch of the instruction byte at `addr` at clock `t`.
    pub fn fetched(&mut self, addr: u128, _t: u32, g: Option<Value>) {
        if g.is_some() {
            self.bad = Some("an instruction fetch under a run-time condition");
        }
        let off = (addr as u16).wrapping_sub(self.pc);
        if usize::from(off) >= MAX_LEN {
            self.bad = Some("an instruction longer than the window");
        }
        self.len = self.len.max(off + 1);
    }

    fn active(&mut self, g: Option<Value>) -> Active {
        if !self.live {
            return Active::Never;
        }
        let Some(g) = g else {
            return Active::Always;
        };
        match (self.taken, self.cond) {
            (_, None) => Active::If(g),
            (false, Some(c)) if c == g => Active::Never,
            (false, Some(_)) => Active::If(g),
            (true, Some(c)) if c == g => Active::Always,
            (true, Some(_)) => Active::Never,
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
        let v = match self.active(g) {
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

    fn charge_to(&mut self, b: &mut Builder, t: u32) {
        if t > self.elapsed {
            b.tick(t - self.elapsed);
            self.elapsed = t;
        }
    }

    fn bus(&mut self, b: &mut Builder, t: u32, g: Option<Value>) -> bool {
        match self.active(g) {
            Active::Always => {
                self.charge_to(b, t);
                true
            }
            Active::Never => false,
            Active::If(_) => {
                self.bad = Some("a bus access under a run-time condition");
                false
            }
        }
    }

    /// Reads the byte at `addr` (24 bits) at clock `t`.
    pub fn read(&mut self, b: &mut Builder, addr: Value, t: u32, g: Option<Value>) -> Value {
        if !self.bus(b, t, g) {
            return b.konst(Width::W8, 0);
        }
        let addr = b.zext(addr, Width::W32);
        b.io_load(addr, Width::W8, Endian::Little, IoKind::Any)
    }

    /// Writes the byte `v` to `addr` (24 bits) at clock `t`.
    pub fn write(&mut self, b: &mut Builder, addr: Value, v: Value, t: u32, g: Option<Value>) {
        if self.bus(b, t, g) {
            let addr = b.zext(addr, Width::W32);
            b.io_store(addr, v, Endian::Little, IoKind::Any);
        }
    }

    /// The instruction takes `n` clocks in all.
    pub fn cycles(&mut self, b: &mut Builder, n: u32, g: Option<Value>) {
        match self.active(g) {
            Active::Always => self.charge_to(b, n),
            Active::Never => {}
            Active::If(g) => self.guarded.push((n, g)),
        }
    }

    /// The condition of a conditional call or of DIV's zero divide.
    pub fn decide(&mut self, b: &mut Builder, c: Value) -> Value {
        if self.taken {
            self.live = true;
            let one = b.konst(Width::W1, 1);
            self.cond = Some(one);
            one
        } else {
            self.cond = Some(c);
            c
        }
    }

    /// The block address of logical address `t` with the bank CB holds now.
    fn target(&mut self, b: &mut Builder, t: Target) -> Addr {
        match t {
            Target::Const(c) if c < 0x8000 => Addr::Const(u64::from(c)),
            Target::Const(c) => {
                let lo = b.konst(Width::new(15), u128::from(c & 0x7FFF));
                Addr::Dyn(self.banked(b, lo))
            }
            Target::Dynamic(v) => {
                let lo = b.extract(v, 0, Width::new(15));
                let banked = self.banked(b, lo);
                let common = b.zext(v, Width::W32);
                let high = b.bit(v, 15);
                Addr::Dyn(b.select(high, banked, common))
            }
        }
    }

    /// The block address of bank-area offset `lo` (15 bits) with the bank
    /// CB holds now.
    fn banked(&mut self, b: &mut Builder, lo: Value) -> Value {
        let cb = self.get(b, regs::CB);
        let v = b.concat(cb, lo);
        let v = b.zext(v, Width::W32);
        let zero = b.konst(Width::W8, 0);
        let is0 = b.cmp(CmpOp::Eq, cb, zero);
        let mark = b.konst(Width::W32, u128::from(super::BANK0));
        let marked = b.or(v, mark);
        b.select(is0, marked, v)
    }

    /// Records a branch to logical address `t`, taken when `g` is 1
    /// (always without `g`).
    pub fn branch(&mut self, b: &mut Builder, t: Target, k: Kind, g: Option<Value>) {
        match self.active(g) {
            Active::Never => {}
            Active::Always => {
                let a = self.target(b, t);
                self.exit = Some((a, None, k));
            }
            Active::If(g) => {
                let a = self.target(b, t);
                self.exit = Some((a, Some(g), k));
            }
        }
    }

    /// `HALT`: the per-CPU layer waits until an interrupt is taken.
    pub fn halt(&mut self, b: &mut Builder, g: Option<Value>) {
        if let Active::Always = self.active(g) {
            b.intrinsic(HALT, &[], None);
        }
    }

    /// `SLP`: the per-CPU layer stops the clock until an interrupt from
    /// outside the chip.
    pub fn sleep(&mut self, b: &mut Builder, g: Option<Value>) {
        if let Active::Always = self.active(g) {
            b.intrinsic(SLEEP, &[], None);
        }
    }

    /// The block after the instruction: the next logical address in the
    /// bank of this block, or in the bank CB holds when the instruction
    /// runs from the common area into the bank area.
    fn after(&mut self, b: &mut Builder) -> Addr {
        let n = self.pc.wrapping_add(self.len);
        if n < 0x8000 {
            Addr::Const(u64::from(n))
        } else if self.pc >= 0x8000 {
            Addr::Const(super::block_of(n, self.bank))
        } else {
            self.target(b, Target::Const(n))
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
        let wrote = [regs::FI1, regs::FI0]
            .iter()
            .any(|r| matches!(self.cur.get(r.index()), Some(Some(_))));
        if wrote {
            let i1 = self.get(b, regs::FI1);
            let i0 = self.get(b, regs::FI0);
            let v = b.concat(i1, i0);
            b.intrinsic(LEVEL, &[v], None);
        }
        if !self.guarded.is_empty() {
            let base = self.guarded.iter().map(|(n, _)| *n).min().unwrap_or(0);
            self.charge_to(b, base);
            for (n, g) in std::mem::take(&mut self.guarded) {
                if n > base {
                    b.tick_if(g, n - base);
                }
            }
        }
        let after = self.after(b);
        if !self.taken
            && let Some(cond) = self.cond
        {
            let taken = HALF | super::block_of(self.pc, self.bank);
            let next = match after {
                Addr::Const(not_taken) => Next::Select {
                    cond,
                    taken,
                    not_taken,
                },
                Addr::Dyn(v) => {
                    let t = b.konst(Width::W32, u128::from(taken));
                    Next::Dynamic(b.select(cond, t, v))
                }
            };
            return Ok(Finished {
                next,
                flow: Flow::Jump,
                len: self.len,
                elapsed: self.elapsed,
                split: true,
            });
        }
        let (next, kind) = match (self.exit, after) {
            (None, Addr::Const(a)) => (Next::Const(a), Kind::Jump),
            (None, Addr::Dyn(v)) => (Next::Dynamic(v), Kind::Jump),
            (Some((Addr::Const(c), None, k)), _) => (Next::Const(c), k),
            (Some((Addr::Dyn(v), None, k)), _) => (Next::Dynamic(v), k),
            (Some((Addr::Const(c), Some(g), k)), Addr::Const(a)) => (
                Next::Select {
                    cond: g,
                    taken: c,
                    not_taken: a,
                },
                k,
            ),
            (Some((t, Some(g), Kind::Jump)), a) => {
                let mut v = |x: Addr| match x {
                    Addr::Const(c) => b.konst(Width::W32, u128::from(c)),
                    Addr::Dyn(v) => v,
                };
                let t = v(t);
                let a = v(a);
                (Next::Dynamic(b.select(g, t, a)), Kind::Jump)
            }
            (Some((_, Some(_), _)), _) => {
                return Err("a computed call or return under a run-time condition");
            }
        };
        let ret = match after {
            Addr::Const(a) => a,
            Addr::Dyn(_) => 0,
        };
        let flow = match kind {
            Kind::Jump => Flow::Jump,
            Kind::Call => Flow::Call { ret },
            Kind::Return => Flow::Return,
        };
        Ok(Finished {
            next,
            flow,
            len: self.len,
            elapsed: self.elapsed,
            split: self.cond.is_some(),
        })
    }
}

/// Why a template refused its instruction. Every opcode the model leaves
/// undefined has no template, so no template gives this today.
#[allow(dead_code)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum LiftError {
    /// The model leaves the instruction undefined.
    Undefined(super::generated::Encoding),
}

/// The two's complement value of the low `w` bits of `x`.
pub fn sint(x: u128, w: u32) -> i128 {
    if w == 0 || w >= 128 {
        return x as i128;
    }
    let s = 128 - w;
    ((x << s) as i128) >> s
}

/// The all-ones value of `w` bits.
pub fn mask(w: u32) -> u128 {
    if w >= 128 {
        u128::MAX
    } else {
        (1u128 << w) - 1
    }
}

/// The low `w` bits of `x` sign-extended to `n` bits.
pub fn sext(x: u128, w: u32, n: u32) -> u128 {
    (sint(x, w) as u128) & mask(n)
}
