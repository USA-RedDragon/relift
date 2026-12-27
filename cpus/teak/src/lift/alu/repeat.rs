use super::*;
const FRAMES: [[Reg; 4]; 4] = [
    [LOOP0START, LOOP0END, LOOP0HIGH, LC],
    [LOOP1START, LOOP1END, LOOP1HIGH, LOOP1COUNT],
    [LOOP2START, LOOP2END, LOOP2HIGH, LOOP2COUNT],
    [LOOP3START, LOOP3END, LOOP3HIGH, LOOP3COUNT],
];
impl State<'_> {
    fn depth(&self) -> V {
        self.field(self.get(STT2), 12, 3)
    }
    fn set_depth(&self, n: V) {
        self.replace(STT2, 12, 4, self.or(n, self.sh(self.z(self.nz(n), 16), 3)));
    }
    fn check_loop(&self, invalid: V) {
        self.b
            .borrow_mut()
            .intrinsic("teak_check_loop", &[invalid], None);
    }
    pub(super) fn loop_counter(&self, write: Option<V>) -> V {
        let n = self.depth();
        let mut v = self.get(LC);
        for (i, frame) in FRAMES.iter().enumerate().rev() {
            let reg = frame[3];
            let hit = self.eq(n, self.k((i + 1) as u128));
            let hit = if i == 0 {
                self.or(hit, self.inv(self.nz(n)))
            } else {
                hit
            };
            v = self.sel(hit, self.get(reg), v);
            if let Some(x) = write {
                self.set(reg, self.sel(hit, x, self.get(reg)));
            }
        }
        v
    }
    fn repeat_source(&self, k: u128, v: u128) -> V {
        match k {
            0 => self.k(v),
            1 => self.bus(v),
            _ => self.get(R6),
        }
    }
    pub(in crate::lift) fn repeat_one(&self, k: u128, v: u128) {
        self.set(REPC, self.repeat_source(k, v));
        self.set(REP, self.k(1));
    }
    pub(in crate::lift) fn block_repeat(&self, k: u128, v: u128, end: u128, next: &Next) {
        let Next::Const(pc) = *next else {
            unreachable!()
        };
        let pc = u128::from(pc);
        let end = if k == 0 { end | (pc & 0x30000) } else { end };
        let data = [
            self.k(pc & 65535),
            self.k(end & 65535),
            self.k((pc >> 16) | ((end >> 16) << 8)),
            self.repeat_source(k, v),
        ];
        let n = self.depth();
        self.check_loop(self.eq(n, self.k(4)));
        for (i, frame) in FRAMES.iter().enumerate() {
            let hit = self.eq(n, self.k(i as u128));
            for (&r, val) in frame.iter().zip(data) {
                self.set(r, self.sel(hit, val, self.get(r)));
            }
        }
        self.set_depth(self.add(n, self.k(1)));
    }
    pub(in crate::lift) fn leave_loop(&self, _: u128) {
        let n = self.depth();
        self.check_loop(self.inv(self.nz(n)));
        self.set_depth(self.sub(n, self.k(1)));
    }
    fn slide(&self, n: V, restore: bool) {
        for j in 0..3 {
            let i = if restore { 2 - j } else { j };
            let (src, dst) = if restore { (i, i + 1) } else { (i + 1, i) };
            let mut hit = self.nz(n);
            for k in 1..=src {
                hit = self.and(hit, self.inv(self.eq(n, self.k(k as u128))));
            }
            for (s, d) in FRAMES[src].into_iter().zip(FRAMES[dst]) {
                self.set(d, self.sel(hit, self.get(s), self.get(d)));
            }
        }
    }
    pub(in crate::lift) fn repeat_frame(&self, restore: u128, a: u128) {
        let n = self.depth();
        let unit = if a == 4 {
            self.k(8)
        } else {
            self.field(
                self.get([AR0, AR1][a as usize / 2]),
                if a & 1 == 0 { 13 } else { 10 },
                3,
            )
        };
        let mut p = self.get(SP);
        for (i, r) in RN.iter().enumerate() {
            p = self.sel(self.eq(unit, self.k(i as u128)), self.get(*r), p);
        }
        if restore != 0 {
            self.check_loop(self.eq(n, self.k(4)));
            self.slide(n, true);
            let flag = self.read(p);
            let valid = self.bit(flag, 15);
            self.check_loop(self.and(self.nz(n), self.inv(valid)));
            self.set(LOOP0HIGH, self.and(flag, self.k(0x303)));
            for r in [LOOP0END, LOOP0START, LC] {
                p = self.add(p, self.k(1));
                self.set(r, self.read(p));
            }
            p = self.add(p, self.k(1));
            self.set_depth(self.add(n, self.z(valid, 16)));
        } else {
            let flag = self.or(
                self.get(LOOP0HIGH),
                self.and(self.get(STT2), self.k(0x8000)),
            );
            for val in [self.get(LC), self.get(LOOP0START), self.get(LOOP0END), flag] {
                p = self.sub(p, self.k(1));
                self.store(p, val);
            }
            self.slide(n, false);
            self.set_depth(self.sub(n, self.z(self.nz(n), 16)));
        }
        for (i, r) in RN.into_iter().chain([SP]).enumerate() {
            self.set(
                r,
                self.sel(self.eq(unit, self.k(i as u128)), p, self.get(r)),
            );
        }
    }
}
