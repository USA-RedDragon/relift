//! The state the generated templates run against: guest registers with
//! pending writes, the bus (loads in order, stores deferred to the block
//! end so every guard precedes every effect), the instruction stream known
//! when lifting, exception sites, and the clocks of the block.
//!
//! This is the template state of the IR-interpreter checker
//! (`tests/sst.rs`); the guest lifter's state builds on it.

use std::collections::HashMap;

use relift_ir::{BinOp, Builder, Endian, IoKind, Order, Reg, Value, Width};

use super::LiftError;
use crate::regs::{self, CYC, PSTATE};

/// Exception-site guard codes are `SITE + k`.
pub const SITE: u32 = 0x100;
/// Sites inside a shared exception template are `XSITE + k`.
pub const XSITE: u32 = 0x200;

/// The bits of a run-time clock count the bus mode ticks one by one: a
/// count from the overlay's timing (a shift, a multiply, a divide, CHK) is
/// below 2^12.
const DYN_BITS: u32 = 12;

/// One bus access the template made.
#[derive(Clone, Debug)]
pub struct Access {
    /// A write.
    pub write: bool,
    /// Bytes.
    pub size: u32,
    /// Under a run-time guard.
    pub guarded: bool,
    /// The constant clocks of the instruction before the access starts.
    pub at: u32,
    /// Whether run-time clocks were charged before it.
    pub dynamic: bool,
}

