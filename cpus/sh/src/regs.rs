//! The SuperH register file the lifter declares to `relift-ir`: one slot per
//! register of `cpus/sh/sail/sh2.sail`, in the order of the model.
//!
//! SR is split into its fields: T, S, Q and M are one-bit slots and the
//! interrupt mask is a four-bit slot, so SR is built only where an
//! instruction reads it whole (`STC SR`). `ret` and `level` are read only by
//! the entry blocks: the address the exception returns to and the level of
//! the interrupt taken, which the runtime stores before it runs an entry.
//!
//! The SH-2 slots are first, at fixed indices; a later variant appends its
//! own after them, so the SH-2 slots and their context offsets never move.

use relift_ir::{Reg, RegDecl, RegFile, Width};

const fn d(name: &'static str, width: Width) -> RegDecl {
    RegDecl { name, width }
}

/// The SH-2 slots: name and width.
pub static DECLS: [RegDecl; 28] = [
    d("r0", Width::W32),
    d("r1", Width::W32),
    d("r2", Width::W32),
    d("r3", Width::W32),
    d("r4", Width::W32),
    d("r5", Width::W32),
    d("r6", Width::W32),
    d("r7", Width::W32),
    d("r8", Width::W32),
    d("r9", Width::W32),
    d("r10", Width::W32),
    d("r11", Width::W32),
    d("r12", Width::W32),
    d("r13", Width::W32),
    d("r14", Width::W32),
    d("r15", Width::W32),
    d("t", Width::W1),
    d("s", Width::W1),
    d("q", Width::W1),
    d("m", Width::W1),
    d("imask", Width::new(4)),
    d("gbr", Width::W32),
    d("vbr", Width::W32),
    d("mach", Width::W32),
    d("macl", Width::W32),
    d("pr", Width::W32),
    d("ret", Width::W32),
    d("level", Width::new(4)),
];

/// General register `n`, 0 to 15.
pub const fn r(n: u16) -> Reg {
    Reg(n & 15)
}

/// R15, the stack pointer.
pub const SP: Reg = Reg(15);
/// SR.T, bit 0 of SR.
pub const T: Reg = Reg(16);
/// SR.S, bit 1: MAC saturation.
pub const S: Reg = Reg(17);
/// SR.Q, bit 8: the division step's quotient bit.
pub const Q: Reg = Reg(18);
/// SR.M, bit 9: the division step's divisor sign.
pub const M: Reg = Reg(19);
/// SR.I3-I0, bits 7 to 4: the interrupt mask.
pub const IMASK: Reg = Reg(20);
/// Global base register.
pub const GBR: Reg = Reg(21);
/// Vector base register.
pub const VBR: Reg = Reg(22);
/// Multiply-accumulate high.
pub const MACH: Reg = Reg(23);
/// Multiply-accumulate low.
pub const MACL: Reg = Reg(24);
/// Procedure register: the return address of `BSR`, `BSRF` and `JSR`.
pub const PR: Reg = Reg(25);
/// The address an exception entry returns to.
pub const RET: Reg = Reg(26);
/// The level of the interrupt an entry block takes: the new mask.
pub const LEVEL: Reg = Reg(27);

/// The SH-2 register file.
pub fn regs() -> RegFile {
    RegFile::new("sh2", &DECLS)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn layout() {
        let f = regs();
        assert_eq!(f.len(), 28);
        assert_eq!(f.decls()[SP.index()].name, "r15");
        assert_eq!(f.decls()[LEVEL.index()].name, "level");
    }
}
