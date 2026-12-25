//! The 65C816 register file the lifter declares to `relift-ir`: one slot
//! per register of `cpus/w65c816/sail/w65c816.sail`, in the order of the
//! model.
//!
//! `a` is the whole 16-bit accumulator (C; B is its high byte). The flags
//! of P are one-bit slots (N V M X D I Z C, bits 7 to 0; in emulation
//! mode bit 5 reads as 1 and bit 4 is B, which exists only on the stack).
//! `fe`, `fm` and `fx` hold E, M and X: a block of one template set never
//! reads them, as its set fixes them, and the instructions that change a
//! mode bit write them and leave to the block of the new set. `pc` is the
//! 24-bit address K:PC, read only by the interrupt entries: the address
//! the interrupt returns to, which the runtime stores before it runs an
//! entry.

use relift_ir::{Reg, RegDecl, RegFile, Width};

const fn d(name: &'static str, width: Width) -> RegDecl {
    RegDecl { name, width }
}

/// The slots: name and width.
pub static DECLS: [RegDecl; 16] = [
    d("a", Width::W16),
    d("x", Width::W16),
    d("y", Width::W16),
    d("s", Width::W16),
    d("d", Width::W16),
    d("db", Width::W8),
    d("fn", Width::W1),
    d("fv", Width::W1),
    d("fd", Width::W1),
    d("fi", Width::W1),
    d("fz", Width::W1),
    d("fc", Width::W1),
    d("fm", Width::W1),
    d("fx", Width::W1),
    d("fe", Width::W1),
    d("pc", Width::new(24)),
];

/// The accumulator C (A is its low byte, B its high byte).
pub const A: Reg = Reg(0);
/// Index X.
pub const X: Reg = Reg(1);
/// Index Y.
pub const Y: Reg = Reg(2);
/// Stack pointer (in page 1 in emulation mode).
pub const S: Reg = Reg(3);
/// Direct page register.
pub const D: Reg = Reg(4);
/// Data bank register.
pub const DB: Reg = Reg(5);
/// Negative flag, bit 7 of P.
pub const FN: Reg = Reg(6);
/// Overflow flag, bit 6.
pub const FV: Reg = Reg(7);
/// Decimal flag, bit 3.
pub const FD: Reg = Reg(8);
/// Interrupt disable flag, bit 2.
pub const FI: Reg = Reg(9);
/// Zero flag, bit 1.
pub const FZ: Reg = Reg(10);
/// Carry flag, bit 0.
pub const FC: Reg = Reg(11);
/// Accumulator and memory width, bit 5 (1: 8 bits).
pub const FM: Reg = Reg(12);
/// Index width, bit 4 (1: 8 bits).
pub const FX: Reg = Reg(13);
/// Emulation mode.
pub const FE: Reg = Reg(14);
/// The address an interrupt entry returns to.
pub const PC: Reg = Reg(15);

/// The register file.
pub fn regs() -> RegFile {
    RegFile::new("w65c816", &DECLS)
}

/// The flag slots with their bit in P, M and X excepted.
pub const P_BITS: [(Reg, u32); 6] = [(FN, 7), (FV, 6), (FD, 3), (FI, 2), (FZ, 1), (FC, 0)];
