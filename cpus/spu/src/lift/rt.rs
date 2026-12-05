//! What the generated templates call: the registers as the instruction
//! sees them and its local store accesses. The hand-written side of the cut
//! line (`cpus/spu/gen/src/cut.rs`); it holds no instruction semantics.

use relift_ir::{Builder, Endian, Order, Reg, Value, Width};

use crate::regs;

/// The guest state of one instruction while its template runs.
pub struct St {
    pc: u32,
    cur: Vec<Option<Value>>,
    pub(super) bad: Option<&'static str>,
}

impl St {
    /// The state of the instruction at local store address `pc`.
    pub fn new(pc: u32) -> St {
        St {
            pc,
            cur: Vec::new(),
            bad: None,
        }
    }

    /// The instruction's local store address.
    pub fn pc(&self) -> u128 {
        u128::from(self.pc)
    }

    fn get(&mut self, b: &mut Builder, r: Reg) -> Value {
        if let Some(Some(v)) = self.cur.get(r.index()) {
            return *v;
        }
        b.get(r)
    }

    fn set(&mut self, b: &mut Builder, r: Reg, v: Value, g: Option<Value>) {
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

    /// Register `n`.
    pub fn gpr(&mut self, b: &mut Builder, n: u8) -> Value {
        self.get(b, regs::gpr(n))
    }

    /// Writes register `n`, under the condition `g` when given.
    pub fn set_gpr(&mut self, b: &mut Builder, n: u8, v: Value, g: Option<Value>) {
        self.set(b, regs::gpr(n), v, g);
    }

    /// The quadword at local store address `addr` (aligned and inside the
    /// store: the model masks it).
    pub fn ls_load(&mut self, b: &mut Builder, addr: Value, g: Option<Value>) -> Value {
        if g.is_some() {
            self.bad = Some("a local store load under a run-time condition");
            return b.konst(Width::W128, 0);
        }
        let a = b.zext(addr, Width::W64);
        b.load(a, Width::W128, Endian::Big, Order::Plain)
    }

    /// Stores the quadword `v` at local store address `addr`.
    pub fn ls_store(&mut self, b: &mut Builder, addr: Value, v: Value, g: Option<Value>) {
        if g.is_some() {
            self.bad = Some("a local store store under a run-time condition");
            return;
        }
        let a = b.zext(addr, Width::W64);
        b.store(a, v, Endian::Big, Order::Plain);
    }
}
/// The low `w` bits of `x` sign-extended to `n` bits.
pub fn sext(x: u128, w: u32, n: u32) -> u128 {
    let s = 128 - w;
    let v = (((x << s) as i128) >> s) as u128;
    if n >= 128 { v } else { v & ((1u128 << n) - 1) }
}

/// The low `w` bits of `x` as a signed integer.
pub fn sint(x: u128, w: u32) -> i128 {
    if w == 0 || w >= 128 {
        return x as i128;
    }
    let s = 128 - w;
    ((x << s) as i128) >> s
}

fn amount(n: i128) -> u32 {
    u32::try_from(n).unwrap_or(u32::MAX)
}

fn mask(w: u32) -> u128 {
    if w >= 128 {
        u128::MAX
    } else {
        (1u128 << w) - 1
    }
}

/// Logical `x >> n`.
pub fn lshr(x: u128, n: i128) -> u128 {
    x.checked_shr(amount(n)).unwrap_or(0)
}

/// `x << n` within `w` bits.
pub fn shl(x: u128, n: i128, w: u32) -> u128 {
    x.checked_shl(amount(n)).unwrap_or(0) & mask(w)
}
