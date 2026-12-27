use super::*;
impl State<'_> {
    pub(super) fn predicate(&self, active: V) {
        for (r, x) in self.pending.borrow_mut().iter_mut() {
            let orig = self.b.borrow_mut().get(*r);
            *x = self.sel(active, *x, orig);
        }
    }
    pub(super) fn passes(&self, cc: u128) -> V {
        let mask = [0, 1, 1, 3, 2, 2, 3, 4, 8, 16, 32, 192, 256, 512, 512, 1024][cc as usize];
        let set = self.nz(self.and(self.get(FLAGS), self.k(mask)));
        if (0x309d >> cc) & 1 != 0 {
            self.inv(set)
        } else {
            set
        }
    }
    fn shift_by(&self, op: BinOp, x: V, n: V) -> V {
        self.b.borrow_mut().bin(op, x, n)
    }
    pub(super) fn shift_acc(&self, x: V, sv: V, reg: Reg) {
        let logic = self.bit(self.get(M0), 7);
        let right = self.bit(sv, 15);
        let neg = self.bit(x, 39);
        let amount = self.sel(right, self.sub(self.k(0), sv), sv);
        let forty = self.k(40);
        let small = self.b.borrow_mut().cmp(CmpOp::Ult, amount, forty);
        let n = self.z(self.sel(small, amount, forty), 64);
        let mask = self.wide(0xffffffffff);
        let raw = self.and(x, mask);
        let left = self.shift_by(BinOp::Shl, raw, n);
        let arithmetic = self.shift_by(BinOp::AShr, x, n);
        let logical = self.shift_by(BinOp::LShr, raw, n);
        let v = self.sx(
            self.sel(right, self.sel(logic, logical, arithmetic), left),
            40,
            64,
        );
        let out = self.shift_by(BinOp::LShr, self.sh(raw, 1), n);
        let carry = self.sel(
            right,
            self.sel(small, self.bit(out, 0), self.and(neg, self.inv(logic))),
            self.and(small, self.bit(left, 40)),
        );
        let lost = self.inv(self.eq(self.shift_by(BinOp::AShr, v, n), x));
        let overflow = self.and(self.inv(right), lost);
        let flags = self.get(FLAGS);
        self.flag(3, carry);
        self.flag(4, self.sel(logic, self.bit(flags, 4), overflow));
        self.flag(
            7,
            self.or(self.bit(flags, 7), self.and(self.inv(logic), overflow)),
        );
        let ext = self.acc_flags(v);
        let clamp = self.and(
            self.inv(self.or(logic, self.bit(self.get(M0), 1))),
            self.or(overflow, ext),
        );
        self.flag(6, self.or(self.bit(flags, 6), clamp));
        let limit = self.sel(neg, self.wide(0xffffffff80000000), self.wide(0x7fffffff));
        self.set(reg, self.sel(clamp, limit, v));
    }
    pub(in crate::lift) fn shift_cond(&self, a: u128, d: u128, cc: u128) {
        let active = self.passes(cc);
        self.shift_acc(self.get(ACC[a as usize]), self.get(SV), ACC[d as usize]);
        self.predicate(active);
    }
    pub(in crate::lift) fn shift_imm(&self, a: u128, d: u128, n: u128) {
        self.shift_acc(
            self.get(ACC[a as usize]),
            self.k(rt::sext(n, 6, 16)),
            ACC[d as usize],
        );
    }
    pub(in crate::lift) fn modify(&self, op: u128, a: u128, cc: u128) {
        let active = self.passes(cc);
        let reg = ACC[a as usize];
        let x = self.get(reg);
        match op {
            0..=3 => self.shift_acc(x, self.k([65535, 65532, 1, 4][op as usize]), reg),
            4 | 5 => {
                let carry = self.z(self.bit(self.get(FLAGS), 3), 64);
                let v = if op == 4 {
                    self.flag(3, self.bit(x, 0));
                    self.or(
                        self.shr(self.and(x, self.wide(0xffffffffff)), 1),
                        self.sh(carry, 39),
                    )
                } else {
                    self.flag(3, self.bit(x, 39));
                    self.or(self.sh(x, 1), carry)
                };
                let v = self.sx(v, 40, 64);
                self.acc_flags(v);
                self.set(reg, v);
            }
            6 | 7 | 12 => self.finish_sum(reg, self.wide(if op == 6 { 0 } else { 0x8000 }), false),
            8 => {
                let v = self.inv(x);
                self.acc_flags(v);
                self.set(reg, v);
            }
            9 => {
                let v = self.add_sub(self.wide(0), x, true);
                self.finish_sum(reg, v, false);
            }
            10 | 11 | 13 | 14 => {
                let src = if op == 11 { self.product(0) } else { x };
                let v = self.add_sub(src, self.wide(if op < 13 { 0x8000 } else { 1 }), op == 14);
                self.finish_sum(reg, v, false);
            }
            _ => self.finish_sum(reg, self.get(ACC[a as usize ^ 1]), false),
        }
        self.predicate(active);
    }
}
