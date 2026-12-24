//! What the generated templates call: the guest state as the instruction
//! sees it while it runs, its bus accesses at their clock counts, its clock
//! and its exit. The hand-written side of the cut line
//! (`cpus/tlcs900h/gen/src/cut.rs`); it holds no instruction semantics.

use relift_ir::{Builder, Endian, Flow, IoKind, Next, Reg, Value, Width};

use super::{HALF, HALT};
use crate::regs;

/// The most bytes one instruction has.
pub const MAX_LEN: usize = 12;

/// Where a branch goes.
#[derive(Clone, Copy, Debug)]
pub enum Target {
    /// A known address.
    Const(u32),
    /// A computed address (24 bits).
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
    bytes: [u8; MAX_LEN],
    pc: u32,
    taken: bool,
    live: bool,
    cond: Option<Value>,
    elapsed: u32,
    guarded: Vec<(u32, Value)>,
    cur: Vec<Option<Value>>,
    exit: Option<(Target, Option<Value>, Kind)>,
    bad: Option<&'static str>,
    len: u32,
    ea: Option<Value>,
    mode_clk: u32,
    mode_next: u32,
    mode_ldar: bool,
    in_mode: bool,
    defer: bool,
    pending: Vec<(Reg, Value)>,
}

/// How an instruction left off.
pub struct Finished {
    /// Where execution goes.
    pub next: Next,
    /// The transfer kind.
    pub flow: Flow,
    /// The instruction length in bytes.
    pub len: u32,
    /// Clocks charged so far.
    pub elapsed: u32,
}

/// The width of an access of `size` bytes.
fn width(size: u32) -> Width {
    match size {
        1 => Width::W8,
        2 => Width::W16,
        _ => Width::W32,
    }
}

impl St {
    /// The state for the instruction `bytes` at `pc`; `taken` lifts the
    /// taken continuation of a conditional `CALL` or `RET`, which starts
    /// with `elapsed` clocks charged.
    pub fn new(bytes: [u8; MAX_LEN], pc: u32, taken: bool, elapsed: u32) -> St {
        St {
            bytes,
            pc,
            taken,
            live: !taken,
            cond: None,
            elapsed,
            guarded: Vec::new(),
            cur: Vec::new(),
            exit: None,
            bad: None,
            len: 1,
            ea: None,
            mode_clk: 0,
            mode_next: pc.wrapping_add(1) & 0xFF_FFFF,
            mode_ldar: false,
            in_mode: false,
            defer: false,
            pending: Vec::new(),
        }
    }

    /// Holds back the register writes of the addressing mode (a
    /// pre-decrement or post-increment) of a conditional `CALL`, which is
    /// two blocks: the first makes them on its not-taken path, the taken
    /// block after its mode, so the taken block's mode reads the registers
    /// as they were.
    pub fn defer_mode(&mut self) {
        self.defer = true;
    }

    /// The addressing mode's template starts.
    pub fn begin_mode(&mut self) {
        self.in_mode = true;
    }

    /// The addressing mode's template has ended.
    pub fn end_mode(&mut self, b: &mut Builder) {
        self.in_mode = false;
        if self.defer && self.taken {
            for (r, v) in std::mem::take(&mut self.pending) {
                b.set(r, v);
            }
        }
    }

    fn remember(&mut self, r: Reg, v: Value) {
        if self.cur.len() <= r.index() {
            self.cur.resize(r.index() + 1, None);
        }
        self.cur[r.index()] = Some(v);
    }

    /// Ends the addressing mode's template: the operand address `ea`, the
    /// mode's clocks, the address of the byte after the mode bytes, and
    /// whether the mode is LDAR's PC-relative form.
    pub fn mode_set(&mut self, ea: Value, clk: u32, next: u32, ldar: bool) {
        self.ea = Some(ea);
        self.mode_clk = clk;
        self.mode_next = next & 0xFF_FFFF;
        self.mode_ldar = ldar;
    }

    /// The operand address the mode template gave.
    pub fn ea(&mut self, b: &mut Builder) -> Value {
        match self.ea {
            Some(v) => v,
            None => {
                self.bad = Some("a memory operand without its addressing mode");
                b.konst(Width::W32, 0)
            }
        }
    }

    /// The clocks of the addressing mode.
    pub fn mode_clk(&self) -> u128 {
        u128::from(self.mode_clk)
    }

    /// The address of the byte after the addressing-mode bytes.
    pub fn mode_next(&self) -> u128 {
        u128::from(self.mode_next)
    }

    /// 1 for LDAR's PC-relative mode.
    pub fn mode_ldar(&self) -> u128 {
        u128::from(self.mode_ldar)
    }

    /// The address an interrupt entry returns to.
    pub fn ret(&mut self, b: &mut Builder) -> Value {
        let v = self.get(b, regs::PC);
        b.trunc(v, Width::new(24))
    }

    /// The instruction's address.
    pub fn pc(&self) -> u128 {
        u128::from(self.pc)
    }

    fn after(&self) -> u64 {
        u64::from(self.pc.wrapping_add(self.len) & 0xFF_FFFF)
    }

    fn offset(&self, addr: u128) -> u32 {
        (addr as u32).wrapping_sub(self.pc) & 0xFF_FFFF
    }

