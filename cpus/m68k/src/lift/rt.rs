//! The state the generated templates run against: guest registers with
//! pending writes, the bus (loads in order, stores deferred to the block
//! end so every guard precedes every effect), the instruction stream known
//! when lifting, exception sites, and the clocks of the block.
//!
//! This is the template state of the IR-interpreter checker
//! (`tests/sst.rs`); the guest lifter's state builds on it.

use std::collections::HashMap;

use relift_ir::{BinOp, Builder, Endian, Order, Reg, Value, Width};

use super::LiftError;
use crate::regs::{self, CYC, PSTATE};

/// Exception-site guard codes are `SITE + k`.
pub const SITE: u32 = 0x100;
/// Sites inside a shared exception template are `XSITE + k`.
pub const XSITE: u32 = 0x200;

#[derive(Clone, Debug)]
pub struct Access {
    /// A write.
    pub write: bool,
    /// Bytes.
    pub size: u32,
    /// Under a run-time guard.
    pub guarded: bool,
}

/// The template state of one lift.
pub struct St {
    /// The instruction's address.
    pub pc: u32,
    code: HashMap<u32, u16>,
    cur: HashMap<Reg, Value>,
    stores: Vec<(Value, Value, Option<Value>)>,
    /// The exception site this lift takes, after its guard left the first.
    pub take: Option<u32>,
    dead: bool,
    /// The next PC the block ends with.
    pub next: Option<Value>,
    cyc_k: u32,
    cyc_d: Vec<(Value, Option<Value>)>,
    /// The bus accesses in lift order.
    pub bus: Vec<Access>,
    /// The inputs of the exception template being lifted.
    xin: Vec<Value>,
    /// The exception-template site this lift takes.
    pub xtake: Option<u32>,
    /// The vector of the exception the lift took, if any.
    pub took_vec: Option<u32>,
}

impl St {
    /// The state for a lift of the instruction at `pc`, with the
    /// instruction-stream words `code` (24-bit addresses), taking site
    /// `take`.
    #[must_use]
    pub fn new(pc: u32, code: HashMap<u32, u16>, take: Option<u32>) -> St {
        St {
            pc,
            code,
            cur: HashMap::new(),
            stores: Vec::new(),
            take,
            dead: false,
            next: None,
            cyc_k: 0,
            cyc_d: Vec::new(),
            bus: Vec::new(),
            xin: Vec::new(),
            xtake: None,
            took_vec: None,
        }
    }

    /// The current value of `r`.
    pub fn get(&mut self, b: &mut Builder, r: Reg) -> Value {
        if let Some(v) = self.cur.get(&r) {
            return *v;
        }
        b.get(r)
    }

    /// Writes `v` to `r` where `g` holds.
    pub fn set(&mut self, b: &mut Builder, r: Reg, v: Value, g: Option<Value>) {
        if self.dead {
            return;
        }
        let v = match g {
            Some(g) => {
                let old = self.get(b, r);
                b.select(g, v, old)
            }
            None => v,
        };
        self.cur.insert(r, v);
    }

    /// Data register `n`.
    pub fn d(&mut self, b: &mut Builder, n: u32) -> Value {
        self.get(b, regs::dreg(n))
    }

    /// Writes data register `n`.
    pub fn set_d(&mut self, b: &mut Builder, n: u32, v: Value, g: Option<Value>) {
        self.set(b, regs::dreg(n), v, g);
    }

    /// Address register `n` (0-6).
    pub fn a(&mut self, b: &mut Builder, n: u32) -> Value {
        self.get(b, regs::areg(n))
    }

    /// Writes address register `n` (0-6).
    pub fn set_a(&mut self, b: &mut Builder, n: u32, v: Value, g: Option<Value>) {
        self.set(b, regs::areg(n), v, g);
    }

    /// A read of `size` bytes on the 24-bit bus.
    pub fn read(
        &mut self,
        b: &mut Builder,
        addr: Value,
        size: u32,
        _fc: Value,
        g: Option<Value>,
    ) -> Value {
        if self.dead {
            return b.konst(Width::new(size * 8), 0);
        }
        self.bus.push(Access {
            write: false,
            size,
            guarded: g.is_some(),
        });
        b.load(addr, Width::new(size * 8), Endian::Big, Order::Plain)
    }

    /// A write of `size` bytes, deferred to [`St::finish`].
    pub fn write(
        &mut self,
        b: &mut Builder,
        addr: Value,
        size: u32,
        _fc: Value,
        v: Value,
        g: Option<Value>,
    ) {
        if self.dead {
            return;
        }
        let _ = b;
        self.bus.push(Access {
            write: true,
            size,
            guarded: g.is_some(),
        });
        self.stores.push((addr, v, g));
    }

