//! What the generated templates call: the registers as the instruction
//! sees them and its local store accesses. The hand-written side of the cut
//! line (`cpus/spu/gen/src/cut.rs`); it holds no instruction semantics.

use relift_ir::{Builder, Endian, Order, Reg, Value, Width};

use crate::regs;

/// Where a branch goes.
#[derive(Clone, Copy, Debug)]
pub enum Target {
    /// A known local store address.
    Const(u32),
    /// An address computed in the block (32 bits).
    Dynamic(Value),
}

/// The guest state of one instruction while its template runs.
pub struct St {
    pc: u32,
    cur: Vec<Option<Value>>,
    pub(super) branch: Option<(Target, Option<Value>)>,
    pub(super) stop: Option<u32>,
    pub(super) bad: Option<&'static str>,
}

impl St {
    /// The state of the instruction at local store address `pc`.
    pub fn new(pc: u32) -> St {
        St {
            pc,
            cur: Vec::new(),
            branch: None,
            stop: None,
            bad: None,
        }
    }

    /// The instruction's local store address.
    pub fn pc(&self) -> u128 {
        u128::from(self.pc)
    }

    /// The current value of slot `r`.
    pub fn get(&mut self, b: &mut Builder, r: Reg) -> Value {
        if let Some(Some(v)) = self.cur.get(r.index()) {
            return *v;
        }
        b.get(r)
    }

    /// Writes `v` to slot `r`, under the condition `g` when given.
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

    /// A write of the next PC: a branch to `t`, taken when `g` is 1.
    pub fn branch(&mut self, _b: &mut Builder, t: Target, g: Option<Value>) {
        self.branch = Some((t, g));
    }

    /// A halt whose condition holds (`g`, or always): the SPU stops at the
    /// instruction, a guard to the runtime with [`super::HALT`].
    pub fn halt(&mut self, b: &mut Builder, g: Option<Value>) {
        let c = match g {
            Some(g) => g,
            None => b.konst(Width::W1, 1),
        };
        b.guard(c, super::HALT);
    }

    /// `stop` and `stopd`: the SPU stops after the instruction with the
    /// signal `sig`.
    pub fn stop(&mut self, _b: &mut Builder, sig: u32, g: Option<Value>) {
        if g.is_some() {
            self.bad = Some("a stop under a run-time condition");
        }
        self.stop = Some(sig);
    }

    /// `rdch`: the runtime's channel `ca` (it may wait).
    pub fn rdch(&mut self, b: &mut Builder, ca: u8, g: Option<Value>) -> Value {
        if g.is_some() {
            self.bad = Some("a channel read under a run-time condition");
        }
        let k = b.konst(Width::W8, u128::from(ca));
        b.intrinsic(super::RDCH, &[k], Some(Width::W128))
    }

    /// `wrch`: writes `v` to the runtime's channel `ca` (it may wait).
    pub fn wrch(&mut self, b: &mut Builder, ca: u8, v: Value, g: Option<Value>) {
        if g.is_some() {
            self.bad = Some("a channel write under a run-time condition");
        }
        let k = b.konst(Width::W8, u128::from(ca));
        b.intrinsic(super::WRCH, &[k, v], None);
    }

    /// `rchcnt`: the count of channel `ca`.
    pub fn rchcnt(&mut self, b: &mut Builder, ca: u8, g: Option<Value>) -> Value {
        if g.is_some() {
            self.bad = Some("a channel count under a run-time condition");
        }
        let k = b.konst(Width::W8, u128::from(ca));
        b.intrinsic(super::RCHCNT, &[k], Some(Width::W32))
    }

    /// `bisled`'s external condition: 1 when an SPU event is pending.
    pub fn ext_cond(&mut self, b: &mut Builder, g: Option<Value>) -> Value {
        if g.is_some() {
            self.bad = Some("an external condition under a run-time condition");
        }
        b.intrinsic(super::EXT_COND, &[], Some(Width::W1))
    }

    /// An indirect branch's E (`enable`) or D bit, applied when the branch
    /// is taken (`g`, or always).
    pub fn set_interrupts(&mut self, b: &mut Builder, enable: bool, g: Option<Value>) {
        let c = match g {
            Some(g) => b.zext(g, Width::W8),
            None => b.konst(Width::W8, 1),
        };
        let e = b.konst(Width::W8, u128::from(enable));
        b.intrinsic(super::SET_INTERRUPTS, &[c, e], None);
    }

    /// One slot of extended-range arithmetic: the pure intrinsic
    /// [`crate::fpcore::FEXT`].
    pub fn fp_ext(
        &mut self,
        b: &mut Builder,
        op: u8,
        x: Value,
        y: Value,
        z: Value,
        k: Value,
    ) -> Value {
        let o = b.konst(Width::W8, u128::from(op));
        b.intrinsic(crate::fpcore::FEXT, &[o, x, y, z, k], Some(Width::new(36)))
    }

    /// One doubleword slot of double precision in rounding mode `rn`: the
    /// pure intrinsic [`crate::fpcore::FDBL`].
    pub fn fp_dbl(
        &mut self,
        b: &mut Builder,
        op: u8,
        x: Value,
        y: Value,
        z: Value,
        rn: Value,
    ) -> Value {
        let o = b.konst(Width::W8, u128::from(op));
        let m = b.zext(rn, Width::W8);
        b.intrinsic(crate::fpcore::FDBL, &[o, x, y, z, m], Some(Width::new(70)))
    }

    /// Leaves through [`super::FP_UNKNOWN`] when `g` holds (or always).
    pub fn fp_unknown(&mut self, b: &mut Builder, g: Option<Value>) {
        let c = match g {
            Some(g) => g,
            None => b.konst(Width::W1, 1),
        };
        b.guard(c, super::FP_UNKNOWN);
    }

    /// Leaves through [`super::INVALID`] when `g` holds (or always).
    pub fn invalid(&mut self, b: &mut Builder, g: Option<Value>) {
        let c = match g {
            Some(g) => g,
            None => b.konst(Width::W1, 1),
        };
        b.guard(c, super::INVALID);
    }

    /// `sync` and `dsync`.
    pub fn sync(&mut self, b: &mut Builder, g: Option<Value>) {
        if g.is_some() {
            self.bad = Some("a sync under a run-time condition");
            return;
        }
        b.fence(Order::SeqCst);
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
