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
    pub(super) fn mov_src(&self, r: u128) -> V {
        if let Some((reg, n)) = Self::half(r) {
            self.field(self.saturated(reg), n, 16)
        } else {
            self.bus(r)
        }
    }
    pub(super) fn mov_dst(&self, r: u128, v: V) {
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
    fn icr(&self) -> V {
        let status = self.get(STT2);
        self.or(
            self.field(self.get(M3), 0, 4),
            self.or(
                self.sh(self.field(status, 15, 1), 4),
                self.sh(self.field(status, 12, 3), 5),
            ),
        )
    }
    fn set_icr(&self, v: V) {
        self.replace(M3, 0, 4, v);
        self.set(
            STT2,
            self.sel(
                self.bit(v, 4),
                self.and(self.get(STT2), self.k(15)),
                self.get(STT2),
            ),
        );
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
    pub(in crate::lift) fn mov_acc(&self, a: u128, b: u128) {
        self.finish_sum(ACC[b as usize], self.get(ACC[a as usize]), false);
    }
    pub(in crate::lift) fn move_low(&self, a: u128, kind: u128) {
        let reg = ACC[a as usize];
        if kind == 3 {
            self.set(PRPAGE, self.field(self.get(reg), 0, 4));
        } else {
            self.set(
                [X0, X1, Y1, PRPAGE, REPC][kind as usize],
                self.z(self.saturated(reg), 16),
            );
        }
    }
    pub(in crate::lift) fn store_page(&self, a: u128, b: u128, rn: u128) {
        let v = if rn != 0 {
            self.bus(a)
        } else {
            self.field(self.saturated(ACC[a as usize / 2]), 16 * (a as u32 & 1), 16)
        };
        self.store(self.page(b), v);
    }
    fn offset_address(&self, x: u128, relative: u128) -> V {
        if relative != 0 {
            self.add(self.get(R7), self.k(x))
        } else {
            self.k(x)
        }
    }
    pub(in crate::lift) fn store_low(&self, a: u128, x: u128, relative: u128) {
        self.store(
            self.offset_address(x, relative),
            self.z(self.saturated(ACC[2 + a as usize]), 16),
        );
    }
    pub(in crate::lift) fn load_ax(&self, x: u128, b: u128, relative: u128) {
        self.put_signed(
            ACC[2 + b as usize],
            self.read(self.offset_address(x, relative)),
        );
    }
    pub(in crate::lift) fn load_page(&self, x: u128, b: u128, kind: u128) {
        let v = self.read(self.page(x));
        match kind {
            0 => self.put_signed(ACC[b as usize], v),
            1 => self.put_half(ACC[b as usize / 2], b & 1 != 0, v),
            2 => {
                let reg = ACC[2 + b as usize];
                let value = self.or(
                    self.and(self.get(reg), self.wide(0xffffffff00000000)),
                    self.sh(self.z(v, 64), 16),
                );
                self.acc_flags(value);
                self.set(reg, value);
            }
            _ => self.put_bus(b, v),
        }
    }
    pub(in crate::lift) fn move_special(&self, d: u128, kind: u128) {
        let v = match kind {
            0 => self.icr(),
            1 | 6 => self.get(REPC),
            2 => self.get(X0),
            3 => self.get(X1),
            4 => self.get(Y1),
            5 => self.get(PRPAGE),
            7 => self.get(MIXP),
            8 => self.bus(11),
            _ => self.get(R6),
        };
        let reg = ACC[d as usize];
        if matches!(kind, 5 | 6) {
            self.put_half(reg, false, v);
        } else {
            self.put_signed(reg, v);
        }
    }
    pub(in crate::lift) fn load_immediate(&self, x: u128, r: u128, kind: u128) {
        let v = self.k(x);
        match kind {
            0 => self.put_signed(ACC[r as usize], v),
            1 | 4 => self.mov_dst(r, v),
            2 => self.set_icr(v),
            3 | 5 => self.put_half(ACC[2 + r as usize], kind == 3, v),
            6 => self.set_status(r, v),
            _ => self.set_status(8 + r, v),
        }
    }
    pub(in crate::lift) fn step_move(&self, r: u128, s: u128, d: u128, kind: u128) {
        match kind {
            0 => self.put_signed(ACC[d as usize], self.read(self.step(r, s))),
            1 => self.mov_dst(d, self.read(self.step(r, s))),
            2 | 3 => {
                let v = if kind == 2 {
                    self.mov_src(d)
                } else {
                    self.get(R6)
                };
                self.store(self.step(r, s), v);
            }
            _ => self.set(R6, self.read(self.step(r, s))),
        }
    }
    pub(in crate::lift) fn special_bus(&self, r: u128, k: u128) {
        match k {
            0 => self.mov_dst(r, self.read(self.get(SP))),
            1 => self.mov_dst(r, self.get(MIXP)),
            2 => self.set_icr(self.mov_src(r)),
            3 => self.set(MIXP, self.mov_src(r)),
            4 => self.mov_dst(r, self.bus(11)),
            5 => self.mov_dst(r, self.get(R6)),
            _ => self.set(R6, self.mov_src(r)),
        }
    }
    pub(in crate::lift) fn reg_to_b(&self, r: u128, b: u128) {
        let d = ACC[b as usize];
        match r {
            11 => self.finish_sum(d, self.product(0), false),
            24 | 25 => self.finish_sum(d, self.get(ACC[(r - 22) as usize]), false),
            _ => self.put_signed(d, self.mov_src(r)),
        }
    }
    pub(in crate::lift) fn reg_copy(&self, a: u128, b: u128, next: &Next) {
        let Next::Const(pc) = *next else {
            unreachable!()
        };
        match a {
            11 => self.finish_sum(ACC[2 + (b as usize & 1)], self.product(0), false),
            12 if matches!(b, 24 | 25) => {
                self.finish_sum(ACC[(b - 22) as usize], self.wide(pc.into()), false)
            }
            12 => self.mov_dst(b, self.k((pc & 65535).into())),
            _ => self.mov_dst(b, self.mov_src(a)),
        }
    }
    pub(in crate::lift) fn fixed_copy(&self, k: u128) {
        match k {
            0 | 1 => self.set([STEPI0, STEPJ0][k as usize], self.mov_src(28)),
            2 | 3 => self.mov_dst(28, self.get([STEPI0, STEPJ0][k as usize - 2])),
            4 => self.set(R6, self.get(MIXP)),
            5 => self.set(R6, self.bus(11)),
            _ => self.set(MIXP, self.get(R6)),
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
