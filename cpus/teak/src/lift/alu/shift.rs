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
}
