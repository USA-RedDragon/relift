use super::*;
impl State<'_> {
    pub(super) fn mac_product(&self, i: usize, sx: bool, sy: bool) {
        let x = self.get([X0, X1][i]);
        let y = self.get([Y0, Y1][i]);
        let h = self.field(self.get(M0), 5, 2);
        let high = self.shr(y, 8);
        let low = self.and(y, self.k(255));
        let y = if i == 0 {
            self.sel(self.bit(h, 0), high, self.sel(self.bit(h, 1), low, y))
        } else {
            self.sel(self.bit(h, 1), low, self.sel(self.bit(h, 0), high, y))
        };
        let a = self.cast(x, 32, sx);
        let b = self.cast(y, 32, sy);
        let v = self.b.borrow_mut().bin(BinOp::Mul, a, b);
        self.set([P0, P1][i], v);
        self.set(
            [PE0, PE1][i],
            if sx || sy {
                self.field(v, 31, 1)
            } else {
                self.k(0)
            },
        );
    }
    pub(super) fn sat_bus(&self, reg: Reg) -> V {
        let v = self.get(reg);
        let limit = self.sel(
            self.bit(v, 39),
            self.wide(0xffffffff80000000),
            self.wide(0x7fffffff),
        );
        self.sel(
            self.or(self.bit(self.get(M0), 0), self.eq(v, self.sx(v, 32, 64))),
            v,
            limit,
        )
    }
    fn paired(&self, d: u128, high: (V, V), low: (V, V), mode: u128) {
        let (a, b) = (self.sx(high.0, 16, 64), self.sx(high.1, 16, 64));
        let h = if mode & 2 != 0 {
            self.sub(a, b)
        } else {
            self.add(a, b)
        };
        let l = if mode & 1 != 0 {
            self.sub(low.0, low.1)
        } else {
            self.add(low.0, low.1)
        };
        self.set(ACC[d as usize], self.or(self.sh(h, 16), self.z(l, 64)));
    }
    pub(in crate::lift) fn pair_sv(&self, r: u128, s: u128, d: u128, mode: u128) {
        let (a, b) = self.ar(r, s, true);
        let sv = self.get(SV);
        self.paired(d, (self.read(a), sv), (self.read(b), sv), mode - 3);
    }
    pub(in crate::lift) fn pair_sum(&self, r: u128, i: u128, j: u128, d: u128, mode: u128) {
        let a = self.arp(r, i, false, false, mode < 4 || mode & 1 == 0);
        let b = self.arp(r, j, true, false, mode < 4 || mode & 1 != 0);
        if mode < 4 {
            self.paired(
                d,
                (self.read(b.0), self.read(a.0)),
                (self.read(b.1), self.read(a.1)),
                mode,
            );
            return;
        }
        let (source, other) = if mode & 1 == 0 { (a, b.0) } else { (b, a.0) };
        let sv = self.get(SV);
        let old = self.z(self.sat_bus(ACC[d as usize]), 16);
        self.paired(
            d,
            (self.read(source.0), sv),
            (self.read(source.1), sv),
            if mode < 8 { 2 } else { 1 },
        );
        if mode < 8 {
            self.set(SV, self.read(other));
        } else {
            self.store(other, old);
        }
    }
}
