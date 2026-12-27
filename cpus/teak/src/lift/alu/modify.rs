use super::*;
impl State<'_> {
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
}