    /// The instruction byte at `addr`.
    pub fn fetch(&self, addr: u128) -> u128 {
        let off = self.offset(addr) as usize;
        u128::from(self.bytes.get(off).copied().unwrap_or(0))
    }

    /// Records the fetch of the instruction byte at `addr`.
    pub fn fetched(&mut self, addr: u128, _t: u32, g: Option<Value>) {
        if g.is_some() {
            self.bad = Some("an instruction fetch under a run-time condition");
        }
        let off = self.offset(addr);
        if off as usize >= MAX_LEN {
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
            (false, Some(_)) => Active::Always,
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
        if self.in_mode && self.defer {
            let v = match g {
                None => v,
                Some(g) => {
                    let old = self.get(b, r);
                    b.select(g, v, old)
                }
            };
            self.pending.push((r, v));
            self.remember(r, v);
            return;
        }

        let v = match self.active(g) {
            Active::Always => v,
            Active::Never => return,
            Active::If(g) => {
                let old = self.get(b, r);
                b.select(g, v, old)
            }
        };
        b.set(r, v);
        self.remember(r, v);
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

    /// Reads `size` bytes at `addr` (24 bits) at clock `t`, zero-extended to
    /// 32 bits.
    pub fn read(
        &mut self,
        b: &mut Builder,
        addr: Value,
        size: u32,
        t: u32,
        g: Option<Value>,
    ) -> Value {
        if !self.bus(b, t, g) {
            return b.konst(Width::W32, 0);
        }
        let addr = b.zext(addr, Width::W32);
        let v = b.io_load(addr, width(size), Endian::Little, IoKind::Any);
        if size == 4 { v } else { b.zext(v, Width::W32) }
    }

    /// Writes the low `size` bytes of `v` to `addr` (24 bits) at clock `t`.
    pub fn write(
        &mut self,
        b: &mut Builder,
        addr: Value,
        v: Value,
        size: u32,
        t: u32,
        g: Option<Value>,
    ) {
        if self.bus(b, t, g) {
            let addr = b.zext(addr, Width::W32);
            let v = if size == 4 {
                v
            } else {
                b.trunc(v, width(size))
            };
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

    /// The condition of a conditional `CALL` or `RET`.
    pub fn decide(&mut self, b: &mut Builder, c: Value) -> Value {
        if self.taken {
            self.live = true;
            let one = b.konst(Width::W1, 1);
            self.cond = Some(one);
            one
        } else {
            for (r, new) in std::mem::take(&mut self.pending) {
                if self.cur.get(r.index()).copied().flatten() != Some(new) {
                    self.bad = Some("a deferred register written again before the decision");
                    continue;
                }
                let old = b.get(r);
                let v = b.select(c, old, new);
                b.set(r, v);
                self.remember(r, v);
            }
            self.cond = Some(c);
            c
        }
    }

    /// Records a branch to `t`, taken when `g` is 1 (always without `g`).
    pub fn branch(&mut self, _b: &mut Builder, t: Target, k: Kind, g: Option<Value>) {
        match self.active(g) {
            Active::Never => {}
            Active::Always => self.exit = Some((t, None, k)),
            Active::If(g) => self.exit = Some((t, Some(g), k)),
        }
    }

    /// `HALT`: the per-CPU layer waits until an interrupt is taken.
    pub fn halt(&mut self, b: &mut Builder, g: Option<Value>) {
        if let Active::Always = self.active(g) {
            b.intrinsic(HALT, &[], None);
        }
    }

    /// Charges the run-time part of the clock and gives the exit.
    ///
    /// # Errors
    ///
    /// The template did something `St` cannot express.
    pub fn finish(mut self, b: &mut Builder) -> Result<Finished, &'static str> {
        for (r, v) in std::mem::take(&mut self.pending) {
            b.set(r, v);
        }
        if let Some(e) = self.bad {
            return Err(e);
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
        let after = self.after();
        if !self.taken
            && let Some(cond) = self.cond
        {
            return Ok(Finished {
                next: Next::Select {
                    cond,
                    taken: HALF | u64::from(self.pc),
                    not_taken: after,
                },
                flow: Flow::Jump,
                len: self.len,
                elapsed: self.elapsed,
            });
        }
        let dynamic = |b: &mut Builder, v: Value| b.zext(v, Width::W32);
        let (next, kind) = match self.exit {
            None => (Next::Const(after), Kind::Jump),
            Some((Target::Const(c), None, k)) => (Next::Const(u64::from(c & 0xFF_FFFF)), k),
            Some((Target::Dynamic(v), None, k)) => (Next::Dynamic(dynamic(b, v)), k),
            Some((Target::Const(c), Some(g), k)) => (
                Next::Select {
                    cond: g,
                    taken: u64::from(c & 0xFF_FFFF),
                    not_taken: after,
                },
                k,
            ),
            Some((Target::Dynamic(v), Some(g), Kind::Jump)) => {
                let v = dynamic(b, v);
                let n = b.konst(Width::W32, u128::from(after));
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
        Ok(Finished {
            next,
            flow,
            len: self.len,
            elapsed: self.elapsed,
        })
    }
}

/// Why a template refused its instruction.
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

/// `x << n` within `w` bits.
pub fn shl(x: u128, n: i128, w: u32) -> u128 {
    x.checked_shl(n.clamp(0, 255) as u32).unwrap_or(0) & mask(w)
}
