//! The SPC700 register file the lifter declares to `relift-ir`: one slot
//! per register of `cpus/spc700/sail/spc700.sail`, in the order of the
//! model.
//!
//! The flags of PSW are one-bit slots (N V P B H I Z C, bits 7 to 0). P
//! selects the direct page (0x00xx or 0x01xx); the stack is in page 1.
//! PC is not a slot: a block's address is its instruction's.

use relift_ir::{Reg, RegDecl, RegFile, Width};

const fn d(name: &'static str, width: Width) -> RegDecl {
    RegDecl { name, width }
}

/// The slots: name and width.
pub static DECLS: [RegDecl; 12] = [
    d("a", Width::W8),
    d("x", Width::W8),
    d("y", Width::W8),
    d("sp", Width::W8),
    d("fn", Width::W1),
    d("fv", Width::W1),
    d("fp", Width::W1),
    d("fb", Width::W1),
    d("fh", Width::W1),
    d("fi", Width::W1),
    d("fz", Width::W1),
    d("fc", Width::W1),
];

/// The accumulator (the low byte of YA).
pub const A: Reg = Reg(0);
/// Index X.
pub const X: Reg = Reg(1);
/// Index Y (the high byte of YA).
pub const Y: Reg = Reg(2);
/// Stack pointer, in page 1.
pub const SP: Reg = Reg(3);
/// Negative flag, bit 7 of PSW.
pub const FN: Reg = Reg(4);
/// Overflow flag, bit 6.
pub const FV: Reg = Reg(5);
/// Direct page flag, bit 5.
pub const FP: Reg = Reg(6);
/// Break flag, bit 4.
pub const FB: Reg = Reg(7);
/// Half-carry flag, bit 3.
pub const FH: Reg = Reg(8);
/// Interrupt enable flag, bit 2.
pub const FI: Reg = Reg(9);
/// Zero flag, bit 1.
pub const FZ: Reg = Reg(10);
/// Carry flag, bit 0.
pub const FC: Reg = Reg(11);

/// The register file.
pub fn regs() -> RegFile {
    RegFile::new("spc700", &DECLS)
}

/// The flag slots with their bit in PSW.
pub const PSW_BITS: [(Reg, u32); 8] = [
    (FN, 7),
    (FV, 6),
    (FP, 5),
    (FB, 4),
    (FH, 3),
    (FI, 2),
    (FZ, 1),
    (FC, 0),
];
