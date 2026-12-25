//! The 6809 register file the lifter declares to `relift-ir`: one slot per
//! register of `cpus/m6809/sail/m6809.sail`, in the order of the model.
//!
//! The eight flags of CC are one-bit slots (E F H I N Z V C, bits 7 to 0 of
//! CC). D is the pair A and B. `pc` is read only by the interrupt entries:
//! the address the interrupt returns to, which the runtime stores before it
//! runs an entry. `vec` is the vector address CWAI took from the line that
//! woke it, kept for the wake-up entry.

use relift_ir::{Reg, RegDecl, RegFile, Width};

const fn d(name: &'static str, width: Width) -> RegDecl {
    RegDecl { name, width }
}

/// The slots: name and width.
pub static DECLS: [RegDecl; 17] = [
    d("a", Width::W8),
    d("b", Width::W8),
    d("dp", Width::W8),
    d("fe", Width::W1),
    d("ff", Width::W1),
    d("fh", Width::W1),
    d("fi", Width::W1),
    d("fn", Width::W1),
    d("fz", Width::W1),
    d("fv", Width::W1),
    d("fc", Width::W1),
    d("x", Width::W16),
    d("y", Width::W16),
    d("u", Width::W16),
    d("s", Width::W16),
    d("pc", Width::W16),
    d("vec", Width::W16),
];

/// Accumulator A.
pub const A: Reg = Reg(0);
/// Accumulator B.
pub const B: Reg = Reg(1);
/// Direct page register.
pub const DP: Reg = Reg(2);
/// Entire-state flag, bit 7 of CC.
pub const FE: Reg = Reg(3);
/// FIRQ mask, bit 6.
pub const FF: Reg = Reg(4);
/// Half carry, bit 5.
pub const FH: Reg = Reg(5);
/// IRQ mask, bit 4.
pub const FI: Reg = Reg(6);
/// Negative, bit 3.
pub const FN: Reg = Reg(7);
/// Zero, bit 2.
pub const FZ: Reg = Reg(8);
/// Overflow, bit 1.
pub const FV: Reg = Reg(9);
/// Carry, bit 0.
pub const FC: Reg = Reg(10);
/// Index X.
pub const X: Reg = Reg(11);
/// Index Y.
pub const Y: Reg = Reg(12);
/// User stack pointer.
pub const U: Reg = Reg(13);
/// System stack pointer.
pub const S: Reg = Reg(14);
/// The address an interrupt entry returns to.
pub const PC: Reg = Reg(15);
/// The vector address a CWAI took.
pub const VEC: Reg = Reg(16);

/// The register file.
pub fn regs() -> RegFile {
    RegFile::new("m6809", &DECLS)
}

/// The flag slots with their bit in CC.
pub const CC_BITS: [(Reg, u32); 8] = [
    (FE, 7),
    (FF, 6),
    (FH, 5),
    (FI, 4),
    (FN, 3),
    (FZ, 2),
    (FV, 1),
    (FC, 0),
];
