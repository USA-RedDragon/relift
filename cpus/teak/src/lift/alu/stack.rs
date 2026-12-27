use super::*;
impl State<'_> {
    pub(super) fn push(&self, v: V) {
        let p = self.sub(self.get(SP), self.k(1));
        self.set(SP, p);
        self.store(p, v);
    }
    pub(super) fn pop(&self) -> V {
        let p = self.get(SP);
        self.set(SP, self.add(p, self.k(1)));
        self.read(p)
    }
    fn push_two(&self, v: V) {
        self.push(self.z(v, 16));
        self.push(self.field(v, 16, 16));
    }
    fn pop_two(&self) -> V {
        let h = self.pop();
        let l = self.pop();
        self.b.borrow_mut().concat(h, l)
    }
    pub(in crate::lift) fn push_imm(&self, x: u128) {
        self.push(self.k(x));
    }
    pub(in crate::lift) fn stack_bus(&self, r: u128, pop: u128) {
        if pop == 0 {
            self.push(self.mov_src(r));
        } else {
            self.mov_dst(r, self.pop());
        }
    }
    pub(in crate::lift) fn stack_ext(&self, a: u128, pop: u128) {
        let reg = ACC[a as usize];
        if pop == 0 {
            self.push(self.field(self.saturated(reg), 32, 16));
        } else {
            let v = self.or(
                self.and(self.get(reg), self.wide(0xffffffff)),
                self.sh(self.sx(self.pop(), 8, 64), 32),
            );
            self.acc_flags(v);
            self.set(reg, v);
        }
    }
    pub(in crate::lift) fn stack_status(&self, r: u128, pop: u128) {
        if pop == 0 {
            self.push(self.status(r));
        } else {
            self.set_status(r, self.pop());
        }
    }
    pub(in crate::lift) fn stack_product(&self, i: u128, pop: u128) {
        if pop == 0 {
            self.push_two(self.product(i as usize));
        } else {
            self.put_product(i as usize, self.pop_two());
        }
    }
    pub(in crate::lift) fn stack_special(&self, r: u128, pop: u128) {
        let reg = [PRPAGE, R6, REPC, X0, X1, Y1, B0, B1][r as usize];
        if pop == 0 {
            self.push(self.get(reg));
        } else if r >= 6 {
            self.finish_sum(reg, self.sx(self.pop(), 16, 64), false);
        } else {
            self.set(reg, self.pop());
        }
    }
    pub(in crate::lift) fn stack_acc(&self, a: u128, pop: u128) {
        let reg = ACC[a as usize];
        if pop == 0 {
            self.push_two(self.saturated(reg));
        } else {
            let v = self.sx(self.pop_two(), 32, 64);
            self.acc_flags(v);
            self.set(reg, v);
        }
    }
    pub(super) fn program_ptr(&self, v: V) -> V {
        let page = self.get(PCMHI);
        self.b.borrow_mut().concat(page, v)
    }
    fn program_read(&self, addr: V) -> V {
        self.b
            .borrow_mut()
            .intrinsic("teak_program_read", &[addr], Some(Width::W16))
    }
    pub(in crate::lift) fn program_store(&self, r: u128, s: u128, u: u128, t: u128) {
        let src = self.step(r, s);
        let dst = self.program_ptr(self.step(4 + u, t));
        let v = self.read(src);
        self.b
            .borrow_mut()
            .intrinsic("teak_program_write", &[dst, v], None);
    }
    pub(in crate::lift) fn program_load(&self, a: u128, d: u128, full: u128) {
        let v = self.get(ACC[2 + a as usize]);
        let src = if full != 0 {
            self.z(self.and(v, self.wide(0x3ffff)), 32)
        } else {
            self.program_ptr(self.z(v, 16))
        };
        self.mov_dst(d, self.program_read(src));
    }
    pub(in crate::lift) fn program_copy(&self, r: u128, s: u128, u: u128, t: u128) {
        let src = self.program_ptr(self.step(r, s));
        let dst = self.step(u, t);
        self.store(dst, self.program_read(src));
    }
    pub(in crate::lift) fn program_jump(&self, a: u128, indirect: u128, next: &mut Next) {
        let v = self.get(ACC[a as usize]);
        let target = if indirect == 0 {
            self.z(v, 32)
        } else {
            let ptr = self.and(v, self.wide(0x3ffff));
            let hi = self.program_read(self.z(ptr, 32));
            let lo = self.program_read(self.z(self.add(ptr, self.wide(1)), 32));
            self.b.borrow_mut().concat(hi, lo)
        };
        *next = Next::Dynamic(target);
    }
}
