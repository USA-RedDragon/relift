use relift_ir::{Builder, Endian, Order, Value, Width};

use super::super::regs;
use crate::common::rt::Core;
pub(super) use crate::common::rt::{Exc, Target, sext};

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

    pub(super) fn load(
        &self,
        b: &mut Builder,
        addr: Value,
        n: u32,
        _: bool,
        _: Option<Value>,
    ) -> Value {
        let addr = b.trunc(addr, Width::W32);
        b.load(addr, Width::new(8 * n), self.endian, Order::Plain)
    }

    pub(super) fn store(
        &self,
        b: &mut Builder,
        addr: Value,
        n: u32,
        value: Value,
        _: Option<Value>,
    ) {
        let addr = b.trunc(addr, Width::W32);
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
