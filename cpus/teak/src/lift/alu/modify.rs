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
    pub(in crate::lift) fn adjust(&self, r: u128, s: u128, dmod: u128) {
        self.indirect(self.k(r), self.k(s), dmod != 0, false);
        self.flag(8, self.inv(self.nz(self.get(RN[r as usize]))));
    }
    pub(in crate::lift) fn adjust_pair(&self, r: u128, i: u128, j: u128, mode: u128) {
        self.arp(r, i, false, mode & 2 != 0, false);
        self.arp(r, j, true, mode & 1 != 0, false);
    }
}
