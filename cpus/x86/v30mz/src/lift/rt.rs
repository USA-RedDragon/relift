//! What the generated templates call: the guest state as the instruction
//! sees it while it runs, its bus and port accesses at their clock counts,
//! its clock and its exit. The hand-written side of the cut line
//! (`cpus/x86/v30mz/gen/src/cut.rs`); it holds no instruction semantics.
//!
//! Each byte access charges the model's clocks up to its count as ticks,
//! then calls [`BUS`](super::BUS) or [`PORT`](super::PORT) with its address
//! and whether it is a word's second byte, for the clocks of the bus
//! itself, then makes the access: memory at the 20-bit address `segment *
//! 16 + offset`, the segment the value of the segment register the model
//! names by number (real mode), a port at [`PORTS`](super::PORTS) plus the
//! port.

use relift_ir::{BinOp, Builder, Endian, Flow, IoKind, Next, Reg, Value, Width};

use super::{BUS, HALF, HALT, PORT, PORTS};
use crate::decode::Prefix;
use crate::regs;

/// The most bytes one instruction has, prefixes included.
pub const MAX_LEN: usize = 16;

/// Where a branch goes: CS:IP as `CS << 16 | IP`.
#[derive(Clone, Copy, Debug)]
pub enum Target {
    /// A known address.
    Const(u32),
    /// A computed address (32 bits).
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
    cs: u16,
    ip: u16,
    pre: Prefix,
    opcode_len: u16,
    taken: bool,
    live: bool,
    cond: Option<Value>,
    elapsed: u32,
    guarded: Vec<(u32, Value)>,
    cur: Vec<Option<Value>>,
    exit: Option<(Target, Option<Value>, Kind)>,
    bad: Option<&'static str>,
    len: u32,
}

/// How an instruction left off.
pub struct Finished {
    /// Where execution goes.
    pub next: Next,
    /// The transfer kind.
    pub flow: Flow,
    /// The instruction length in bytes, prefixes included.
    pub len: u32,
    /// Clocks charged so far.
    pub elapsed: u32,
}

impl St {
    /// The state for the instruction `bytes` at `cs:ip` (its first prefix
    /// byte) with the prefixes `pre`; `taken` lifts the taken continuation
    /// of a decision, which starts with `elapsed` clocks charged.
    pub fn new(
        bytes: [u8; MAX_LEN],
        cs: u16,
        ip: u16,
        pre: Prefix,
        opcode_len: u16,
        taken: bool,
        elapsed: u32,
    ) -> St {
        St {
            bytes,
            cs,
            ip,
            pre,
            opcode_len,
            taken,
            live: !taken,
            cond: None,
            elapsed,
            guarded: Vec::new(),
            cur: Vec::new(),
            exit: None,
            bad: None,
            len: u32::from(pre.len) + u32::from(opcode_len),
        }
    }

    /// The IP of the last opcode byte.
    pub fn pc(&self) -> u128 {
        u128::from(
            self.ip
                .wrapping_add(u16::from(self.pre.len) + self.opcode_len - 1),
        )
    }

    /// The code segment.
    pub fn cs(&self) -> u128 {
        u128::from(self.cs)
    }

    /// The repeat prefix selected by the decoder.
    pub fn pre_rep(&self) -> u128 {
        u128::from(self.pre.rep)
    }

    /// The number of repeat prefixes.
    pub fn pre_reps(&self) -> i128 {
        i128::from(self.pre.reps)
    }

    /// The IP an interrupt entry returns to.
    pub fn ret(&mut self, b: &mut Builder) -> Value {
        self.get(b, regs::RET)
    }

    fn at(&self) -> u64 {
        u64::from(self.cs) << 16 | u64::from(self.ip)
    }

    fn after(&self) -> u64 {
        u64::from(self.cs) << 16 | u64::from(self.ip.wrapping_add(self.len as u16))
    }

    /// The instruction byte at IP `addr`.
    pub fn fetch(&self, addr: u128) -> u128 {
        let off = (addr as u16).wrapping_sub(self.ip);
        u128::from(self.bytes.get(usize::from(off)).copied().unwrap_or(0))
    }

