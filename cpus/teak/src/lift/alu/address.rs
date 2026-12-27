use super::*;
impl State<'_> {
    pub(super) fn modulo(&self, address: V, s: V, modulus: V, legacy: V) -> V {
        let zero = self.k(0);
        let negative = self.bit(s, 15);
        let magnitude = self.sel(negative, self.inv(s), s);
        let mut mask = self.or(modulus, self.sel(legacy, magnitude, zero));
        for n in [1, 2, 4, 8] {
            mask = self.or(mask, self.shr(mask, n));
        }
        let low = self.and(address, mask);
        let high = self.and(address, self.inv(mask));
        let sum = self.and(self.add(address, s), mask);
        let end = self.add(modulus, self.k(1));
        let wrap = self.eq(sum, self.and(end, mask));
        let inc = self.sel(self.sel(legacy, self.eq(low, modulus), wrap), zero, sum);
        let dec = self.sel(
            self.nz(low),
            sum,
            self.sel(legacy, modulus, self.and(self.add(end, s), mask)),
        );
        let next = self.or(high, self.sel(negative, dec, inc));
        self.sel(self.and(self.nz(s), self.nz(modulus)), next, address)
    }
}
