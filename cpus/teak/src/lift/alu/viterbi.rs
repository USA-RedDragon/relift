use super::*;
impl State<'_> {
    fn shift_history(&self) {
        for (reg, carry) in [
            (VTR0, self.field(self.get(FLAGS), 3, 1)),
            (VTR1, self.get(FC1)),
        ] {
            self.set(reg, self.or(self.shr(self.get(reg), 1), self.sh(carry, 15)));
        }
    }
    pub(in crate::lift) fn vtr_move(&self, a: u128, op: u128) {
        let v = match op {
            0 => self.get(VTR0),
            1 => self.get(VTR1),
            2 => self.or(
                self.and(self.get(VTR1), self.k(0xff00)),
                self.shr(self.get(VTR0), 8),
            ),
            _ => return self.shift_history(),
        };
        self.finish_sum([A0, A1][a as usize], self.z(v, 64), false);
    }
    fn ordered(&self, a: V, b: V, min: bool, strict: bool) -> V {
        let delta = if min { self.sub(a, b) } else { self.sub(b, a) };
        let valid = self.inv(self.bit(delta, 63));
        if strict {
            self.and(valid, self.nz(delta))
        } else {
            valid
        }
    }
    pub(in crate::lift) fn min_max(&self, a: u128, s: u128, mode: u128) {
        let reg = ACC[2 + a as usize];
        let ptr = self.get(R0);
        let addr = self.step(0, s);
        let x = self.get(reg);
        let y = if mode >= 4 {
            self.sx(self.read(addr), 16, 64)
        } else {
            self.get(ACC[2 + (a as usize ^ 1)])
        };
        let choose = self.ordered(x, y, mode & 2 != 0, mode & 1 != 0);
        self.flag(1, choose);
        self.set(MIXP, self.sel(choose, ptr, self.get(MIXP)));
        self.set(reg, self.sel(choose, y, x));
    }
    pub(in crate::lift) fn div_step(&self, offset: u128, d: u128) {
        let val = self.sh(self.z(self.read(self.page(offset)), 64), 15);
        let reg = ACC[2 + d as usize];
        let x = self.get(reg);
        let trial = self.sub(x, val);
        let result = self.sel(
            self.bit(trial, 63),
            self.sh(x, 1),
            self.or(self.sh(trial, 1), self.wide(1)),
        );
        let v = self.sx(result, 40, 64);
        self.acc_flags(v);
        self.set(reg, v);
    }
    pub(in crate::lift) fn compare(&self, a: u128, b: u128) {
        let v = self.add_sub(self.get(ACC[b as usize]), self.get(ACC[a as usize]), true);
        self.acc_flags(v);
    }
    pub(in crate::lift) fn compare_prod(&self, a: u128) {
        let v = self.add_sub(self.get(ACC[2 + a as usize]), self.product(1), true);
        self.acc_flags(v);
    }
    fn select_parts(&self, a: usize, b: usize, min: bool) {
        let x = self.get(ACC[a]);
        let y = self.get(ACC[b]);
        let high = |v| self.sx(self.shr(v, 16), 24, 64);
        let low = |v| self.sx(v, 16, 64);
        let hi = self.ordered(high(x), high(y), min, false);
        let lo = self.ordered(low(x), low(y), min, false);
        self.flag(3, hi);
        self.set(FC1, self.z(lo, 16));
        self.shift_history();
        let h = self.sh(self.sel(hi, high(y), high(x)), 16);
        let l = self.and(self.sel(lo, y, x), self.wide(65535));
        self.set(ACC[a], self.or(h, l));
    }
    pub(in crate::lift) fn vtr_counter(&self, a: u128, min: u128) {
        self.select_parts(2 + a as usize, 2 + (a as usize ^ 1), min != 0);
    }
    pub(in crate::lift) fn vtr_select(&self, a: u128, b: u128, min: u128) {
        self.select_parts(2 + a as usize, b as usize, min != 0);
    }
    pub(in crate::lift) fn vtr_store(&self, a: u128, b: u128, r: u128, s: u128, mode: u128) {
        let d = a as usize + if mode & 2 == 0 { 2 } else { 0 };
        let src = b as usize + if mode & 2 == 0 { 0 } else { 2 };
        self.select_parts(d, src, mode & 4 != 0);
        let v = self.sat_bus(ACC[d ^ 1]);
        self.store(
            self.ar(r, s, false).0,
            self.field(v, if mode & 1 == 0 { 0 } else { 16 }, 16),
        );
    }
    pub(in crate::lift) fn vtr_pair(
        &self,
        a: u128,
        b: u128,
        r: u128,
        i: u128,
        j: u128,
        mode: u128,
    ) {
        self.select_parts(2 + a as usize, b as usize, mode & 2 != 0);
        let v = self.sat_bus(ACC[2 + (a as usize ^ 1)]);
        let shift = if mode & 1 == 0 { 16 } else { 0 };
        self.store(
            self.arp(r, i, false, false, false).0,
            self.field(v, shift, 16),
        );
        self.store(
            self.arp(r, j, true, false, false).0,
            self.field(v, 16 - shift, 16),
        );
    }
    fn search(&self, u: V, v: V, ptr: V, gt: u128) {
        let choose = self.ordered(self.product(1), self.product(0), false, gt != 0);
        let x = self.sel(choose, self.get(Y1), self.get(X0));
        self.set(X1, self.sel(choose, self.get(CBS), self.get(X1)));
        self.set(MIXP, self.sel(choose, ptr, self.get(MIXP)));
        self.set(X0, u);
        self.set(Y0, u);
        self.mac_product(0, true, true);
        let h = self.field(self.product(0), 16, 16);
        self.set(CBS, h);
        self.set(Y0, h);
        self.set(X0, x);
        self.set(Y1, v);
        self.mac_product(0, true, true);
        self.mac_product(1, true, true);
    }
    fn search_regs(&self, a: usize, b: usize, gt: u128) {
        let high = |r| self.field(self.get(ACC[r]), 16, 16);
        self.search(high(a), high(b), self.get(R0), gt);
    }
    pub(in crate::lift) fn search_a(&self, a: u128, gt: u128) {
        self.search_regs(2 + a as usize, 2 + (a as usize ^ 1), gt);
    }
    pub(in crate::lift) fn search_ab(&self, a: u128, b: u128, gt: u128) {
        self.search_regs(2 + a as usize, b as usize, gt);
    }
    pub(in crate::lift) fn search_mem(&self, r: u128, i: u128, j: u128, gt: u128) {
        let ptr = self.arp_pointer(r);
        let u = self.read(self.arp(r, i, false, false, false).0);
        let v = self.read(self.arp(r, j, true, false, false).0);
        self.search(u, v, ptr, gt);
    }
}
