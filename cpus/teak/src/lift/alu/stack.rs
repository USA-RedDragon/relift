use super::*;
impl State<'_> {
    fn program_read(&self, addr: V) -> V {
        self.b
            .borrow_mut()
            .intrinsic("teak_program_read", &[addr], Some(Width::W16))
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
