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
}
