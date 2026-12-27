use super::*;
const ADDRESS: [Reg; 6] = [AR0, AR1, ARP0, ARP1, ARP2, ARP3];
impl State<'_> {
    pub(super) fn saturated(&self, r: Reg) -> V {
        let v = self.sat_bus(r);
        let clamp = self.inv(self.eq(self.get(r), v));
        self.flag(6, self.or(self.bit(self.get(FLAGS), 6), clamp));
        v
    }
    fn half(r: u128) -> Option<(Reg, u32)> {
        match r {
            16 | 17 => Some((ACC[(r - 16) as usize], 16)),
            18 | 19 => Some((ACC[(r - 18) as usize], 0)),
            26 | 27 => Some((ACC[(r - 24) as usize], 0)),
            28 | 29 => Some((ACC[(r - 26) as usize], 16)),
            _ => None,
        }
    }
    pub(in crate::lift) fn mov_src(&self, r: u128) -> V {
        if let Some((reg, n)) = Self::half(r) {
            self.field(self.saturated(reg), n, 16)
        } else {
            self.bus(r)
        }
    }
    pub(in crate::lift) fn mov_dst(&self, r: u128, v: V) {
        if let Some((reg, n)) = Self::half(r) {
            self.put_half(reg, n != 0, v);
        } else if matches!(r, 24 | 25) {
            self.put_signed(ACC[(r - 22) as usize], v);
        } else {
            self.put_bus(r, v);
        }
    }
    fn put_half(&self, reg: Reg, hi: bool, v: V) {
        let x = if hi {
            self.sh(self.sx(v, 16, 64), 16)
        } else {
            self.z(v, 64)
        };
        self.finish_sum(reg, x, false);
    }
    fn put_signed(&self, reg: Reg, v: V) {
        self.finish_sum(reg, self.sx(v, 16, 64), false);
    }
    pub(super) fn status(&self, r: u128) -> V {
        if r < 8 {
            self.get(ADDRESS[r as usize])
        } else {
            self.bus(24 + r)
        }
    }
    pub(super) fn set_status(&self, r: u128, v: V) {
        if r < 8 {
            self.set(
                ADDRESS[r as usize],
                if r < 2 {
                    v
                } else {
                    self.and(v, self.k(0x6fff))
                },
            );
        } else {
            self.put_bus(24 + r, v);
        }
    }
    fn offset_address(&self, x: u128, relative: u128) -> V {
        if relative != 0 {
            self.add(self.get(R7), self.k(x))
        } else {
            self.k(x)
        }
    }
    pub(in crate::lift) fn low_status(&self, a: u128, r: u128, k: u128) {
        let reg = ACC[a as usize];
        let idx = r + 8 * (k & 1);
        if k < 2 {
            self.set_status(idx, self.z(self.saturated(reg), 16));
        } else {
            self.put_half(reg, false, self.status(idx));
        }
    }
    pub(in crate::lift) fn status_memory(&self, r: u128, s: u128, d: u128, k: u128) {
        let addr = self.ar(r, s, false).0;
        match k {
            0 => self.store(addr, self.get(REPC)),
            1 | 2 => self.store(addr, self.status(d + 8 * (k - 1))),
            3 => self.set(REPC, self.read(addr)),
            _ => self.set_status(d + 8 * (k - 4), self.read(addr)),
        }
    }
    pub(in crate::lift) fn status_offset(&self, r: u128, x: u128, load: u128) {
        let addr = self.offset_address(x, 1);
        if load != 0 {
            self.set_status(r, self.read(addr));
        } else {
            self.store(addr, self.status(r));
        }
    }
}