    /// Records the fetch of the instruction byte at IP `addr`.
    pub fn fetched(&mut self, addr: u128, _t: u32, g: Option<Value>) {
        if g.is_some() {
            self.bad = Some("an instruction fetch under a run-time condition");
        }
        let off = u32::from((addr as u16).wrapping_sub(self.ip));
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

    fn remember(&mut self, r: Reg, v: Value) {
        if self.cur.len() <= r.index() {
            self.cur.resize(r.index() + 1, None);
        }
        self.cur[r.index()] = Some(v);
    }

    /// The current value of `r`.
    pub fn get(&mut self, b: &mut Builder, r: Reg) -> Value {
        if let Some(Some(v)) = self.cur.get(r.index()) {
            return *v;
        }
        b.get(r)
    }

    /// Writes `v` to `r`, under the condition `g` when given. Before the
    /// taken half, a write on the path that is not taken after a decision
    /// keeps the old value when the decision is taken.
    pub fn set(&mut self, b: &mut Builder, r: Reg, v: Value, g: Option<Value>) {
        let after_decision = match (self.taken, self.cond, g) {
            (false, Some(c), Some(g)) if c != g => Some(c),
            _ => None,
        };
        let v = match self.active(g) {
            Active::Always => match after_decision {
                Some(c) => {
                    let old = self.get(b, r);
                    b.select(c, old, v)
                }
                None => v,
            },
            Active::Never => return,
            Active::If(g) => {
                let old = self.get(b, r);
                b.select(g, v, old)
            }
        };
        b.set(r, v);
        self.remember(r, v);
    }

    /// The byte register `i` (AL CL DL BL AH CH DH BH).
    pub fn get8(&mut self, b: &mut Builder, i: usize) -> Value {
        let w = self.get(b, regs::R16[i & 3]);
        if i < 4 {
            b.trunc(w, Width::W8)
        } else {
            b.extract(w, 8, Width::W8)
        }
    }

    /// Writes the byte register `i`.
    pub fn set8(&mut self, b: &mut Builder, i: usize, v: Value, g: Option<Value>) {
        let r = regs::R16[i & 3];
        let w = self.get(b, r);
        let v = b.trunc(v, Width::W8);
        let n = if i < 4 {
            let hi = b.extract(w, 8, Width::W8);
            b.concat(hi, v)
        } else {
            let lo = b.trunc(w, Width::W8);
            b.concat(v, lo)
        };
        self.set(b, r, n, g);
    }

    /// The segment register number the override prefix names, or `d`
    /// without one.
    pub fn seg_of(&self, d: u128) -> u128 {
        match self.pre.seg {
            0 => d,
            n => u128::from(n - 1),
        }
    }

    /// The base of segment register `seg` (an index of
    /// [`regs::SEGS`](crate::regs::SEGS); [`SR_ABS`] is no segment).
    fn segment(&mut self, b: &mut Builder, seg: usize) -> Value {
        match regs::SEGS.get(seg) {
            Some(r) if seg != SR_ABS => self.get(b, *r),
            _ => b.konst(Width::W16, 0),
        }
    }

    fn charge_to(&mut self, b: &mut Builder, t: u32) {
        if t > self.elapsed {
            b.tick(t - self.elapsed);
            self.elapsed = t;
        }
    }

    fn bus(&mut self, b: &mut Builder, t: u32, g: Option<Value>) -> bool {
        if let (false, Some(c), Some(g)) = (self.taken, self.cond, g)
            && c != g
            && self.live
        {
            self.bad = Some("a bus access on the path not taken after a decision");
            return false;
        }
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

    fn linear(b: &mut Builder, seg: Value, off: Value) -> Value {
        let s = b.zext(seg, Width::W32);
        let four = b.konst(Width::W32, 4);
        let s = b.bin(BinOp::Shl, s, four);
        let o = b.zext(off, Width::W32);
        let a = b.bin(BinOp::Add, s, o);
        let m = b.konst(Width::W32, 0xF_FFFF);
        b.and(a, m)
    }

    fn port(b: &mut Builder, port: Value) -> Value {
        let p = b.zext(port, Width::W32);
        let base = b.konst(Width::W32, u128::from(PORTS));
        b.or(p, base)
    }

    fn clocks(b: &mut Builder, name: &'static str, addr: Value, hi: u32) {
        let h = b.konst(Width::W32, u128::from(hi));
        b.intrinsic(name, &[addr, h], None);
    }

    /// Reads the byte at `seg:off` at `at`; `hi` 1 for a word's second
    /// byte. Nothing is read when the path is not live (one the
    /// instruction's bytes rule out).
    pub fn read(&mut self, b: &mut Builder, seg: usize, off: Value, hi: u32, at: At) -> Value {
        if !at.live || !self.bus(b, at.t, at.g) {
            return b.konst(Width::W8, 0);
        }
        let seg = self.segment(b, seg);
        let a = Self::linear(b, seg, off);
        Self::clocks(b, BUS, a, hi);
        b.io_load(a, Width::W8, Endian::Little, IoKind::Any)
    }

    /// Writes the byte `v` at `seg:off` at `at`.
    pub fn write(&mut self, b: &mut Builder, seg: usize, off: Value, v: Value, hi: u32, at: At) {
        if at.live && self.bus(b, at.t, at.g) {
            let seg = self.segment(b, seg);
            let a = Self::linear(b, seg, off);
            let v = b.trunc(v, Width::W8);
            Self::clocks(b, BUS, a, hi);
            b.io_store(a, v, Endian::Little, IoKind::Any);
        }
    }

    /// Reads the byte at `port` at `at`, when the path is live.
    pub fn port_in(&mut self, b: &mut Builder, port: Value, hi: u32, at: At) -> Value {
        if !at.live || !self.bus(b, at.t, at.g) {
            return b.konst(Width::W8, 0);
        }
        let a = Self::port(b, port);
        Self::clocks(b, PORT, a, hi);
        b.io_load(a, Width::W8, Endian::Little, IoKind::Device)
    }

    /// Writes the byte `v` at `port` at `at`.
    pub fn port_out(&mut self, b: &mut Builder, port: Value, v: Value, hi: u32, at: At) {
        if at.live && self.bus(b, at.t, at.g) {
            let a = Self::port(b, port);
            let v = b.trunc(v, Width::W8);
            Self::clocks(b, PORT, a, hi);
            b.io_store(a, v, Endian::Little, IoKind::Device);
        }
    }

    /// Charges `n` clocks when `c` is 1, outside the model's clock, after
    /// the `t` clocks counted so far.
    pub fn spend_if(&mut self, b: &mut Builder, c: Value, n: u32, t: u32, g: Option<Value>) {
        if !matches!(self.active(g), Active::Always) || n == 0 {
            return;
        }
        self.charge_to(b, t);
        b.tick_if(c, n);
    }

    /// The instruction takes `n` clocks in all.
    pub fn cycles(&mut self, b: &mut Builder, n: u32, g: Option<Value>) {
        match self.active(g) {
            Active::Always => self.charge_to(b, n),
            Active::Never => {}
            Active::If(g) => self.guarded.push((n, g)),
        }
    }

    /// A run-time condition whose taken path makes bus accesses: the
    /// instruction is two blocks. A decision on a path the instruction's
    /// bytes rule out (`live` false) is none.
    pub fn decide(&mut self, b: &mut Builder, c: Value, live: bool) -> Value {
        if !live {
            return b.konst(Width::W1, 0);
        }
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

    /// A repeated string instruction runs again from its first prefix when
    /// `c` is 1.
    pub fn again(&mut self, _b: &mut Builder, c: Value, g: Option<Value>) {
        match self.active(g) {
            Active::Never => {}
            Active::Always => {
                self.exit = Some((Target::Const(self.at() as u32), Some(c), Kind::Jump));
            }
            Active::If(_) => self.bad = Some("a repeat under a run-time condition"),
        }
    }

    /// Records a branch to `t`, taken when `g` is 1 (always without `g`).
    pub fn branch(&mut self, _b: &mut Builder, t: Target, k: Kind, _clk: u32, g: Option<Value>) {
        match self.active(g) {
            Active::Never => {}
            Active::Always => self.exit = Some((t, None, k)),
            Active::If(g) => self.exit = Some((t, Some(g), k)),
        }
    }

    /// `HLT`: the per-CPU layer waits until an interrupt is taken.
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
                    taken: HALF | self.at(),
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
            Some((Target::Const(c), None, k)) => (Next::Const(u64::from(c)), k),
            Some((Target::Dynamic(v), None, k)) => (Next::Dynamic(dynamic(b, v)), k),
            Some((Target::Const(c), Some(g), k)) => (
                Next::Select {
                    cond: g,
                    taken: u64::from(c),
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

/// Why a template refused its instruction: no V30MZ template refuses one,
/// since the model defines every opcode byte, so the type has no values.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum LiftError {}

/// When a bus access happens: its clock within the instruction, whether the
/// path is live at lift time, and its run-time guard.
#[derive(Clone, Copy, Debug)]
pub struct At {
    /// The clock count before the access.
    pub t: u32,
    /// False on a path the instruction's bytes rule out.
    pub live: bool,
    /// The run-time condition of the path, if any.
    pub g: Option<Value>,
}

/// The time and guard of a bus access: clock `t`, lift-time liveness and the
/// run-time guard `g`.
pub fn at<T: TryInto<u32>>(t: T, live: bool, g: Option<Value>) -> At {
    At { t: clk(t), live, g }
}

/// The segment register number of no segment (the vector table at 0).
pub const SR_ABS: usize = 7;

/// A register number the template computed at lift time.
pub fn idx<T: TryInto<usize>>(x: T) -> usize {
    x.try_into().unwrap_or(usize::MAX)
}

/// A clock count the template computed at lift time.
pub fn clk<T: TryInto<u32>>(x: T) -> u32 {
    x.try_into().unwrap_or(0)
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

/// Left shift within `w` bits, evaluated while lifting.
pub fn shl(x: u128, n: i128, w: u32) -> u128 {
    x.checked_shl(n.clamp(0, 128) as u32).unwrap_or(0) & mask(w)
}

/// The low `w` bits of `x` sign-extended to `n` bits.
pub fn sext(x: u128, w: u32, n: u32) -> u128 {
    (sint(x, w) as u128) & mask(n)
}
