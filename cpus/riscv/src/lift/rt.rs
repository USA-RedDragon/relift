//! What the generated templates call: the guest state an instruction sees
//! while its template runs, its loads and stores (little-endian), its
//! exceptions, fences and CSR accesses, and its exit. The hand-written side
//! of the cut line (`cpus/riscv/gen/src/cut.rs`); it holds no instruction
//! semantics.
//!
//! - Register writes are pending until [`St::finish`], so every guard comes
//!   before them; a write under a condition is a select of the new and the
//!   old value. `x0` reads 0 and drops writes.
//! - An exception whose condition is known at lift time ends the block with
//!   [`Flow::Trap`] of its cause; one known only at run time is a guard with
//!   code [`EXC_GUARD`] plus the cause, before any effect.
//! - CSRs are the runtime's: [`CSR_READ`] and [`CSR_WRITE`].

use relift_ir::{Builder, Endian, Flow, Next, Order, Value, Width};

use super::{CSR_READ, CSR_WRITE, FENCE_I};
use crate::regs;

/// The guard code of an exception known only at run time: this plus the
/// exception's cause (`mcause`).
pub const EXC_GUARD: u32 = 0x1000;

/// The cause of an environment call from user mode.
pub const CAUSE_ECALL_U: u32 = 8;

/// Where a branch goes.
#[derive(Clone, Copy, Debug)]
pub enum Target {
    /// A known address.
    Const(u64),
    /// A computed address.
    Dynamic(Value),
}

/// The state of one instruction while its template runs.
pub struct St {
    xlen: u32,
    pc: u64,
    pending: Vec<(u8, Value)>,
    exits: Vec<(Target, Option<Value>)>,
    trap: Option<u32>,
    bad: Option<&'static str>,
}

impl St {
    /// The state for the instruction at `pc` on a hart of `xlen` bits.
    pub fn new(xlen: u32, pc: u64) -> St {
        St {
            xlen,
            pc,
            pending: Vec::new(),
            exits: Vec::new(),
            trap: None,
            bad: None,
        }
    }

    fn width(&self) -> Width {
        Width::new(self.xlen)
    }

    /// The instruction's address.
    pub fn pc(&self) -> u128 {
        u128::from(self.pc)
    }

    /// The address of the next instruction.
    pub fn next_pc(&self) -> u128 {
        u128::from(self.pc.wrapping_add(4)) & mask(self.xlen)
    }

    /// The cause of the exception the block always raises, if any.
    pub fn trap(&self) -> Option<u32> {
        self.trap
    }

    /// General register `n`: `x0` reads 0.
    pub fn x(&mut self, b: &mut Builder, n: u8) -> Value {
        if n & 31 == 0 {
            return b.konst(self.width(), 0);
        }
        if let Some((_, v)) = self.pending.iter().rev().find(|(r, _)| *r == n & 31) {
            return *v;
        }
        b.get(regs::x(n & 31))
    }

    /// Writes general register `n` when `g` holds (always without `g`); a
    /// write of `x0` is dropped.
    pub fn set_x(&mut self, b: &mut Builder, n: u8, v: Value, g: Option<Value>) {
        if n & 31 == 0 {
            return;
        }
        let v = match g {
            None => v,
            Some(g) => {
                let old = self.x(b, n);
                b.select(g, v, old)
            }
        };
        self.pending.push((n & 31, v));
    }

    /// Loads `n` bytes at `addr`.
    pub fn load(&mut self, b: &mut Builder, addr: Value, n: u32, g: Option<Value>) -> Value {
        if g.is_some() {
            self.bad = Some("a load under a run-time condition");
        }
        b.load(addr, Width::new(8 * n), Endian::Little, Order::Plain)
    }

    /// Stores the `n` bytes of `v` at `addr`.
    pub fn store(&mut self, b: &mut Builder, addr: Value, n: u32, v: Value, g: Option<Value>) {
        if g.is_some() {
            self.bad = Some("a store under a run-time condition");
            return;
        }
        debug_assert_eq!(b.width(v).bits(), 8 * n);
        b.store(addr, v, Endian::Little, Order::Plain);
    }

    /// Raises the exception with cause `cause` when `g` holds (always
    /// without `g`).
    pub fn exception(&mut self, b: &mut Builder, cause: u32, g: Option<Value>) {
        match g {
            Some(g) => b.guard(g, EXC_GUARD + cause),
            None => {
                if self.trap.is_none() {
                    self.trap = Some(cause);
                }
            }
        }
    }

    /// The branch to `t`, taken when `g` holds (always without `g`).
    pub fn jump(&mut self, _b: &mut Builder, t: Target, g: Option<Value>) {
        self.exits.push((t, g));
    }

    /// A fence of `order`.
    pub fn fence(&mut self, b: &mut Builder, order: Order, g: Option<Value>) {
        if g.is_some() {
            self.bad = Some("a fence under a run-time condition");
            return;
        }
        b.fence(order);
    }

