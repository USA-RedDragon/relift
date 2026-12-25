//! The 6502 register file the lifter declares to `relift-ir`: one slot per
//! register of `cpus/mos6502/sail/mos6502.sail`, in the order of the model.
//!
//! The six flags of P are one-bit slots (N V D I Z C, bits 7, 6, 3, 2, 1
//! and 0 of P; bit 5 reads as 1 and B exists only on the stack). `ea` is
//! the model's address latch, which carries an address across the two
//! blocks of an instruction whose bus cycles depend on a page crossing.
//! `pc` is read only by the interrupt entries: the address the interrupt
//! returns to, which the runtime stores before it runs an entry. `dl` is
//! the model's data latch, which carries a byte read before a decision to
//! the blocks after it. `ft`, `spd` and `mpr0` to `mpr7` are the HuC6280's
//! T flag (bit 5 of P there), clock speed (CSL 0, CSH 1) and memory mapping
//! registers; the other variants never touch them.

use relift_ir::{Reg, RegDecl, RegFile, Width};

const fn d(name: &'static str, width: Width) -> RegDecl {
    RegDecl { name, width }
}

/// The slots: name and width.
pub static DECLS: [RegDecl; 23] = [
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
    d("dl", Width::W8),
    d("ft", Width::W1),
    d("spd", Width::W1),
    d("mpr0", Width::W8),
    d("mpr1", Width::W8),
    d("mpr2", Width::W8),
    d("mpr3", Width::W8),
    d("mpr4", Width::W8),
    d("mpr5", Width::W8),
    d("mpr6", Width::W8),
    d("mpr7", Width::W8),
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
/// The data latch.
pub const DL: Reg = Reg(12);
/// HuC6280: the T flag, bit 5 of P.
pub const FT: Reg = Reg(13);
/// HuC6280: the clock speed, 0 after CSL (1.79 MHz), 1 after CSH (7.16
/// MHz).
pub const SPD: Reg = Reg(14);
/// HuC6280: MPR0, the 8 KiB bank of logical 0x0000 to 0x1FFF.
pub const MPR0: Reg = Reg(15);
/// HuC6280: MPR1 (0x2000 to 0x3FFF).
pub const MPR1: Reg = Reg(16);
/// HuC6280: MPR2 (0x4000 to 0x5FFF).
pub const MPR2: Reg = Reg(17);
/// HuC6280: MPR3 (0x6000 to 0x7FFF).
pub const MPR3: Reg = Reg(18);
/// HuC6280: MPR4 (0x8000 to 0x9FFF).
pub const MPR4: Reg = Reg(19);
/// HuC6280: MPR5 (0xA000 to 0xBFFF).
pub const MPR5: Reg = Reg(20);
/// HuC6280: MPR6 (0xC000 to 0xDFFF).
pub const MPR6: Reg = Reg(21);
/// HuC6280: MPR7 (0xE000 to 0xFFFF).
pub const MPR7: Reg = Reg(22);
/// HuC6280: the memory mapping registers MPR0 to MPR7.
pub const MPR: [Reg; 8] = [MPR0, MPR1, MPR2, MPR3, MPR4, MPR5, MPR6, MPR7];

/// The register file.
pub fn regs() -> RegFile {
    RegFile::new("mos6502", &DECLS)
}

/// The flag slots with their bit in P.
pub const P_BITS: [(Reg, u32); 6] = [(FN, 7), (FV, 6), (FD, 3), (FI, 2), (FZ, 1), (FC, 0)];
