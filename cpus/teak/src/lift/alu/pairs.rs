use super::*;
impl State<'_> {
    pub(super) fn put_product(&self, n: usize, v: V) {
        self.set([P0, P1][n], self.z(v, 32));
        self.set([PE0, PE1][n], self.field(v, 31, 1));
    }
    pub(in crate::lift) fn move_product(&self, a: u128, load: u128) {
        let reg = ACC[a as usize];
        if load != 0 {
            self.finish_sum(reg, self.product(1), false);
        } else {
            self.put_product(0, self.saturated(reg));
        }
    }
    fn combine(&self, h: V, l: V) -> V {
        self.or(self.sh(self.sx(h, 16, 64), 16), self.z(l, 64))
    }
    pub(in crate::lift) fn wide_move(&self, a: u128, r: u128, s: u128, kind: u128) {
        let n = a as usize;
        let (hi, lo) = self.ar(r, s, true);
        if matches!(kind, 2 | 4) {
            let l = self.read(lo);
            let v = self.combine(self.read(hi), l);
            if kind == 2 {
                self.put_product(n, v);
            } else {
                self.finish_sum(ACC[n], v, false);
            }
        } else {
            let v = match kind {
                0 => self.get([P0, P1][n]),
                1 => self.product(n),
                _ => self.saturated(ACC[n]),
            };
            self.store(lo, self.z(v, 16));
            self.store(hi, self.field(v, 16, 16));
        }
    }
    pub(in crate::lift) fn move_shift(&self, x: u128, d: u128, n: u128, mode: u128) {
        let v = match mode {
            0 => self.read(self.page(x)),
            1 => self.read(self.step(x >> 2, x & 3)),
            3 => self.get(R6),
            _ => self.bus(x),
        };
        let sv = if mode == 4 {
            self.k(rt::sext(n, 5, 16))
        } else {
            self.get(SV)
        };
        self.shift_acc(self.sx(v, 16, 64), sv, ACC[d as usize]);
    }
    pub(in crate::lift) fn high_y(&self, a: u128, r: u128, s: u128) {
        let (hi, lo) = self.ar(r, s, true);
        self.store(lo, self.get(Y0));
        self.store(hi, self.field(self.sat_bus(ACC[2 + a as usize]), 16, 16));
    }
    pub(in crate::lift) fn high_pair(&self, a: u128, b: u128, r: u128, s: u128) {
        let (hi, lo) = self.ar(r, s, true);
        self.store(lo, self.field(self.sat_bus(ACC[b as usize]), 16, 16));
        self.store(hi, self.field(self.sat_bus(ACC[a as usize]), 16, 16));
    }
    pub(in crate::lift) fn pair_move(&self, d: u128, r: u128, i: u128, j: u128, mode: u128) {
        let a = self.arp(r, i, false, false, false).0;
        let b = self.arp(r, j, true, false, false).0;
        let reg = ACC[d as usize];
        if mode < 2 {
            let v = self.sat_bus(reg);
            let (hi, lo) = if mode == 0 { (a, b) } else { (b, a) };
            self.store(hi, self.field(v, 16, 16));
            self.store(lo, self.z(v, 16));
        } else {
            let x = self.read(a);
            let y = self.read(b);
            self.set(
                reg,
                if mode == 2 {
                    self.combine(x, y)
                } else {
                    self.combine(y, x)
                },
            );
        }
    }
    pub(in crate::lift) fn exchange(&self, d: u128, r: u128, i: u128, j: u128, mode: u128) {
        let a = self.arp(r, i, false, false, false).0;
        let b = self.arp(r, j, true, false, false).0;
        let reg = ACC[2 + d as usize];
        let (src, dst) = if mode < 2 { (a, b) } else { (b, a) };
        self.store(dst, self.field(self.sat_bus(reg), 16, 16));
        self.set(reg, self.combine(self.read(src), self.k((mode & 1) << 15)));
    }
    pub(in crate::lift) fn rounded(&self, r: u128, d: u128, mode: u128) {
        let reg = ACC[d as usize];
        let v = match mode {
            0 => self.combine(self.read(self.ar(r >> 2, r & 3, false).0), self.k(0)),
            1 => self.read(self.step(r >> 2, r & 3)),
            2 => match r {
                11 => self.product(0),
                24 | 25 => self.get(ACC[(r - 22) as usize]),
                _ => self.bus(r),
            },
            3 => self.get(ACC[r as usize]),
            _ => self.get(R6),
        };
        let wide = self.b.borrow().width(v) == Width::W64;
        let result = if wide {
            self.add_sub(v, self.wide(0x8000), false)
        } else {
            self.flag(3, self.bit(v, 15));
            self.flag(4, self.bit(self.k(0), 0));
            self.z(self.add(v, self.k(0x8000)), 64)
        };
        self.finish_sum(reg, result, false);
    }
    pub(in crate::lift) fn limit(&self, a: u128, b: u128) {
        let v = self.get(ACC[2 + a as usize]);
        let clamp = self.inv(self.eq(v, self.sx(v, 32, 64)));
        let limit = self.sel(
            self.bit(v, 39),
            self.wide(0xffffffff80000000),
            self.wide(0x7fffffff),
        );
        let x = self.sel(clamp, limit, v);
        self.flag(6, self.or(clamp, self.bit(self.get(FLAGS), 6)));
        self.acc_flags(x);
        self.set(ACC[2 + b as usize], x);
    }
}
