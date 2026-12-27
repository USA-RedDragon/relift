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
    pub(in crate::lift) fn step(&self, unit: u128, step: u128) -> V {
        let (address, next) = self.step_values(unit, step);
        self.set(RN[unit as usize], next);
        address
    }
    pub(in crate::lift) fn step_values(&self, unit: u128, step: u128) -> (V, V) {
        let n = unit as usize;
        let reg = RN[n];
        let j = n / 4;
        let addr = self.get(reg);
        let modes = self.get(M2);
        let modulo = self.bit(modes, n as u32);
        let br = self.bit(modes, 8 + n as u32);
        let reverse = self.and(br, self.inv(modulo));
        let wrap = self.and(modulo, self.inv(br));
        let legacy = self.bit(self.get(M1), 13);
        let delta = match step {
            0 => self.k(0),
            1 => self.k(1),
            2 => self.k(0xffff),
            _ => {
                let full = self.get([STEPI0, STEPJ0][j]);
                let small = self.sx(self.get([STEPI, STEPJ][j]), 7, 16);
                let wide = self.and(self.bit(self.get(M1), 12), self.inv(legacy));
                self.sel(
                    wide,
                    self.sel(modulo, self.sx(full, 9, 16), full),
                    self.sel(reverse, full, small),
                )
            }
        };
        let next = self.sel(
            wrap,
            self.modulo(addr, delta, self.get([MODI, MODJ][j]), legacy),
            self.add(addr, delta),
        );
        let next = if n == 3 || n == 7 {
            self.sel(self.bit(self.get(M1), 14 + j as u32), self.k(0), next)
        } else {
            next
        };
        let reversed = self.b.borrow_mut().un(UnOp::BitReverse, addr);
        (self.sel(reverse, reversed, addr), next)
    }
}
