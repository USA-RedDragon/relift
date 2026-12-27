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
    fn aligned(&self, i: usize, align: bool) -> V {
        let p = self.product(i);
        if align {
            self.sx(self.shr(p, 16), 24, 64)
        } else {
            p
        }
    }
    fn mac(&self, op: u128, d: u128) {
        let dst = [A0, A1][d as usize];
        if op >= 2 {
            let v = self.add_sub(
                self.get(dst),
                self.aligned(usize::from(op == 10), matches!(op, 4 | 7)),
                matches!(op, 8 | 9),
            );
            self.finish_sum(dst, v, false);
        }
        self.mac_product(
            usize::from(op == 10),
            !matches!(op, 1 | 5 | 6 | 7 | 9),
            !matches!(op, 3 | 5),
        );
    }
    pub(in crate::lift) fn mul_load(&self, op: u128, r: u128, s: u128, imm: u128, d: u128) {
        self.set(Y0, self.read(self.step(r, s)));
        self.set(X0, self.k(imm));
        self.mac(op, d);
    }
    pub(in crate::lift) fn mul_rn(&self, op: u128, r: u128, s: u128, d: u128) {
        self.set(X0, self.read(self.step(r, s)));
        self.mac(op, d);
    }
    pub(in crate::lift) fn mul_reg(&self, op: u128, r: u128, d: u128) {
        self.set(X0, self.bus(r));
        self.mac(op, d);
    }
    pub(in crate::lift) fn mul_pair(
        &self,
        op: u128,
        y: u128,
        ys: u128,
        x: u128,
        xs: u128,
        d: u128,
    ) {
        self.set(Y0, self.read(self.step(4 + y, ys)));
        self.set(X0, self.read(self.step(x, xs)));
        self.mac(op, d);
    }
    pub(in crate::lift) fn mul_r6(&self, op: u128, d: u128) {
        self.set(X0, self.get(R6));
        self.mac(op, d);
    }
    pub(in crate::lift) fn mul_page(&self, op: u128, x: u128, d: u128) {
        self.set(X0, self.read(self.page(x)));
        self.mac(op * 2, d);
    }
    pub(in crate::lift) fn mul_byte(&self, x: u128) {
        self.set(X0, self.k(rt::sext(x, 8, 16)));
        self.mac_product(0, true, true);
    }
    pub(in crate::lift) fn msu_pair(&self, y: u128, ys: u128, x: u128, xs: u128, d: u128) {
        self.mul_pair(8, y, ys, x, xs, d);
    }
    pub(in crate::lift) fn msu_load(&self, r: u128, s: u128, imm: u128, d: u128) {
        self.mul_load(8, r, s, imm, d);
    }
    pub(in crate::lift) fn msusu(&self, r: u128, s: u128, d: u128) {
        self.set(X0, self.read(self.ar(r, s, false).0));
        self.mac(9, d);
    }
    pub(in crate::lift) fn mac_swap(&self, d: u128) {
        self.set(X0, self.get(X1));
        self.mac(2, d);
    }
    pub(in crate::lift) fn mac_one(&self, r: u128, i: u128, j: u128, d: u128) {
        self.set(X1, self.read(self.arp(r, i, false, false, false).0));
        self.set(Y1, self.read(self.arp(r, j, true, false, false).0));
        self.mac(10, d);
    }
    pub(in crate::lift) fn pacr(&self, d: u128) {
        let x = self.add_sub(self.product(1), self.wide(0x8000), false);
        self.finish_sum([A0, A1][d as usize], x, false);
    }
    pub(in crate::lift) fn add_high(&self, r: u128, s: u128, p: u128, d: u128) {
        let a = self.read(self.ar(r, s, false).0);
        let high = self.or(self.sh(self.sx(a, 16, 64), 16), self.wide(0x8000));
        let v = self.add_sub(high, self.product(p as usize), false);
        self.finish_sum([A0, A1][d as usize], v, false);
    }
    pub(in crate::lift) fn app(&self, d: u128, cfg: u128) {
        let reg = ACC[d as usize];
        let base = match cfg & 3 {
            0 => self.wide(0),
            1 => self.get(reg),
            _ => self.or(
                self.sh(self.sx(self.get(SV), 16, 64), 16),
                self.wide(if cfg & 3 == 3 { 0x8000 } else { 0 }),
            ),
        };
        let x = self.add_sub(base, self.aligned(0, cfg & 8 != 0), cfg & 4 != 0);
        let flags = self.get(FLAGS);
        let v = self.add_sub(x, self.aligned(1, cfg & 32 != 0), cfg & 16 != 0);
        let f = self.get(FLAGS);
        let combined = if (cfg & 4 != 0) == (cfg & 16 != 0) {
            self.or(flags, f)
        } else {
            self.xor(flags, f)
        };
        self.replace(FLAGS, 3, 2, self.field(combined, 3, 2));
        self.finish_sum(reg, v, false);
    }
    pub(in crate::lift) fn load_app(&self, r: u128, s: u128, d: u128, cfg: u128) {
        self.set(SV, self.read(self.ar(r, s, false).0));
        self.app(d, cfg);
    }
    fn both(&self, cfg: u128) {
        self.mac_product(0, cfg & 64 != 0, cfg & 128 != 0);
        self.mac_product(1, cfg & 256 != 0, cfg & 512 != 0);
    }
    fn swap_x(&self) {
        let a = self.get(X0);
        self.set(X0, self.get(X1));
        self.set(X1, a);
    }
    pub(in crate::lift) fn mma(&self, d: u128, cfg: u128) {
        self.app(d, cfg);
        self.swap_x();
        self.both(cfg);
    }
    pub(in crate::lift) fn mma_pair(&self, r: u128, i: u128, j: u128, d: u128, cfg: u128) {
        self.app(d, cfg);
        let (a, b) = self.arp(r, i, false, cfg & 1024 != 0, true);
        let (c, e) = self.arp(r, j, true, cfg & 2048 != 0, true);
        for (reg, addr) in [(X0, a), (Y0, c), (X1, b), (Y1, e)] {
            self.set(reg, self.read(addr));
        }
        self.both(cfg);
    }
    pub(in crate::lift) fn mma_ar(&self, r: u128, s: u128, d: u128, cfg: u128, kind: u128) {
        self.app(d, cfg);
        let (a, b) = self.ar(r, s, kind == 2);
        if kind == 2 {
            self.set(X0, self.read(a));
            self.set(X1, self.read(b));
        } else {
            self.swap_x();
            self.set([Y0, Y1][kind as usize], self.read(a));
        }
        self.both(cfg);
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
    fn store_pair(&self, r: u128, s: u128, a: Reg, b: Reg) {
        let (lo, hi) = self.ar(r, s, true);
        self.store(hi, self.field(self.sat_bus(b), 16, 16));
        self.store(lo, self.field(self.sat_bus(a), 16, 16));
    }
    pub(in crate::lift) fn mma_store(
        &self,
        a: u128,
        b: u128,
        r: u128,
        s: u128,
        d: u128,
        cfg: u128,
    ) {
        self.store_pair(r, s, [A0, A1][a as usize], [B0, B1][b as usize]);
        self.mma(d, cfg);
    }
    pub(in crate::lift) fn mma_counter(&self, r: u128, s: u128, d: u128, cfg: u128) {
        self.store_pair(r, s, ACC[d as usize], ACC[d as usize ^ 1]);
        self.mma(d, cfg);
    }
    fn squares(&self, h: V, l: V, mix: bool) {
        self.set(X0, h);
        self.set(Y0, h);
        self.set(X1, l);
        self.set(Y1, if mix { h } else { l });
        self.mac_product(0, true, true);
        self.mac_product(1, !mix, true);
    }
    pub(in crate::lift) fn square(&self, a: u128, d: u128) {
        let v = self.get(ACC[a as usize]);
        self.app(d, 1);
        self.squares(self.field(v, 16, 16), self.z(v, 16), false);
    }
    pub(in crate::lift) fn square_mix(&self, a: u128, d: u128) {
        let v = self.get(ACC[a as usize]);
        self.app(d, 33);
        self.squares(self.field(v, 16, 16), self.z(v, 16), true);
    }
    pub(in crate::lift) fn square_mem(&self, r: u128, s: u128, d: u128) {
        self.app(d, 1);
        let (a, b) = self.ar(r, s, true);
        self.squares(self.read(a), self.read(b), false);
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
