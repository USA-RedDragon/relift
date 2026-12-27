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
}
