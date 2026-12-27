use super::*;
fn layout(r: u128) -> &'static [(Reg, u32, u32, u32)] {
    match r {
        0 => &[(R0, 0, 0, 16)],
        1 => &[(R1, 0, 0, 16)],
        2 => &[(R2, 0, 0, 16)],
        3 => &[(R3, 0, 0, 16)],
        4 => &[(R4, 0, 0, 16)],
        5 => &[(R5, 0, 0, 16)],
        6 => &[(R7, 0, 0, 16)],
        7 => &[(Y0, 0, 0, 16)],
        8 => &[
            (M0, 0, 0, 1),
            (IE, 0, 1, 1),
            (M3, 8, 2, 2),
            (FLAGS, 8, 4, 1),
            (FLAGS, 6, 5, 1),
            (FLAGS, 7, 5, 1),
            (FLAGS, 5, 6, 1),
            (FLAGS, 3, 7, 1),
            (FLAGS, 4, 8, 1),
            (FLAGS, 2, 9, 1),
            (FLAGS, 1, 10, 1),
            (FLAGS, 0, 11, 1),
            (A0, 32, 12, 4),
        ],
        9 => &[(PAGE, 0, 0, 8), (PS0, 0, 10, 2), (A1, 32, 12, 4)],
        10 => &[
            (M2, 0, 0, 6),
            (M3, 10, 6, 1),
            (M0, 7, 7, 3),
            (FLAGS, 9, 10, 2),
            (STT2, 2, 13, 1),
            (STT2, 0, 14, 2),
        ],
        13 => &[(SP, 0, 0, 16)],
        14 => &[(STEPI, 0, 0, 7), (MODI, 0, 7, 9)],
        15 => &[(STEPJ, 0, 0, 7), (MODJ, 0, 7, 9)],
        16 => &[(B0, 16, 0, 16)],
        17 => &[(B1, 16, 0, 16)],
        18 => &[(B0, 0, 0, 16)],
        19 => &[(B1, 0, 0, 16)],
        20 => &[(EXT0, 0, 0, 16)],
        21 => &[(EXT1, 0, 0, 16)],
        22 => &[(EXT2, 0, 0, 16)],
        23 => &[(EXT3, 0, 0, 16)],
        26 => &[(A0, 0, 0, 16)],
        27 => &[(A1, 0, 0, 16)],
        28 => &[(A0, 16, 0, 16)],
        29 => &[(A1, 16, 0, 16)],
        31 => &[(SV, 0, 0, 16)],
        32 => &[
            (FLAGS, 6, 0, 1),
            (FLAGS, 7, 1, 1),
            (FLAGS, 5, 2, 1),
            (FLAGS, 3, 3, 1),
            (FLAGS, 4, 4, 1),
            (FLAGS, 2, 5, 1),
            (FLAGS, 1, 6, 1),
            (FLAGS, 0, 7, 1),
            (FC1, 0, 11, 1),
        ],
        33 => &[
            (FLAGS, 8, 4, 1),
            (FLAGS, 9, 10, 2),
            (PE0, 0, 14, 1),
            (PE1, 0, 15, 1),
        ],
        34 => &[(STT2, 0, 0, 4), (PCMHI, 0, 6, 2), (STT2, 12, 12, 4)],
        36 => &[(M0, 0, 0, 10), (PS0, 0, 10, 2), (PS1, 0, 13, 2)],
        37 => &[(PAGE, 0, 0, 8), (M1, 12, 12, 4)],
        38 => &[(M2, 0, 0, 16)],
        39 => &[(M3, 0, 0, 7), (IE, 0, 7, 1), (M3, 8, 8, 4), (M3, 13, 13, 3)],
        _ => unreachable!(),
    }
}
impl State<'_> {
    pub(in crate::lift) fn bus(&self, r: u128) -> V {
        if r == 32 + 8 {
            return self.get(R6);
        }
        if r == 30 {
            return self.loop_counter(None);
        }
        if matches!(r, 24 | 25) {
            return self.z(self.get([A0, A1][r as usize - 24]), 16);
        }
        if r == 11 {
            return self.field(self.product(0), 16, 16);
        }
        layout(r)
            .iter()
            .fold(self.k(0), |v, &(reg, at, shift, bits)| {
                self.or(
                    v,
                    self.sh(self.field(self.get(reg), at, bits), shift.into()),
                )
            })
    }
    pub(in crate::lift) fn write_bus_flags(&self, r: u128, v: V, flags: V) {
        self.set(FLAGS, flags);
        if r == 40 {
            self.set(R6, v);
        } else {
            self.put_bus(r, v);
        }
    }
    pub(super) fn put_bus(&self, r: u128, v: V) {
        if r == 30 {
            self.loop_counter(Some(v));
            return;
        }
        if r == 11 {
            self.replace(P0, 16, 16, v);
            self.set(PE0, self.field(v, 15, 1));
            return;
        }
        for &(reg, at, shift, bits) in layout(r) {
            let x = self.field(v, shift, bits);
            match (reg, at) {
                (FLAGS, 9) => (),
                (STT2, 12) => {
                    let clear = self.bit(v, 15);
                    self.replace(
                        STT2,
                        12,
                        4,
                        self.sel(clear, self.k(0), self.field(self.get(STT2), 12, 4)),
                    );
                }
                (STT2, _) => (),
                (M0, 0) if bits == 10 => {
                    self.replace(M0, 0, 10, self.or(self.and(x, self.k(0x3e3)), self.k(4)))
                }
                (A0 | A1, 32) => self.replace(reg, 32, 32, self.sx(x, 4, 32)),
                _ => self.replace(reg, at, bits, x),
            }
        }
    }
}
