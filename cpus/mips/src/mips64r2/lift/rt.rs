use relift_ir::{BinOp, Builder, Endian, Order, Value, Width};

use super::super::regs;
use super::{LOAD_PART, STORE_PART};
use crate::common::rt::Core;
pub(super) use crate::common::rt::{Exc, Target, sext, sint};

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

    pub(super) fn reg(&mut self, b: &mut Builder, name: &str) -> Value {
        let reg = regs::file().find(name).expect("Sail register has a slot");
        self.core.get(b, reg)
    }

    pub(super) fn fpr(&mut self, b: &mut Builder, n: u8) -> Value {
        self.core.get(b, regs::fpr(n))
    }

    pub(super) fn set_fpr(&mut self, b: &mut Builder, n: u8, v: Value, g: Option<Value>) {
        self.core.set(b, regs::fpr(n), v, g);
    }

    pub(super) fn fp(
        &mut self,
        b: &mut Builder,
        op: u32,
        fmt: u32,
        x: Value,
        y: Value,
        _: Option<Value>,
    ) -> Value {
        debug_assert_eq!(fmt, 0x10);
        let (op, width) =
            crate::vr4300::lift::rt::fp_op(op, false, Width::W32).expect("Sail single operation");
        let args = [b.trunc(x, width), b.trunc(y, width)];
        let result = b.fp(op, &args[..op.arity()], width);
        b.zext(result, Width::W64)
    }

    pub(super) fn gpr(&mut self, b: &mut Builder, n: u8) -> Value {
        if n == 0 {
            b.konst(Width::W64, 0)
        } else {
            self.core.get(b, regs::gpr(n))
        }
    }

    pub(super) fn set_gpr(&mut self, b: &mut Builder, n: u8, v: Value, g: Option<Value>) {
        if n != 0 {
            self.core.set(b, regs::gpr(n), v, g);
        }
    }

    pub(super) fn branch(&mut self, b: &mut Builder, target: Target, g: Option<Value>) {
        let target = match target {
            Target::Const(addr) => Target::Const(addr & b.addr_width().mask() as u64),
            Target::Dynamic(value) => Target::Dynamic(b.trunc(value, b.addr_width())),
        };
        self.core.branch(b, target, g);
    }

    pub(super) fn delay_slot(&mut self, _: &mut Builder, _: Option<Value>) {
        self.core.delay_slot();
    }

    pub(super) fn partial_range(
        &self,
        b: &mut Builder,
        addr: Value,
        left: bool,
        bytes: u32,
    ) -> (Value, Value) {
        let width = b.addr_width();
        let addr = b.trunc(addr, width);
        let off = b.extract(addr, 0, Width::new(bytes.trailing_zeros()));
        let off = b.zext(off, Width::W128);
        if left == (self.endian == Endian::Little) {
            let mask = b.konst(width, width.mask() & !u128::from(bytes - 1));
            let start = b.and(addr, mask);
            let start = b.zext(start, Width::W64);
            let one = b.konst(Width::W128, 1);
            (start, b.bin(BinOp::Add, off, one))
        } else {
            let start = b.zext(addr, Width::W64);
            let size = b.konst(Width::W128, u128::from(bytes));
            (start, b.bin(BinOp::Sub, size, off))
        }
    }

    pub(super) fn load(
        &self,
        b: &mut Builder,
        addr: Value,
        n: u32,
        linked: bool,
        guard: Option<Value>,
    ) -> Value {
        debug_assert!(!linked);
        let addr = b.trunc(addr, b.addr_width());
        let width = Width::new(8 * n);
        if let Some(g) = self.core.guard(b, guard) {
            b.intrinsic(LOAD_PART[n as usize - 1], &[g, addr], Some(width))
        } else {
            b.load(addr, width, self.endian, Order::Plain)
        }
    }

    pub(super) fn store(
        &self,
        b: &mut Builder,
        addr: Value,
        n: u32,
        value: Value,
        guard: Option<Value>,
    ) {
        let addr = b.trunc(addr, b.addr_width());
        let value = b.trunc(value, Width::new(8 * n));
        if let Some(g) = self.core.guard(b, guard) {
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