    /// FENCE.I: the intrinsic [`FENCE_I`].
    pub fn fence_i(&mut self, b: &mut Builder, g: Option<Value>) {
        if g.is_some() {
            self.bad = Some("FENCE.I under a run-time condition");
            return;
        }
        b.intrinsic(FENCE_I, &[], None);
    }

    /// Whether the hart has CSR `n` for user code: the counters `cycle`,
    /// `time` and `instret`, and on RV32 their high halves.
    pub fn csr_exists(&self, n: u16) -> bool {
        matches!(n, 0xC00..=0xC02) || (self.xlen == 32 && matches!(n, 0xC80..=0xC82))
    }

    /// Reads CSR `n` through [`CSR_READ`].
    pub fn csr_read(&mut self, b: &mut Builder, n: u16, g: Option<Value>) -> Value {
        if g.is_some() {
            self.bad = Some("a CSR read under a run-time condition");
        }
        let c = b.konst(Width::W32, u128::from(n));
        b.intrinsic(CSR_READ, &[c], Some(self.width()))
    }

    /// Writes `v` to CSR `n` through [`CSR_WRITE`].
    pub fn csr_write(&mut self, b: &mut Builder, n: u16, v: Value, g: Option<Value>) {
        if g.is_some() {
            self.bad = Some("a CSR write under a run-time condition");
            return;
        }
        let c = b.konst(Width::W32, u128::from(n));
        b.intrinsic(CSR_WRITE, &[c, v], None);
    }

    /// Writes the pending registers and gives the exit: a static exception
    /// traps with its cause (resuming after an ECALL, at the instruction
    /// otherwise); else the branch, or the next instruction.
    ///
    /// # Errors
    ///
    /// The template did something the state cannot express.
    pub fn finish(self, b: &mut Builder) -> Result<(Next, Flow), &'static str> {
        if let Some(e) = self.bad {
            return Err(e);
        }
        let after = self.next_pc() as u64;
        if let Some(c) = self.trap {
            let next = if c == CAUSE_ECALL_U { after } else { self.pc };
            return Ok((Next::Const(next), Flow::Trap(c)));
        }
        for (r, v) in &self.pending {
            b.set(regs::x(*r), *v);
        }
        let w = self.width();
        let next = match self.exits.as_slice() {
            [] => Next::Const(after),
            [(Target::Const(c), None)] => Next::Const(*c),
            [(Target::Dynamic(v), None)] => Next::Dynamic(*v),
            [(Target::Const(c), Some(g))] => Next::Select {
                cond: *g,
                taken: *c,
                not_taken: after,
            },
            exits => {
                let mut v = b.konst(w, u128::from(after));
                for (t, g) in exits {
                    let t = match *t {
                        Target::Const(c) => b.konst(w, u128::from(c)),
                        Target::Dynamic(x) => x,
                    };
                    v = match g {
                        Some(g) => b.select(*g, t, v),
                        None => t,
                    };
                }
                Next::Dynamic(v)
            }
        };
        Ok((next, Flow::Jump))
    }
}

/// The two's complement value of the low `w` bits of `x`.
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

/// `x >> n`, 0 once `n` reaches 128.
pub fn lshr(x: u128, n: i128) -> u128 {
    x.checked_shr(amount(n)).unwrap_or(0)
}

/// `x << n` within `w` bits.
pub fn shl(x: u128, n: i128, w: u32) -> u128 {
    x.checked_shl(amount(n)).unwrap_or(0) & mask(w)
}

/// Arithmetic `x >> n` within `w` bits.
pub fn ashr(x: u128, n: i128, w: u32) -> u128 {
    let s = sint(x, w);
    (s >> amount(n).min(127)) as u128 & mask(w)
}

/// Count of leading zeros of the low `w` bits of `x`.
pub fn clz(x: u128, w: u32) -> i128 {
    i128::from(w) - i128::from(128 - (x & mask(w)).leading_zeros())
}

/// Truncating division; 0 for division by zero.
pub fn tdiv(a: i128, b: i128) -> i128 {
    if b == 0 { 0 } else { a.wrapping_div(b) }
}

/// Remainder of truncating division.
pub fn tmod(a: i128, b: i128) -> i128 {
    if b == 0 { a } else { a.wrapping_rem(b) }
}

/// Floor division.
pub fn fdiv(a: i128, b: i128) -> i128 {
    if b == 0 { 0 } else { a.div_euclid(b) }
}

/// Euclidean remainder.
pub fn fmod(a: i128, b: i128) -> i128 {
    if b == 0 { a } else { a.rem_euclid(b) }
}

/// `2^n`, 0 outside 0 to 126.
pub fn pow2(n: i128) -> i128 {
    if (0..127).contains(&n) { 1i128 << n } else { 0 }
}

/// `a << n` on integers.
pub fn shl_int(a: i128, n: i128) -> i128 {
    a.checked_shl(amount(n)).unwrap_or(0)
}

/// `a >> n` on integers.
pub fn shr_int(a: i128, n: i128) -> i128 {
    a >> amount(n).min(127)
}
