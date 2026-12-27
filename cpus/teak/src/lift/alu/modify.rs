use super::*;
impl State<'_> {
    pub(in crate::lift) fn norm(&self, a: u128, r: u128, s: u128) {
        let active = self.inv(self.bit(self.get(FLAGS), 2));
        let d = ACC[2 + a as usize];
        let x = self.get(d);
        let v = self.add_sub(x, x, false);
        self.acc_flags(v);
        self.set(d, v);
        self.step(r, s);
        self.flag(8, self.inv(self.nz(self.get(RN[r as usize]))));
        self.predicate(active);
    }
    pub(in crate::lift) fn swap(&self, op: u128) {
        let n = op as usize;
        if matches!(n, 4 | 5) {
            let b = ACC[1 - (n & 1)];
            let x = self.get(A1);
            self.finish_sum(A1, self.get(b), false);
            self.finish_sum(b, x, false);
        }
        let (a, b, da, db) = match n {
            0..=3 => (2 + n / 2, n & 1, n & 1, 2 + n / 2),
            4 | 5 => (2, n & 1, n & 1, 2),
            6..=9 => (2 + (n - 6) / 2, n & 1, n & 1, 3 - (n - 6) / 2),
            _ => (2 + (n & 1), (n - 10) / 2, 1 - (n - 10) / 2, 2 + (n & 1)),
        };
        let x = self.get(ACC[a]);
        let y = self.get(ACC[b]);
        self.finish_sum(ACC[da], x, false);
        self.finish_sum(ACC[db], y, false);
    }
    pub(in crate::lift) fn clear_pair(&self, a: u128, b: u128, rnd: u128) {
        let b = match a {
            0 | 1 => 1 - a,
            2 if b == 2 => 3,
            3 => u128::from(b == 1),
            _ => b,
        };
        let v = self.wide(rnd << 15);
        self.finish_sum(ACC[a as usize], v, false);
        self.finish_sum(ACC[b as usize], v, false);
    }
    pub(in crate::lift) fn reverse(&self, r: u128, mode: u128) {
        let reg = RN[r as usize];
        let v = self.get(reg);
        let rev = self.b.borrow_mut().un(UnOp::BitReverse, v);
        self.set(reg, rev);
        if mode != 0 {
            self.replace(M2, 8 + r as u32, 1, self.k(mode - 1));
        }
    }
    pub(in crate::lift) fn test_index(&self, r: u128, s: u128, d: u128) {
        let a = self.get(A0);
        let bit = self.field(a, 0, 4);
        if d != 0 {
            let flags = self.get(FLAGS);
            self.shift_acc(a, self.get(SV), ACC[d as usize]);
            let after = self.get(FLAGS);
            self.set(FC1, self.field(after, 3, 1));
            self.set(FLAGS, flags);
            self.flag(6, self.bit(after, 6));
        }
        let value = self.read(self.ar(r, s, false).0);
        let yes = self.dynamic_bit(value, bit);
        self.flag(0, yes);
        self.flag(3, yes);
    }
    pub(in crate::lift) fn test_page(&self, a: u128, n: u128) {
        self.flag(0, self.bit(self.read(self.page(a)), n as u32));
    }
    pub(in crate::lift) fn test_step(&self, r: u128, s: u128, n: u128) {
        self.flag(0, self.bit(self.read(self.step(r, s)), n as u32));
    }
    pub(in crate::lift) fn test_reg(&self, r: u128, n: u128) {
        let v = if r == 32 { self.get(R6) } else { self.bus(r) };
        self.flag(0, self.bit(v, n as u32));
    }
    pub(in crate::lift) fn test_status(&self, r: u128, n: u128) {
        self.flag(0, self.bit(self.bus(32 + r), (n & 15) as u32));
    }
    pub(in crate::lift) fn and_acc(&self, a: u128, b: u128, d: u128) {
        let v = self.and(self.get(ACC[a as usize]), self.get(ACC[b as usize]));
        self.acc_flags(v);
        self.set(ACC[2 + d as usize], v);
    }
    fn exponent(&self, v: V, d: u128) {
        let x = self.sel(self.bit(v, 39), self.inv(v), v);
        let count = self.b.borrow_mut().un(UnOp::Clz, x);
        let sv = self.sub(self.z(count, 16), self.k(33));
        self.set(SV, sv);
        if d != 0 {
            self.set(ACC[d as usize], self.sx(sv, 16, 64));
        }
    }
    pub(in crate::lift) fn exp_reg(&self, r: u128, d: u128) {
        let x = match r {
            34 | 35 => self.get(ACC[r as usize - 34]),
            24 | 25 => self.get(ACC[r as usize - 22]),
            _ => {
                let x = if r == 32 { self.get(R6) } else { self.bus(r) };
                self.sh(self.sx(x, 16, 64), 16)
            }
        };
        self.exponent(x, d);
    }
    pub(in crate::lift) fn exp_step(&self, r: u128, s: u128, d: u128) {
        let x = self.read(self.step(r, s));
        self.exponent(self.sh(self.sx(x, 16, 64), 16), d);
    }
    pub(in crate::lift) fn adjust(&self, r: u128, s: u128, dmod: u128) {
        self.indirect(self.k(r), self.k(s), dmod != 0, false);
        self.flag(8, self.inv(self.nz(self.get(RN[r as usize]))));
    }
    pub(in crate::lift) fn adjust_pair(&self, r: u128, i: u128, j: u128, mode: u128) {
        self.arp(r, i, false, mode & 2 != 0, false);
        self.arp(r, j, true, mode & 1 != 0, false);
    }
}
