use relift_ir::{BinOp, Builder, Endian, Order, Value, Width};

use super::super::regs;
use super::{LOAD_PART, STORE_PART};
use crate::common::rt::Core;
pub(super) use crate::common::rt::{Exc, Target, lshr, sext, shl, sint};

pub(super) struct St {
    pub(super) core: Core,
    pub(super) endian: Endian,
    pub(super) syscall: bool,
}

impl St {
    pub(super) fn pc(&self) -> u128 {
        self.core.pc()
    }

    pub(super) fn in_delay(&self) -> bool {
        self.core.in_delay()
    }

    pub(super) fn fpr(&mut self, b: &mut Builder, n: u8) -> Value {
        let v = self.core.get(b, regs::fpr(n));
        b.zext(v, Width::W64)
    }

    pub(super) fn set_fpr(&mut self, b: &mut Builder, n: u8, v: Value, g: Option<Value>) {
        let v = b.trunc(v, Width::W32);
        self.core.set(b, regs::fpr(n), v, g);
    }

    pub(super) fn fp(
        &mut self,
        b: &mut Builder,
        op: u32,
        fmt: u32,
        x: Value,
        y: Value,
        g: Option<Value>,
    ) -> Value {
        crate::user_fp::State {
            core: &mut self.core,
            status: regs::FCR31,
        }
        .fp(b, op, fmt, x, y, g)
    }

    pub(super) fn fp_trap(&mut self, b: &mut Builder, rt: u8, g: Option<Value>) {
        crate::user_fp::State {
            core: &mut self.core,
            status: regs::FCR31,
        }
        .trap(b, rt, g);
    }

    pub(super) fn fp_cmp(
        &mut self,
        b: &mut Builder,
        cond: u32,
        fmt: u32,
        x: Value,
        y: Value,
        g: Option<Value>,
    ) {
        crate::user_fp::State {
            core: &mut self.core,
            status: regs::FCR31,
        }
        .compare(b, cond, fmt, x, y, g);
    }

    pub(super) fn gpr(&mut self, b: &mut Builder, n: u8) -> Value {
        if n == 0 {
            b.konst(Width::W64, 0)
        } else {
            let v = self.core.get(b, regs::gpr(n));
            b.sext(v, Width::W64)
        }
    }

    pub(super) fn set_gpr(&mut self, b: &mut Builder, n: u8, v: Value, g: Option<Value>) {
        if n != 0 {
            let v = b.trunc(v, Width::W32);
            self.core.set(b, regs::gpr(n), v, g);
        }
    }

    pub(super) fn reg(&mut self, b: &mut Builder, name: &str) -> Value {
        let reg = regs::file().find(name).expect("Sail register has a slot");
        let v = self.core.get(b, reg);
        if reg == regs::FCR31 {
            v
        } else {
            b.sext(v, Width::W64)
        }
    }

    pub(super) fn set_reg(&mut self, b: &mut Builder, name: &str, v: Value, g: Option<Value>) {
        let reg = regs::file().find(name).expect("Sail register has a slot");
        let v = if reg == regs::FCR31 {
            v
        } else {
            b.trunc(v, Width::W32)
        };
        self.core.set(b, reg, v, g);
    }

    pub(super) fn div_zero(&mut self, b: &mut Builder, condition: Option<Value>) {
        let bad = condition.unwrap_or_else(|| b.konst(Width::W1, 1));
        let code = super::DIVISION_BY_ZERO | self.core.delay_flag();
        self.core.exit_if(b, bad, None, code);
    }

    pub(super) fn branch(&mut self, b: &mut Builder, target: Target, g: Option<Value>) {
        let target = match target {
            Target::Const(addr) => Target::Const(u64::from(addr as u32)),
            Target::Dynamic(v) => Target::Dynamic(b.trunc(v, Width::W32)),
        };
        self.core.branch(b, target, g);
    }

    pub(super) fn delay_slot(&mut self, _: &mut Builder, _: Option<Value>) {
        self.core.delay_slot();
    }

    pub(super) fn annul(&mut self, b: &mut Builder, _: u64, g: Option<Value>) {
        self.core.annul(b, g);
    }

    pub(super) fn sync(&self, b: &mut Builder, g: Option<Value>) {
        if let Some(g) = self.core.guard(b, g) {
            b.intrinsic(super::SYNC_IF, &[g], None);
        } else {
            b.fence(Order::SeqCst);
        }
    }

    pub(super) fn partial_range(&self, b: &mut Builder, addr: Value, left: bool) -> (Value, Value) {
        let addr = b.trunc(addr, Width::W32);
        let off = b.extract(addr, 0, Width::new(2));
        let off = b.zext(off, Width::W128);
        if left == (self.endian == Endian::Little) {
            let mask = b.konst(Width::W32, u128::from(!3_u32));
            let start = b.and(addr, mask);
            let start = b.zext(start, Width::W64);
            let one = b.konst(Width::W128, 1);
            (start, b.bin(BinOp::Add, off, one))
        } else {
            let start = b.zext(addr, Width::W64);
            let four = b.konst(Width::W128, 4);
            (start, b.bin(BinOp::Sub, four, off))
        }
    }

    pub(super) fn load(
        &self,
        b: &mut Builder,
        addr: Value,
        n: u32,
        linked: bool,
        g: Option<Value>,
    ) -> Value {
        let addr = b.trunc(addr, Width::W32);
        let width = Width::new(8 * n);
        if linked {
            debug_assert!(self.core.guard(b, g).is_none());
            b.load_exclusive(addr, width, self.endian, Order::Plain)
        } else if let Some(g) = self.core.guard(b, g) {
            b.intrinsic(LOAD_PART[n as usize - 1], &[g, addr], Some(width))
        } else {
            b.load(addr, width, self.endian, Order::Plain)
        }
    }

    pub(super) fn store_cond(
        &self,
        b: &mut Builder,
        addr: Value,
        n: u32,
        value: Value,
        g: Option<Value>,
    ) -> Value {
        debug_assert!(self.core.guard(b, g).is_none());
        let addr = b.trunc(addr, Width::W32);
        let value = b.trunc(value, Width::new(8 * n));
        b.store_exclusive(addr, value, self.endian, Order::Plain)
    }

    pub(super) fn store(
        &self,
        b: &mut Builder,
        addr: Value,
        n: u32,
        value: Value,
        g: Option<Value>,
    ) {
        let addr = b.trunc(addr, Width::W32);
        let value = b.trunc(value, Width::new(8 * n));
        if let Some(g) = self.core.guard(b, g) {
            b.intrinsic(STORE_PART[n as usize - 1], &[g, addr, value], None);
        } else {
            b.store(addr, value, self.endian, Order::Plain);
        }
    }

    pub(super) fn exception(
        &mut self,
        b: &mut Builder,
        e: Exc,
        _: Option<Value>,
        g: Option<Value>,
    ) {
        if e == Exc::Sys {
            self.syscall = true;
        } else {
            self.core.exception(b, e, g);
        }
    }
}
