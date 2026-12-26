//! What the generated templates call: the guest state as the instruction
//! sees it while it runs, its data accesses (little-endian), its clock
//! (charged where the template charges it) and the machine's bus width,
//! its floating-point primitives and its exit. The hand-written side of
//! the cut line (`cpus/v810/gen/src/cut.rs`); it holds no instruction
//! semantics.

use relift_ir::{Builder, Endian, Flow, FpOp, FpRound, IoKind, Next, Reg, Value, Width};

use super::{Bus, CACHE, FATAL_STOP, FETCH, HALT, IN, IoSpace, OUT};
use crate::regs;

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
    /// A call returning after the instruction.
    Call,
    /// A return.
    Return,
}

/// The guest state of one instruction while its template runs.
pub struct St {
    io: IoSpace,
    bus: Bus,
    pc: u32,
    len: u32,
    cur: Vec<Option<Value>>,
    exits: Vec<(Target, Option<Value>, Kind)>,
    bad: Option<&'static str>,
    /// Whether the template called [`HALT`] or [`FATAL_STOP`], or may take
    /// a fatal exception.
    pub stops: bool,
}

/// How an instruction left off.
pub struct Finished {
    /// Where execution goes.
    pub next: Next,
    /// The transfer kind.
    pub flow: Flow,
}

impl St {
    /// The state for the instruction of `len` bytes at `pc` on a machine
    /// whose bus takes a word as `bus` says.
    pub fn new(io: IoSpace, bus: Bus, pc: u32, len: u32) -> St {
        St {
            io,
            bus,
            pc,
            len,
            cur: Vec::new(),
            exits: Vec::new(),
            bad: None,
            stops: false,
        }
    }

    /// The address of the instruction.
    pub fn pc(&self) -> u128 {
        u128::from(self.pc)
    }

