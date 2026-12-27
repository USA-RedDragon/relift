use super::*;
impl State<'_> {
    fn switch(&self, a: Reg, b: Reg) {
        let x = self.get(a);
        self.set(a, self.get(b));
        self.set(b, x);
    }
    pub(in crate::lift) fn bank(&self, mask: u128) {
        for (bit, a, b) in [(1, R4, R4B), (2, R1, R1B), (3, R0, R0B), (4, R7, R7B)] {
            if mask & (1 << bit) != 0 {
                self.switch(a, b);
            }
        }
        let wide = self.bit(self.get(M1), 12);
        for (bit, a, b, m, n, x, y) in [
            (0, STEPI, STEPIB, MODI, MODIB, STEPI0, STEPI0B),
            (5, STEPJ, STEPJB, MODJ, MODJB, STEPJ0, STEPJ0B),
        ] {
            if mask & (1 << bit) != 0 {
                self.switch(a, b);
                self.switch(m, n);
                let v = self.get(x);
                let w = self.get(y);
                self.set(x, self.sel(wide, w, v));
                self.set(y, self.sel(wide, v, w));
            }
        }
    }
    pub(in crate::lift) fn bank_address(&self, mode: u128, a: u128, b: u128) {
        for (i, (x, y)) in [
            (AR0, SAR0),
            (AR1, SAR1),
            (ARP0, SARP0),
            (ARP1, SARP1),
            (ARP2, SARP2),
            (ARP3, SARP3),
        ]
        .into_iter()
        .enumerate()
        {
            if mode == 0 || (mode != 3 && i == a as usize) || (mode != 1 && i == 2 + b as usize) {
                self.switch(x, y);
            }
        }
    }
    pub(in crate::lift) fn context(&self, restore: u128) {
        let restore = restore != 0;
        if restore {
            self.replace(FLAGS, 0, 9, self.get(SFLAGS));
            self.set(FC1, self.get(SFC1));
        } else {
            self.set(SFLAGS, self.field(self.get(FLAGS), 0, 9));
            self.set(SFC1, self.get(FC1));
        }
        for (a, b) in [
            (PCMHI, SPCMHI),
            (PS0, SPS0),
            (PS1, SPS1),
            (PAGE, SPAGE),
            (M1, SM1),
            (M2, SM2),
        ] {
            self.switch(a, b);
        }
        for (a, b, mask) in [(M0, SM0, 0xe3), (M3, SM3, 0xf00)] {
            let current = self.get(a);
            let m = self.k(mask);
            self.set(a, self.or(self.and(current, self.inv(m)), self.get(b)));
            self.set(b, self.and(current, m));
        }
        self.bank_address(0, 0, 0);
        let mode = self.get(M3);
        let keep = self.bit(mode, 15);
        let (src, dst) = if restore {
            (REPCS, REPC)
        } else {
            (REPC, REPCS)
        };
        self.set(dst, self.sel(keep, self.get(dst), self.get(src)));
        let exchange = self.bit(mode, 13);
        let a = self.get(A1);
        let b = self.get(B1);
        if restore {
            self.set(A1, self.sel(exchange, b, self.get(A1S)));
            self.set(B1, self.sel(exchange, a, self.get(B1S)));
        } else {
            self.set(A1S, self.sel(exchange, self.get(A1S), a));
            self.set(B1S, self.sel(exchange, self.get(B1S), b));
            self.set(A1, self.sel(exchange, b, a));
            self.set(B1, self.sel(exchange, a, b));
            let flags = self.get(FLAGS);
            self.acc_flags(b);
            self.set(FLAGS, self.sel(exchange, self.get(FLAGS), flags));
        }
    }
    fn save_pc(&self, pc: u64, active: V) {
        let sp = self.get(SP);
        let first = self.sub(sp, self.k(1));
        let second = self.sub(sp, self.k(2));
        let cpc = self.bit(self.get(M3), 14);
        let hi = self.k((pc >> 16).into());
        let lo = self.k((pc & 65535).into());
        for (addr, val) in [
            (first, self.sel(cpc, hi, lo)),
            (second, self.sel(cpc, lo, hi)),
        ] {
            self.b
                .borrow_mut()
                .intrinsic("teak_store_if", &[active, addr, val], None);
        }
        self.set(SP, self.sel(active, second, sp));
    }
    pub(in crate::lift) fn call_direct(
        &self,
        address: u128,
        relative: u128,
        cc: u128,
        next: &mut Next,
    ) {
        let Next::Const(pc) = *next else {
            unreachable!()
        };
        let cond = self.passes(cc);
        self.save_pc(pc, cond);
        let taken = (address as u64 + relative as u64 * pc) & 0x3ffff;
        *next = if cc == 0 {
            Next::Const(taken)
        } else {
            Next::Select {
                cond,
                taken,
                not_taken: pc,
            }
        };
    }
    pub(in crate::lift) fn call_acc(&self, a: u128, full: u128, next: &mut Next) {
        let Next::Const(pc) = *next else {
            unreachable!()
        };
        self.save_pc(pc, self.bit(self.k(1), 0));
        let target = self.and(
            self.get(ACC[2 + a as usize]),
            self.wide(if full == 0 { 65535 } else { 0x3ffff }),
        );
        *next = Next::Dynamic(self.z(target, 32));
    }
    pub(in crate::lift) fn return_pc(
        &self,
        cc: u128,
        interrupt: u128,
        drop: u128,
        next: &mut Next,
    ) {
        let Next::Const(pc) = *next else {
            unreachable!()
        };
        let cond = self.passes(cc);
        let sp = self.get(SP);
        let read = |p| {
            self.b
                .borrow_mut()
                .intrinsic("teak_read_if", &[cond, p], Some(Width::W16))
        };
        let a = read(sp);
        let b = read(self.add(sp, self.k(1)));
        let cpc = self.bit(self.get(M3), 14);
        let h = self.sel(cpc, b, a);
        let l = self.sel(cpc, a, b);
        let target = self.b.borrow_mut().concat(h, l);
        self.set(SP, self.add(sp, self.k(2 + drop)));
        if interrupt != 0 {
            self.set(IE, self.k(1));
        }
        if interrupt == 2 {
            self.context(1);
        }
        self.predicate(cond);
        *next = Next::Dynamic(self.sel(cond, target, self.z(self.wide(pc.into()), 32)));
    }
}
