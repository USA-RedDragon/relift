use relift_ir::{Builder, Endian, Order, Value, Width};

use super::super::regs;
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

    pub(super) fn load(
        &self,
        b: &mut Builder,
        addr: Value,
        n: u32,
        linked: bool,
        guard: Option<Value>,
    ) -> Value {
        debug_assert!(!linked && self.core.guard(b, guard).is_none());
        let addr = b.trunc(addr, b.addr_width());
        b.load(addr, Width::new(8 * n), self.endian, Order::Plain)
    }

    pub(super) fn store(
        &self,
        b: &mut Builder,
        addr: Value,
        n: u32,
        value: Value,
        guard: Option<Value>,
    ) {
        debug_assert!(self.core.guard(b, guard).is_none());
        let addr = b.trunc(addr, b.addr_width());
        let value = b.trunc(value, Width::new(8 * n));
        b.store(addr, value, self.endian, Order::Plain);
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