    /// The address an entry block saves.
    pub fn ret(&mut self, b: &mut Builder) -> Value {
        self.get(b, regs::RET)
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

    /// General register `n`: r0 reads 0.
    pub fn r(&mut self, b: &mut Builder, n: u32) -> Value {
        if n & 31 == 0 {
            return b.konst(Width::W32, 0);
        }
        self.get(b, regs::r(n as u16))
    }

    /// Writes general register `n`; a write to r0 is dropped.
    pub fn set_r(&mut self, b: &mut Builder, n: u32, v: Value, g: Option<Value>) {
        if n & 31 != 0 {
            self.set(b, regs::r(n as u16), v, g);
        }
    }

    /// Reads `size` bytes of the program space at `addr`.
    pub fn read(&mut self, b: &mut Builder, addr: Value, size: u32, g: Option<Value>) -> Value {
        if g.is_some() {
            self.bad = Some("a read under a run-time condition");
            return b.konst(Width::new(size * 8), 0);
        }
        b.io_load(addr, Width::new(size * 8), Endian::Little, IoKind::Any)
    }

    /// Writes the `size` bytes of `v` to the program space at `addr`.
    pub fn write(&mut self, b: &mut Builder, addr: Value, size: u32, v: Value, g: Option<Value>) {
        if g.is_some() {
            self.bad = Some("a write under a run-time condition");
            return;
        }
        debug_assert_eq!(b.width(v).bits(), size * 8);
        b.io_store(addr, v, Endian::Little, IoKind::Any);
    }

    /// The instruction's fetch, before it runs: the [`FETCH`] intrinsic with
    /// its address and length, the clocks of a cache miss's subblock fill
    /// on the machine's bus and CHCW.
    pub fn fetch(&mut self, b: &mut Builder, g: Option<Value>) {
        if g.is_some() {
            self.bad = Some("a fetch under a run-time condition");
            return;
        }
        let pc = b.konst(Width::W32, u128::from(self.pc));
        let len = b.konst(Width::W32, u128::from(self.len));
        let fill = b.konst(Width::W32, if self.bus == Bus::Halves { 3 } else { 2 });
        let chcw = self.get(b, regs::CHCW);
        b.intrinsic(FETCH, &[pc, len, fill, chcw], None);
    }

    /// A write of `v` to CHCW: the [`CACHE`] intrinsic runs its clear, dump
    /// or restore.
    pub fn cache_control(&mut self, b: &mut Builder, v: Value, g: Option<Value>) {
        if g.is_some() {
            self.bad = Some("a CHCW write under a run-time condition");
            return;
        }
        let halves = b.konst(Width::W32, u128::from(self.bus == Bus::Halves));
        b.intrinsic(CACHE, &[v, halves], None);
    }

    /// `IN`: `size` bytes of the I/O space at `addr`.
    pub fn io_read(&mut self, b: &mut Builder, addr: Value, size: u32, g: Option<Value>) -> Value {
        match self.io {
            IoSpace::Program => self.read(b, addr, size, g),
            IoSpace::Separate => {
                if g.is_some() {
                    self.bad = Some("an IN under a run-time condition");
                    return b.konst(Width::new(size * 8), 0);
                }
                let n = b.konst(Width::W32, u128::from(size));
                b.intrinsic(IN, &[addr, n], Some(Width::new(size * 8)))
            }
        }
    }

    /// `OUT`: the `size` bytes of `v` to the I/O space at `addr`.
    pub fn io_write(
        &mut self,
        b: &mut Builder,
        addr: Value,
        size: u32,
        v: Value,
        g: Option<Value>,
    ) {
        match self.io {
            IoSpace::Program => self.write(b, addr, size, v, g),
            IoSpace::Separate => {
                if g.is_some() {
                    self.bad = Some("an OUT under a run-time condition");
                    return;
                }
                let n = b.konst(Width::W32, u128::from(size));
                let v = b.zext(v, Width::W32);
                b.intrinsic(OUT, &[addr, n, v], None);
            }
        }
    }

    /// The instruction takes `n` cycles here, when `g` holds: an access
    /// after this happens `n` cycles later.
    pub fn cycles(&mut self, b: &mut Builder, n: u32, g: Option<Value>) {
        if n == 0 {
            return;
        }
        match g {
            None => b.tick(n),
            Some(g) => b.tick_if(g, n),
        }
    }

    /// Whether the machine's bus takes a word at `addr` in one access.
    pub fn wide_bus(&mut self, b: &mut Builder, _addr: Value) -> Value {
        b.konst(Width::W1, u128::from(self.bus == Bus::Words))
    }

    /// Records a branch to `t`, taken when `g` is 1 (always without `g`).
    pub fn branch(&mut self, _b: &mut Builder, t: Target, k: Kind, g: Option<Value>) {
        self.exits.push((t, g, k));
    }

    /// `HALT`: the per-CPU layer waits for an interrupt.
    pub fn halt(&mut self, b: &mut Builder, g: Option<Value>) {
        if g.is_some() {
            self.bad = Some("HALT under a run-time condition");
            return;
        }
        self.stops = true;
        b.intrinsic(HALT, &[], None);
    }

    /// The fatal entry's stop: the CPU runs nothing until reset.
    pub fn stop(&mut self, b: &mut Builder, g: Option<Value>) {
        if g.is_some() {
            self.bad = Some("a stop under a run-time condition");
            return;
        }
        self.stops = true;
        b.intrinsic(FATAL_STOP, &[], None);
    }

    /// A fatal exception with `code`, saving `ret`, when `g` holds: the
    /// runtime runs the fatal entry at the block's sync point.
    pub fn fatal(&mut self, b: &mut Builder, code: Value, ret: Value, g: Option<Value>) {
        self.stops = true;
        let code = b.zext(code, Width::W32);
        let tag = b.konst(Width::W32, 0x1_0000);
        let v = b.or(code, tag);
        self.set(b, regs::FATAL, v, g);
        self.set(b, regs::RET, ret, g);
    }

    /// The single-precision `k` (0 add, 1 subtract, 2 multiply, 3 divide)
    /// of `x` and `y`, rounded to nearest even.
    pub fn f32(&mut self, b: &mut Builder, k: u32, x: Value, y: Value) -> Value {
        b.fp(arith(k), &[x, y], Width::W32)
    }

    /// The same in double precision.
    pub fn f64(&mut self, b: &mut Builder, k: u32, x: Value, y: Value) -> Value {
        b.fp(arith(k), &[x, y], Width::W64)
    }

    /// The single `x` as a double.
    pub fn f32to64(&mut self, b: &mut Builder, x: Value) -> Value {
        b.fp(FpOp::Convert, &[x], Width::W64)
    }

    /// The double `x` rounded to single.
    pub fn f64to32(&mut self, b: &mut Builder, x: Value) -> Value {
        b.fp(FpOp::Convert, &[x], Width::W32)
    }

    /// The signed integer `x` as a single, rounded to nearest even.
    pub fn i32tof32(&mut self, b: &mut Builder, x: Value) -> Value {
        b.fp(FpOp::FromSInt, &[x], Width::W32)
    }

    /// The signed integer `x` as a double.
    pub fn i32tof64(&mut self, b: &mut Builder, x: Value) -> Value {
        b.fp(FpOp::FromSInt, &[x], Width::W64)
    }

    /// The single `x` as a signed integer, truncated when `t` is 1 and
    /// rounded to nearest even otherwise.
    pub fn f32toi32(&mut self, b: &mut Builder, x: Value, t: u32) -> Value {
        let r = if t == 1 {
            FpRound::Zero
        } else {
            FpRound::TiesEven
        };
        b.fp(FpOp::ToSInt(r), &[x], Width::W32)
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
        let (next, kind) = match self.exits.as_slice() {
            [] => (Next::Const(after), Kind::Jump),
            [(Target::Const(c), None, k)] => (Next::Const(u64::from(*c)), *k),
            [(Target::Dynamic(v), None, k)] => (Next::Dynamic(*v), *k),
            [(Target::Const(c), Some(g), Kind::Jump)] => (
                Next::Select {
                    cond: *g,
                    taken: u64::from(*c),
                    not_taken: after,
                },
                Kind::Jump,
            ),
            exits => {
                if exits.iter().any(|(_, _, k)| *k != Kind::Jump) {
                    return Err("a conditional call or return");
                }
                let mut v = b.konst(Width::W32, u128::from(after));
                for (t, g, _) in exits {
                    let t = match *t {
                        Target::Const(c) => b.konst(Width::W32, u128::from(c)),
                        Target::Dynamic(x) => x,
                    };
                    v = match g {
                        Some(g) => b.select(*g, t, v),
                        None => t,
                    };
                }
                (Next::Dynamic(v), Kind::Jump)
            }
        };
        let flow = match kind {
            Kind::Jump => Flow::Jump,
            Kind::Call => Flow::Call { ret: after },
            Kind::Return => Flow::Return,
        };
        Ok(Finished { next, flow })
    }
}

fn arith(k: u32) -> FpOp {
    match k {
        0 => FpOp::Add,
        1 => FpOp::Sub,
        2 => FpOp::Mul,
        _ => FpOp::Div,
    }
}

/// The `w`-bit `x` as a signed integer.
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

fn amount(n: i128) -> u32 {
    n.clamp(0, 255) as u32
}

/// `x << n` within `w` bits.
pub fn shl(x: u128, n: i128, w: u32) -> u128 {
    x.checked_shl(amount(n)).unwrap_or(0) & mask(w)
}

/// `x >> n`.
pub fn lshr(x: u128, n: i128) -> u128 {
    x.checked_shr(amount(n)).unwrap_or(0)
}

/// `a << n` on integers.
pub fn shl_int(a: i128, n: i128) -> i128 {
    a.checked_shl(amount(n)).unwrap_or(0)
}

/// `a >> n` on integers.
pub fn shr_int(a: i128, n: i128) -> i128 {
    a >> amount(n).min(127)
}

/// Leading zeros of the `w`-bit `x`.
pub fn clz(x: u128, w: u32) -> i128 {
    i128::from(w) - i128::from(128 - x.leading_zeros())
}

/// Integer division toward zero (0 for a zero divisor).
pub fn tdiv(a: i128, b: i128) -> i128 {
    if b == 0 { 0 } else { a / b }
}

/// The remainder of [`tdiv`].
pub fn tmod(a: i128, b: i128) -> i128 {
    if b == 0 { a } else { a % b }
}

/// Euclidean division.
pub fn fdiv(a: i128, b: i128) -> i128 {
    if b == 0 { 0 } else { a.div_euclid(b) }
}

/// Euclidean remainder.
pub fn fmod(a: i128, b: i128) -> i128 {
    if b == 0 { a } else { a.rem_euclid(b) }
}