    /// The instruction-stream word at `addr`.
    #[must_use]
    pub fn iword(&self, addr: u128) -> u128 {
        u128::from(*self.code.get(&(addr as u32 & 0xFF_FFFF)).unwrap_or(&0))
    }

    /// An exception site: in the first lift a guard that leaves the block
    /// when the site's condition holds; in the lift that takes it, true.
    pub fn site(&mut self, b: &mut Builder, k: u32, g: Option<Value>) -> bool {
        if self.dead {
            return false;
        }
        if self.take == Some(k) {
            return true;
        }
        let c = match g {
            Some(c) => c,
            None => b.konst(Width::W1, 1),
        };
        b.guard(c, SITE + k);
        false
    }

    /// An exception site taken: runs the shared exception template of
    /// vector `vn` with the site's inputs.
    pub fn exc(&mut self, b: &mut Builder, vn: u32, xs: &[Value]) -> Result<(), LiftError> {
        if self.dead {
            return Ok(());
        }
        self.xin = xs
            .iter()
            .map(|v| {
                if b.width(*v) == Width::W32 {
                    *v
                } else {
                    b.zext(*v, Width::W32)
                }
            })
            .collect();
        self.took_vec = Some(vn);
        let f =
            super::exc_template(vn as u8).ok_or(LiftError::Unsupported(super::Encoding(0x8000)))?;
        f(vn, b, self)
    }

    /// Input `k` of the exception site being taken.
    pub fn xin(&mut self, _b: &mut Builder, k: u32) -> Value {
        self.xin[k as usize]
    }

    /// An exception site inside an exception template (a fault while
    /// stacking the frame).
    pub fn xsite(&mut self, b: &mut Builder, k: u32, g: Option<Value>) -> bool {
        if self.dead {
            return false;
        }
        if self.xtake == Some(k) {
            return true;
        }
        let c = match g {
            Some(c) => c,
            None => b.konst(Width::W1, 1),
        };
        b.guard(c, XSITE + k);
        false
    }

    /// Ends the lift after an exception was taken.
    pub fn exc_done(&mut self) {
        self.dead = true;
    }

    /// The next PC, where `g` holds.
    pub fn end(&mut self, b: &mut Builder, x: Value, g: Option<Value>) {
        if self.dead {
            return;
        }
        self.next = Some(match (g, self.next) {
            (Some(c), Some(old)) => b.select(c, x, old),
            _ => x,
        });
    }

    /// Writes PROC_STATE.
    pub fn proc_state(&mut self, b: &mut Builder, i: u32, g: Option<Value>) {
        let v = b.konst(Width::new(2), u128::from(i));
        self.set(b, PSTATE, v, g);
    }

    /// Adds `n` clocks (negative to take back).
    pub fn cycles(&mut self, n: i128) {
        if !self.dead {
            self.cyc_k = self.cyc_k.wrapping_add(n as i32 as u32);
        }
    }

    /// Adds the run-time clocks `v` where `g` holds.
    pub fn cycles_dyn(&mut self, b: &mut Builder, v: Value, g: Option<Value>) {
        if self.dead {
            return;
        }
        let _ = b;
        self.cyc_d.push((v, g));
    }

    /// Emits the deferred stores, the clocks and the register writes.
    pub fn finish(&mut self, b: &mut Builder) {
        for (a, v, g) in std::mem::take(&mut self.stores) {
            let v = match g {
                Some(c) => {
                    let w = b.width(v);
                    let old = b.load(a, w, Endian::Big, Order::Plain);
                    b.select(c, v, old)
                }
                None => v,
            };
            b.store(a, v, Endian::Big, Order::Plain);
        }
        let mut cyc = b.konst(Width::W32, u128::from(self.cyc_k));
        for (v, g) in std::mem::take(&mut self.cyc_d) {
            let v = if b.width(v) == Width::W32 {
                v
            } else {
                b.zext(v, Width::W32)
            };
            let v = match g {
                Some(c) => {
                    let z = b.konst(Width::W32, 0);
                    b.select(c, v, z)
                }
                None => v,
            };
            cyc = b.bin(BinOp::Add, cyc, v);
        }
        self.cur.insert(CYC, cyc);
        let mut ks: Vec<(Reg, Value)> = self.cur.iter().map(|(k, v)| (*k, *v)).collect();
        ks.sort_by_key(|(k, _)| k.0);
        for (k, v) in ks {
            b.set(k, v);
        }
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

/// `x << n` within `w` bits.
pub fn shl(x: u128, n: i128, w: u32) -> u128 {
    x.checked_shl(n.clamp(0, 255) as u32).unwrap_or(0) & mask(w)
}
