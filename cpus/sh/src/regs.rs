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
pub static DECLS: [RegDecl; 28] = SH2;

const SH2: [RegDecl; 28] = [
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

/// The SH-4 slots: the SH-2's, then the SR bits MD, RB, BL and FD, SSR,
/// SPC, SGR, DBR, TRA, EXPEVT, INTEVT, the other bank's R0 to R7, FPSCR,
/// FPUL, FR0 to FR15 (the bank FPSCR.FR selects) and XF0 to XF15 (the
/// other).
pub static SH4_DECLS: [RegDecl; 81] = sh4_decls();

const SH4_MORE: [RegDecl; 53] = [
    d("md", Width::W1),
    d("rb", Width::W1),
    d("bl", Width::W1),
    d("fd", Width::W1),
    d("ssr", Width::W32),
    d("spc", Width::W32),
    d("sgr", Width::W32),
    d("dbr", Width::W32),
    d("tra", Width::W32),
    d("expevt", Width::W32),
    d("intevt", Width::W32),
    d("r0_bank", Width::W32),
    d("r1_bank", Width::W32),
    d("r2_bank", Width::W32),
    d("r3_bank", Width::W32),
    d("r4_bank", Width::W32),
    d("r5_bank", Width::W32),
    d("r6_bank", Width::W32),
    d("r7_bank", Width::W32),
    d("fpscr", Width::W32),
    d("fpul", Width::W32),
    d("fr0", Width::W32),
    d("fr1", Width::W32),
    d("fr2", Width::W32),
    d("fr3", Width::W32),
    d("fr4", Width::W32),
    d("fr5", Width::W32),
    d("fr6", Width::W32),
    d("fr7", Width::W32),
    d("fr8", Width::W32),
    d("fr9", Width::W32),
    d("fr10", Width::W32),
    d("fr11", Width::W32),
    d("fr12", Width::W32),
    d("fr13", Width::W32),
    d("fr14", Width::W32),
    d("fr15", Width::W32),
    d("xf0", Width::W32),
    d("xf1", Width::W32),
    d("xf2", Width::W32),
    d("xf3", Width::W32),
    d("xf4", Width::W32),
    d("xf5", Width::W32),
    d("xf6", Width::W32),
    d("xf7", Width::W32),
    d("xf8", Width::W32),
    d("xf9", Width::W32),
    d("xf10", Width::W32),
    d("xf11", Width::W32),
    d("xf12", Width::W32),
    d("xf13", Width::W32),
    d("xf14", Width::W32),
    d("xf15", Width::W32),
];

const fn sh4_decls() -> [RegDecl; 81] {
    let mut out = [d("", Width::W1); 81];
    let mut i = 0;
    while i < 28 {
        out[i] = SH2[i];
        i += 1;
    }
    while i < 81 {
        out[i] = SH4_MORE[i - 28];
        i += 1;
    }
    out
}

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

/// SR.MD, bit 30 (SH-4): privileged mode.
pub const MD: Reg = Reg(28);
/// SR.RB, bit 29 (SH-4): the bank R0 to R7 hold, MD and RB together.
pub const RB: Reg = Reg(29);
/// SR.BL, bit 28 (SH-4): exceptions and interrupts blocked.
pub const BL: Reg = Reg(30);
/// SR.FD, bit 15 (SH-4): the FPU disabled.
pub const FD: Reg = Reg(31);
/// Saved status register (SH-4).
pub const SSR: Reg = Reg(32);
/// Saved program counter (SH-4).
pub const SPC: Reg = Reg(33);
/// Saved R15 (SH-4).
pub const SGR: Reg = Reg(34);
/// Debug base register (SH-4).
pub const DBR: Reg = Reg(35);
/// TRAPA's immediate times 4 (SH-4).
pub const TRA: Reg = Reg(36);
/// The code of the last exception (SH-4).
pub const EXPEVT: Reg = Reg(37);
/// The code of the last interrupt (SH-4).
pub const INTEVT: Reg = Reg(38);

/// R`n` of the bank R0 to R7 do not hold (SH-4), `n` 0 to 7.
pub const fn bank(n: u16) -> Reg {
    Reg(39 + (n & 7))
}

/// FPSCR (SH-4): bits 21 to 0 (FR, SZ, PR, DN, cause, enable, flag, RM).
pub const FPSCR: Reg = Reg(47);
/// FPUL (SH-4): the FPU's communication register.
pub const FPUL: Reg = Reg(48);

/// FR`n` (SH-4), `n` 0 to 15: the floating-point bank FPSCR.FR selects.
pub const fn fr(n: u16) -> Reg {
    Reg(49 + (n & 15))
}

/// XF`n` (SH-4), `n` 0 to 15: the other floating-point bank.
pub const fn xf(n: u16) -> Reg {
    Reg(65 + (n & 15))
}

/// The SH-2 register file.
pub fn regs() -> RegFile {
    RegFile::new("sh2", &DECLS)
}

/// The register file of `variant`.
pub fn file(variant: crate::Variant) -> RegFile {
    match variant {
        crate::Variant::Sh2 => regs(),
        crate::Variant::Sh4 => RegFile::new("sh4", &SH4_DECLS),
    }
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
        let f = file(crate::Variant::Sh4);
        assert_eq!(f.len(), 81);
        assert_eq!(f.decls()[..28], DECLS);
        assert_eq!(f.decls()[INTEVT.index()].name, "intevt");
        assert_eq!(f.decls()[bank(7).index()].name, "r7_bank");
        assert_eq!(f.decls()[FPSCR.index()].name, "fpscr");
        assert_eq!(f.decls()[FPUL.index()].name, "fpul");
        assert_eq!(f.decls()[fr(15).index()].name, "fr15");
        assert_eq!(f.decls()[xf(0).index()].name, "xf0");
        assert_eq!(f.decls()[xf(15).index()].name, "xf15");
    }
}
