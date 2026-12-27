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
