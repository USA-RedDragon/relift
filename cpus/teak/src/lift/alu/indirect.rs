use super::*;
const ARP: [Reg; 4] = [ARP0, ARP1, ARP2, ARP3];
impl State<'_> {
    pub(super) fn ar(&self, r: u128, s: u128, offset: bool) -> (V, V) {
        let a = self.get([AR0, AR1][r as usize / 2]);
        let b = self.get([AR0, AR1][s as usize / 2]);
        let unit = self.field(a, if r & 1 == 0 { 13 } else { 10 }, 3);
        let mode = self.field(b, if s & 1 == 0 { 5 } else { 0 }, 5);
        self.indirect(unit, mode, false, offset)
    }
    pub(super) fn arp(&self, r: u128, s: u128, j: bool, dmod: bool, offset: bool) -> (V, V) {
        let a = self.get(ARP[r as usize]);
        let b = self.get(ARP[s as usize]);
        let unit = self.field(a, if j { 13 } else { 10 }, 2);
        let unit = if j { self.add(unit, self.k(4)) } else { unit };
        let mode = self.field(b, if j { 5 } else { 0 }, 5);
        self.indirect(unit, mode, dmod, offset)
    }
    pub(super) fn arp_pointer(&self, r: u128) -> V {
        let unit = self.field(self.get(ARP[r as usize]), 10, 2);
        RN[..4].iter().enumerate().fold(self.k(0), |v, (n, &reg)| {
            self.sel(self.eq(unit, self.k(n as u128)), self.get(reg), v)
        })
    }
    pub(super) fn dynamic_bit(&self, value: V, unit: V) -> V {
        let v = self.b.borrow_mut().bin(BinOp::LShr, value, unit);
        self.bit(v, 0)
    }
    pub(super) fn indirect(&self, unit: V, mode: V, dmod: bool, offset: bool) -> (V, V) {
        let zero = self.k(0);
        let one = self.k(1);
        let j = self.bit(unit, 2);
        let pick = |a: Reg, b: Reg| self.sel(j, self.get(b), self.get(a));
        let mut addr = zero;
        for (n, &reg) in RN.iter().enumerate() {
            addr = self.sel(self.eq(unit, self.k(n as u128)), self.get(reg), addr);
        }
        let step = self.field(mode, 0, 3);
        let off = self.field(mode, 3, 2);
        let m = self.dynamic_bit(self.get(M2), unit);
        let br = self.dynamic_bit(self.shr(self.get(M2), 8), unit);
        let rev = self.and(br, self.inv(m));
        let emod = if dmod {
            self.bit(zero, 0)
        } else {
            self.and(m, self.inv(br))
        };
        let legacy = self.bit(self.get(M1), 13);
        let modulus = pick(MODI, MODJ);
        let wide = self.and(self.bit(self.get(M1), 12), self.inv(legacy));
        let full = pick(STEPI0, STEPJ0);
        let small = self.sx(pick(STEPI, STEPJ), 7, 16);
        let by_step = self.sel(
            wide,
            self.sel(m, self.sx(full, 9, 16), full),
            self.sel(rev, full, small),
        );
        let dbl = self.bit(step, 2);
        let minus = self.bit(step, 0);
        let single = self.sel(minus, self.k(65535), one);
        let basic = self.sel(
            self.bit(step, 1),
            self.sel(minus, by_step, self.k(65535)),
            self.sel(minus, one, zero),
        );
        let delta = self.sel(dbl, self.sh(single, 1), basic);
        let twice = self.and(dbl, self.inv(legacy));
        let once = self.modulo(addr, single, modulus, legacy);
        let mode1 = self.modulo(once, single, modulus, legacy);
        let mut mask = modulus;
        for n in [1, 2, 4, 8] {
            mask = self.or(mask, self.shr(mask, n));
        }
        let bottom = self.and(addr, mask);
        let high = self.and(addr, self.inv(mask));
        let boundary = self.and(
            self.inv(self.eq(mask, modulus)),
            self.eq(bottom, self.sel(minus, zero, modulus)),
        );
        let lo = self.sel(
            boundary,
            self.sel(minus, modulus, zero),
            self.and(self.add(addr, delta), mask),
        );
        let mode2 = self.sel(
            self.nz(self.and(modulus, self.k(65534))),
            self.or(high, lo),
            addr,
        );
        let normal = self.modulo(addr, delta, modulus, legacy);
        let wrapped = self.sel(twice, self.sel(self.bit(step, 1), mode2, mode1), normal);
        let next = self.sel(emod, wrapped, self.add(addr, delta));
        let ep = self.sel(j, self.bit(self.get(M1), 15), self.bit(self.get(M1), 14));
        let reset = self.and(
            self.and(ep, self.inv(dbl)),
            self.eq(self.and(unit, self.k(3)), self.k(3)),
        );
        let next = self.sel(reset, zero, next);
        for (n, &reg) in RN.iter().enumerate() {
            self.set(
                reg,
                self.sel(self.eq(unit, self.k(n as u128)), next, self.get(reg)),
            );
        }
        let reverse = self.b.borrow_mut().un(UnOp::BitReverse, addr);
        let a = self.sel(rev, reverse, addr);
        if !offset {
            return (a, a);
        }
        let mask = self.or(mask, one);
        let wrap = self.and(emod, self.eq(self.and(a, mask), modulus));
        let inc = self.sel(wrap, self.and(a, self.inv(mask)), self.add(a, one));
        let unsupported = self.and(emod, self.eq(off, self.k(2)));
        self.b
            .borrow_mut()
            .intrinsic("teak_check_minus_modulo", &[unsupported], None);
        let other = self.sel(
            self.bit(off, 1),
            self.sub(a, one),
            self.sel(self.bit(off, 0), inc, a),
        );
        (a, other)
    }
}
