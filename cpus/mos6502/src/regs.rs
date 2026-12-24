//! The 6502 register file the lifter declares to `relift-ir`: one slot per
//! register of `cpus/mos6502/sail/mos6502.sail`, in the order of the model.
//!
//! The six flags of P are one-bit slots (N V D I Z C, bits 7, 6, 3, 2, 1
//! and 0 of P; bit 5 reads as 1 and B exists only on the stack). `ea` is
//! the model's address latch, which carries an address across the two
//! blocks of an instruction whose bus cycles depend on a page crossing.
//! `pc` is read only by the interrupt entries: the address the interrupt
//! returns to, which the runtime stores before it runs an entry.

use relift_ir::{Reg, RegDecl, RegFile, Width};

const fn d(name: &'static str, width: Width) -> RegDecl {
    RegDecl { name, width }
}

/// The slots: name and width.
pub static DECLS: [RegDecl; 12] = [
    d("a", Width::W8),
    d("x", Width::W8),
    d("y", Width::W8),
    d("s", Width::W8),
    d("fn", Width::W1),
    d("fv", Width::W1),
    d("fd", Width::W1),
    d("fi", Width::W1),
    d("fz", Width::W1),
    d("fc", Width::W1),
    d("ea", Width::W16),
    d("pc", Width::W16),
];

/// Accumulator.
pub const A: Reg = Reg(0);
/// Index X.
pub const X: Reg = Reg(1);
/// Index Y.
pub const Y: Reg = Reg(2);
/// Stack pointer (page 1).
pub const S: Reg = Reg(3);
/// Negative flag, bit 7 of P.
pub const FN: Reg = Reg(4);
/// Overflow flag, bit 6.
pub const FV: Reg = Reg(5);
/// Decimal flag, bit 3.
pub const FD: Reg = Reg(6);
/// Interrupt disable flag, bit 2.
pub const FI: Reg = Reg(7);
/// Zero flag, bit 1.
pub const FZ: Reg = Reg(8);
/// Carry flag, bit 0.
pub const FC: Reg = Reg(9);
/// The address latch.
pub const EA: Reg = Reg(10);
/// The address an interrupt entry returns to.
pub const PC: Reg = Reg(11);

/// The register file.
pub fn regs() -> RegFile {
    RegFile::new("mos6502", &DECLS)
}

/// The flag slots with their bit in P.
pub const P_BITS: [(Reg, u32); 6] = [(FN, 7), (FV, 6), (FD, 3), (FI, 2), (FZ, 1), (FC, 0)];
