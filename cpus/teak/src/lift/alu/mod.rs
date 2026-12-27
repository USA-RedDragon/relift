use super::*;
use relift_ir::{BinOp, CmpOp, UnOp, Value as V};
use std::cell::RefCell;
mod address;
mod arithmetic;
mod context;
mod indirect;
mod modify;
mod moves;
mod pairs;
mod product;
mod registers;
mod repeat;
mod shift;
mod stack;
mod viterbi;

pub(super) const ACC: [Reg; 4] = [B0, B1, A0, A1];
pub(super) const RN: [Reg; 8] = [R0, R1, R2, R3, R4, R5, R6, R7];

pub(super) struct State<'a> {
    b: RefCell<&'a mut Builder>,
    pending: RefCell<Vec<(Reg, V)>>,
}
impl Drop for State<'_> {
    fn drop(&mut self) {
        for (r, v) in self.pending.get_mut().drain(..) {
            self.b.get_mut().set(r, v);
        }
    }
}
impl<'a> State<'a> {
    pub(super) fn new(b: &'a mut Builder) -> Self {
        Self {
            b: RefCell::new(b),
            pending: RefCell::new(Vec::new()),
        }
    }
    fn get(&self, r: Reg) -> V {
        self.pending
            .borrow()
            .iter()
            .find(|(k, _)| *k == r)
            .map_or_else(|| self.b.borrow_mut().get(r), |entry| entry.1)
    }
    fn set(&self, r: Reg, v: V) {
        let mut writes = self.pending.borrow_mut();
        if let Some(pair) = writes.iter_mut().find(|(k, _)| *k == r) {
            pair.1 = v;
        } else {
            writes.push((r, v));
        }
    }
    fn k(&self, v: u128) -> V {
        self.b.borrow_mut().konst(Width::W16, v)
    }
    fn wide(&self, v: u128) -> V {
        self.b.borrow_mut().konst(Width::W64, v)
    }
    fn bit(&self, v: V, n: u32) -> V {
        self.b.borrow_mut().bit(v, n)
    }
    fn eq(&self, x: V, y: V) -> V {
        self.b.borrow_mut().cmp(CmpOp::Eq, x, y)
    }
    fn nz(&self, x: V) -> V {
        let w = self.b.borrow().width(x);
        let zero = self.b.borrow_mut().konst(w, 0);
        self.b.borrow_mut().cmp(CmpOp::Ne, x, zero)
    }
    fn sel(&self, c: V, t: V, f: V) -> V {
        self.b.borrow_mut().select(c, t, f)
    }
    fn cast(&self, v: V, w: u32, signed: bool) -> V {
        let mut b = self.b.borrow_mut();
        let width = Width::new(w);
        if b.width(v).bits() > w {
            b.trunc(v, width)
        } else if signed {
            b.sext(v, width)
        } else {
            b.zext(v, width)
        }
    }
    fn z(&self, x: V, w: u32) -> V {
        self.cast(x, w, false)
    }
    fn sx(&self, x: V, from: u32, to: u32) -> V {
        self.cast(self.z(x, from), to, true)
    }
    fn sh(&self, x: V, n: u128) -> V {
        let v = self.k(n);
        self.b.borrow_mut().bin(BinOp::Shl, x, v)
    }
    fn shr(&self, x: V, n: u128) -> V {
        let v = self.k(n);
        self.b.borrow_mut().bin(BinOp::LShr, x, v)
    }
    fn inv(&self, x: V) -> V {
        self.b.borrow_mut().not(x)
    }
    fn or(&self, x: V, y: V) -> V {
        self.b.borrow_mut().or(x, y)
    }
    fn xor(&self, x: V, y: V) -> V {
        self.b.borrow_mut().xor(x, y)
    }
    fn and(&self, x: V, y: V) -> V {
        self.b.borrow_mut().and(x, y)
    }
    fn add(&self, x: V, y: V) -> V {
        self.b.borrow_mut().add(x, y)
    }
    fn sub(&self, x: V, y: V) -> V {
        self.b.borrow_mut().sub(x, y)
    }
    fn field(&self, x: V, at: u32, n: u32) -> V {
        let v = self.b.borrow_mut().extract(x, at, Width::new(n));
        self.z(v, 16)
    }
    fn replace(&self, r: Reg, at: u32, n: u32, value: V) {
        let bits = self.b.borrow().regs().width(r).bits();
        let m = ((1u128 << n) - 1) << at;
        let keep = self
            .b
            .borrow_mut()
            .konst(Width::new(bits), ((1u128 << bits) - 1) ^ m);
        let segment = self.sh(self.z(self.z(value, n), bits), at.into());
        self.set(r, self.or(self.and(self.get(r), keep), segment));
    }
    fn flag(&self, n: u32, x: V) {
        self.replace(FLAGS, n, 1, x)
    }
    fn read(&self, addr: V) -> V {
        data_read(&mut self.b.borrow_mut(), addr)
    }
    fn store(&self, addr: V, val: V) {
        data_write(&mut self.b.borrow_mut(), addr, val);
    }
    fn page(&self, off: u128) -> V {
        let page = self.get(PAGE);
        paged(&mut self.b.borrow_mut(), page, off)
    }
}