/// How a lift emits the bus and the clock.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Bus {
    /// The IR-interpreter checker's form: plain loads in order, stores
    /// deferred to the block end, the clocks summed into
    /// [`regs::CYC`](crate::regs::CYC).
    #[default]
    Check,
    /// The guest form: every access an `IoLoad` or `IoStore` of kind `Any`
    /// in order, the clock advanced by `Tick` and `TickIf` up to the start
    /// of each access, and the rest at the end. The IR puts every guard
    /// before the first effect, so a template with exception sites runs
    /// twice into one block: a probe pass ([`St::probe`]) that emits only
    /// the sites' guards, its reads plain loads of memory, then the pass
    /// with the effects, in which a site is taken only where the lift
    /// takes it.
    Io,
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
    /// How the bus and the clock are emitted.
    pub mode: Bus,
    tick_k: i64,
    tick_d: Vec<(Value, Option<Value>)>,
    ticked: i64,
    dyn_seen: bool,
    /// The intrinsics the template called, by name.
    pub calls: Vec<&'static str>,
    stop: bool,
    ext: std::cell::Cell<u32>,
    /// The first of the bus form's two passes: only the exception
    /// sites' guards, over plain loads (see [`Bus::Io`]).
    pub probe: bool,
    /// The address bits of the instruction stream: 24 on the 68000, 32
    /// on the SCC68070.
    pub code_mask: u32,
    /// The CPU whose exception frames an exception the template takes
    /// stacks.
    pub variant: super::Variant,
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
            mode: Bus::Check,
            tick_k: 0,
            tick_d: Vec::new(),
            ticked: 0,
            dyn_seen: false,
            calls: Vec::new(),
            stop: false,
            ext: std::cell::Cell::new(0),
            probe: false,
            code_mask: 0xFF_FFFF,
            variant: super::Variant::M68000,
        }
    }

    /// The bytes of extension words the template read after the
    /// operation word.
    #[must_use]
    pub fn ext_bytes(&self) -> u16 {
        self.ext.get() as u16
    }

    /// The constant clocks charged so far.
    fn clock_k(&self) -> i64 {
        match self.mode {
            Bus::Check => i64::from(self.cyc_k as i32),
            Bus::Io => self.ticked + self.tick_k,
        }
    }

    /// Ticks the pending clocks but `keep` (the bus mode). The run-time clocks
    /// pending are ticked one bit at a time, with the constant part, and a
    /// negative total (a fault's take-back) ticks nothing.
    fn flush(&mut self, b: &mut Builder, keep: i64) {
        let n = self.tick_k - keep;
        let d = std::mem::take(&mut self.tick_d);
        if d.is_empty() {
            if n > 0 {
                if !self.probe {
                    b.tick(n as u32);
                }
                self.ticked += n;
                self.tick_k = keep;
            }
            return;
        }
        self.ticked += n;
        self.tick_k = keep;
        if self.probe {
            return;
        }
        let mut sum = b.konst(Width::W32, u128::from(n as i32 as u32));
        for (v, g) in d {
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
            sum = b.bin(BinOp::Add, sum, v);
        }
        let neg = b.bit(sum, 31);
        let z = b.konst(Width::W32, 0);
        let sum = b.select(neg, z, sum);
        for k in 0..DYN_BITS {
            let bit = b.bit(sum, k);
            b.tick_if(bit, 1 << k);
        }
    }

    /// Ticks up to the start of an access of `size` bytes under `g`. An
    /// unguarded access keeps its own bus cycle pending; a guarded one's
    /// cycle is the run-time clock the template charged under the same
    /// guard just before it, which stays pending past the ticks.
    fn flush_access(&mut self, b: &mut Builder, size: u32, g: Option<Value>) {
        let own = match (g, self.tick_d.last()) {
            (Some(c), Some((_, Some(d)))) if *d == c => self.tick_d.pop(),
            _ => None,
        };
        match own {
            Some(x) => {
                self.flush(b, 0);
                self.tick_d.push(x);
            }
            None => self.flush(b, if size == 4 { 8 } else { 4 }),
        }
    }

    fn record(&mut self, write: bool, size: u32, g: Option<Value>) {
        if self.probe {
            return;
        }
        let cost = if size == 4 { 8 } else { 4 };
        self.bus.push(Access {
            write,
            size,
            guarded: g.is_some(),
            at: (self.clock_k() - cost).max(0) as u32,
            dynamic: self.dyn_seen,
        });
    }

    /// An intrinsic call: `STOP`, `RESET` or `TAS`'s locked cycle.
    pub fn call(
        &mut self,
        b: &mut Builder,
        name: &'static str,
        args: &[Value],
        width: Option<Width>,
    ) -> Option<Value> {
        if self.dead {
            return width.map(|w| b.konst(w, 0));
        }
        self.calls.push(name);
        if self.mode == Bus::Check || self.probe {
            return width.map(|w| b.konst(w, 0));
        }
        self.flush(b, 0);
        let v = b.intrinsic(name, args, width);
        width.map(|_| v)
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
        self.record(false, size, g);
        if self.probe {
            return b.load(addr, Width::new(size * 8), Endian::Big, Order::Plain);
        }
        if self.mode == Bus::Io {
            self.flush_access(b, size, g);
            return b.io_load(addr, Width::new(size * 8), Endian::Big, IoKind::Any);
        }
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
        self.record(true, size, g);
        if self.mode == Bus::Io {
            if self.probe {
                return;
            }
            self.flush_access(b, size, g);
            let v = match g {
                Some(c) => {
                    let w = b.width(v);
                    let old = b.io_load(addr, w, Endian::Big, IoKind::Any);
                    b.select(c, v, old)
                }
                None => v,
            };
            b.io_store(addr, v, Endian::Big, IoKind::Any);
            return;
        }
        self.stores.push((addr, v, g));
    }

    /// The instruction-stream word at `addr`.
    #[must_use]
    pub fn iword(&self, addr: u128) -> u128 {
        let off = (addr as u32).wrapping_sub(self.pc) & self.code_mask;
        if (2..0x20).contains(&off) {
            self.ext.set(self.ext.get().max(off));
        }
        u128::from(*self.code.get(&(addr as u32 & self.code_mask)).unwrap_or(&0))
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
        if self.mode == Bus::Io && !self.probe {
            return false;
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
        let f = super::exc_form_of(self.variant, vn as u16)
            .ok_or(LiftError::Unsupported(super::Encoding(0x8000)))?;
        f(vn, b, self)
    }

    /// STOP's wait for an interrupt, after the instruction's clocks: the
    /// [`STOP`](super::STOP) intrinsic with the new mask, at the block end.
    pub fn stop(&mut self, b: &mut Builder, _g: Option<Value>) {
        if !self.dead {
            self.stop = true;
            let _ = b;
        }
    }

    /// RESET's reset line: the [`RESET`](super::RESET) intrinsic.
    pub fn reset(&mut self, b: &mut Builder, _g: Option<Value>) {
        self.call(b, super::RESET, &[], None);
    }

    /// TAS's locked read-modify-write of the byte at `addr`: gives the byte
    /// read. The checker form reads it and writes it back with bit 7 set
    /// (the write recorded 6 clocks after the read); the bus form is the
    /// [`TAS`](super::TAS) intrinsic, at the read's cycle.
    pub fn tas(&mut self, b: &mut Builder, addr: Value, g: Option<Value>) -> Value {
        if self.dead {
            return b.konst(Width::W8, 0);
        }
        if self.probe {
            return b.load(addr, Width::W8, Endian::Big, Order::Plain);
        }
        if self.mode == Bus::Io {
            self.record(false, 1, g);
            self.cycles(6);
            self.record(true, 1, g);
            self.cycles(-6);
            self.calls.push(super::TAS);
            self.flush(b, 4);
            return b.intrinsic(super::TAS, &[addr], Some(Width::W8));
        }
        let fc = b.konst(Width::new(3), 5);
        let v = self.read(b, addr, 1, fc, g);
        let k = b.konst(Width::W8, 0x80);
        let w = b.or(v, k);
        self.cycles(6);
        self.write(b, addr, 1, fc, w, g);
        self.cycles(-6);
        v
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
        if self.mode == Bus::Io && !self.probe {
            return false;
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
            self.tick_k += n as i64;
        }
    }

    /// Adds the run-time clocks `v` where `g` holds.
    pub fn cycles_dyn(&mut self, b: &mut Builder, v: Value, g: Option<Value>) {
        if self.dead {
            return;
        }
        let _ = b;
        self.dyn_seen = true;
        self.cyc_d.push((v, g));
        self.tick_d.push((v, g));
    }

    /// Emits the deferred stores, the clocks and the register writes.
    pub fn finish(&mut self, b: &mut Builder) {
        if self.mode == Bus::Io {
            self.flush(b, 0);
            if self.stop {
                let ipl = self.get(b, regs::IPL);
                self.call(b, super::STOP, &[ipl], None);
            }
            let mut ks: Vec<(Reg, Value)> = self.cur.iter().map(|(k, v)| (*k, *v)).collect();
            ks.sort_by_key(|(k, _)| k.0);
            for (k, v) in ks {
                b.set(k, v);
            }
            return;
        }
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
