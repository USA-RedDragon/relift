use super::*;
impl State<'_> {
    pub(super) fn acc_flags(&self, v: V) -> V {
        let zero = self.inv(self.nz(v));
        let ext = self.inv(self.eq(v, self.sx(v, 32, 64)));
        let normalized = self.xor(self.bit(v, 31), self.bit(v, 30));
        self.flag(0, zero);
        self.flag(1, self.bit(v, 39));
        self.flag(5, ext);
        self.flag(2, self.or(zero, self.and(self.inv(ext), normalized)));
        ext
    }
    pub(super) fn finish_sum(&self, reg: Reg, v: V, compare: bool) {
        let ext = self.acc_flags(v);
        if compare {
            return;
        }
        let clamp = self.and(ext, self.inv(self.bit(self.get(M0), 1)));
        self.flag(6, self.or(self.bit(self.get(FLAGS), 6), clamp));
        let limit = self.sel(
            self.bit(v, 39),
            self.wide(0xffffffff80000000),
            self.wide(0x7fffffff),
        );
        self.set(reg, self.sel(clamp, limit, v));
    }
    pub(super) fn add_sub(&self, x: V, y: V, sub: bool) -> V {
        let mask = self.wide(0xffffffffff);
        let a = self.and(x, mask);
        let b = self.and(y, mask);
        let r = if sub { self.sub(a, b) } else { self.add(a, b) };
        let same = self.xor(a, b);
        let same = if sub { same } else { self.inv(same) };
        let ov = self.bit(self.and(same, self.xor(a, r)), 39);
        self.flag(3, self.bit(r, 40));
        self.flag(4, ov);
        self.flag(7, self.or(self.bit(self.get(FLAGS), 7), ov));
        self.sx(r, 40, 64)
    }
    pub(super) fn product(&self, i: usize) -> V {
        let p = self.z(self.get([P0, P1][i]), 64);
        let e = self.sh(self.z(self.get([PE0, PE1][i]), 64), 32);
        let v = self.sx(self.or(p, e), 33, 64);
        let ps = self.get([PS0, PS1][i]);
        let half = self.sx(self.shr(v, 1), 32, 64);
        self.sel(
            self.bit(ps, 1),
            self.sel(self.bit(ps, 0), self.sh(v, 2), self.sh(v, 1)),
            self.sel(self.bit(ps, 0), half, v),
        )
    }
    fn multiply(&self, x: V, square: bool) {
        self.set(X0, x);
        if square {
            self.set(Y0, x);
        }
        let y = self.get(Y0);
        let h = self.field(self.get(M0), 5, 2);
        let y = self.sel(
            self.bit(h, 0),
            self.shr(y, 8),
            self.sel(self.bit(h, 1), self.and(y, self.k(255)), y),
        );
        let a = self.sx(x, 16, 32);
        let b = self.sx(y, 16, 32);
        let v = self.b.borrow_mut().bin(BinOp::Mul, a, b);
        self.set(P0, v);
        self.set(PE0, self.field(v, 31, 1));
    }
    fn alm(&self, op: u128, src: V, d: u128, byte: bool) {
        let dst = [A0, A1][d as usize];
        let x = self.get(dst);
        let y = if self.b.borrow().width(src) == Width::W64 {
            src
        } else {
            match op {
                3 | 6 | 7 => self.sx(src, 16, 64),
                9 | 11 => self.sh(self.sx(src, 16, 64), 16),
                _ => self.z(src, 64),
            }
        };
        match op {
            0..=2 => {
                let value = match op {
                    0 => self.or(x, y),
                    1 => self.and(x, y),
                    _ => self.xor(x, y),
                };
                self.acc_flags(value);
                self.set(
                    dst,
                    if byte && op == 1 {
                        self.or(value, self.and(x, self.wide(0xff00)))
                    } else {
                        value
                    },
                );
            }
            4 | 5 => {
                let mask = if op == 4 { y } else { self.inv(y) };
                self.flag(0, self.inv(self.nz(self.z(self.and(x, mask), 16))));
            }
            8 | 13 | 14 => {
                if op != 13 {
                    let sum = self.add_sub(x, self.product(0), op == 8);
                    self.finish_sum(dst, sum, false);
                }
                self.multiply(self.z(y, 16), op != 8);
            }
            _ => {
                let sum = self.add_sub(x, y, !matches!(op, 3 | 9 | 10));
                self.finish_sum(dst, sum, matches!(op, 6 | 15));
            }
        }
    }
    pub(in crate::lift) fn alm_page(&self, op: u128, a: u128, d: u128) {
        self.alm(op, self.read(self.page(a)), d, false);
    }
    pub(in crate::lift) fn alm_step(&self, op: u128, r: u128, s: u128, d: u128) {
        self.alm(op, self.read(self.step(r, s)), d, false);
    }
    pub(in crate::lift) fn alm_reg(&self, op: u128, r: u128, d: u128) {
        let v = match r {
            11 => self.product(0),
            24 | 25 => self.get([A0, A1][r as usize - 24]),
            _ => self.bus(r),
        };
        self.alm(op, v, d, false);
    }
    pub(in crate::lift) fn alm_r6(&self, op: u128, d: u128) {
        self.alm(op, self.get(R6), d, false);
    }
    pub(in crate::lift) fn alu_abs(&self, op: u128, a: u128, d: u128) {
        self.alm(op, self.read(self.k(a)), d, false);
    }
    pub(in crate::lift) fn alu_offset(&self, op: u128, a: u128, d: u128) {
        self.alm(op, self.read(self.add(self.get(R7), self.k(a))), d, false);
    }
    pub(in crate::lift) fn alu_immediate(&self, op: u128, a: u128, d: u128) {
        self.alm(op, self.k(a), d, false);
    }
    pub(in crate::lift) fn alu_byte(&self, op: u128, a: u128, d: u128) {
        self.alm(op, self.k(a), d, true);
    }
    pub(in crate::lift) fn or_acc(&self, a: u128, b: u128, d: u128) {
        let v = self.or(self.get(ACC[a as usize]), self.get(ACC[b as usize]));
        self.acc_flags(v);
        self.set([A0, A1][d as usize], v);
    }
    fn sum(&self, sub: u128, src: V, d: u128) {
        let dst = ACC[d as usize];
        let v = self.add_sub(self.get(dst), src, sub != 0);
        self.finish_sum(dst, v, false);
    }
    pub(in crate::lift) fn acc_sum(&self, sub: u128, a: u128, d: u128) {
        self.sum(sub, self.get(ACC[a as usize]), d);
    }
    pub(in crate::lift) fn product_sum(&self, sub: u128, a: u128, d: u128) {
        self.sum(sub, self.product(a as usize), d);
    }
    fn alb(&self, op: u128, x: u128, b: V) -> Option<V> {
        let a = self.k(x);
        let v = match op {
            0 => self.or(a, b),
            1 => self.and(self.inv(a), b),
            2 => self.xor(a, b),
            4 => self.and(a, b),
            5 => self.and(a, self.inv(b)),
            _ => {
                let lhs = self.sx(b, 16, 32);
                let rhs = self.sx(a, 16, 32);
                let signed = if op == 3 {
                    self.add(lhs, rhs)
                } else {
                    self.sub(lhs, rhs)
                };
                let lhs = self.z(b, 32);
                let rhs = self.z(a, 32);
                let unsigned = if op == 3 {
                    self.add(lhs, rhs)
                } else {
                    self.sub(lhs, rhs)
                };
                self.flag(3, self.bit(unsigned, 16));
                self.flag(1, self.bit(signed, 31));
                self.z(unsigned, 16)
            }
        };
        if op <= 2 {
            self.flag(1, self.bit(v, 15));
        }
        self.flag(0, self.inv(self.nz(v)));
        (!matches!(op, 4..=6)).then_some(v)
    }
    fn alb_mem(&self, op: u128, x: u128, addr: V) {
        if let Some(v) = self.alb(op, x, self.read(addr)) {
            self.store(addr, v);
        }
    }
    pub(in crate::lift) fn alb_page(&self, op: u128, x: u128, a: u128) {
        self.alb_mem(op, x, self.page(a));
    }
    pub(in crate::lift) fn alb_step(&self, op: u128, x: u128, r: u128, s: u128) {
        self.alb_mem(op, x, self.step(r, s));
    }
    pub(in crate::lift) fn alb_reg(&self, op: u128, x: u128, r: u128) {
        if let Some(v) = self.alb(op, x, self.bus(r)) {
            self.put_bus(r, v);
        }
    }
    pub(in crate::lift) fn alb_r6(&self, op: u128, x: u128) {
        if let Some(v) = self.alb(op, x, self.get(R6)) {
            self.set(R6, v);
        }
    }
    pub(in crate::lift) fn alb_status(&self, op: u128, x: u128, r: u128) {
        self.alb_reg(op, x, 32 + r);
    }
}
