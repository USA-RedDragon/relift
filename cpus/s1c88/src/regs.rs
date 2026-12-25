//! The S1C88 register file the lifter declares to `relift-ir`: one slot per
//! register of `cpus/s1c88/sail/s1c88.sail`, in the order of the model.
//!
//! The flags of SC are one-bit slots. `cc` holds the customize condition
//! flags F0 (bit 0) to F3 (bit 3), which the peripheral circuit drives.
//! `lvl` and `ret` are read only by the exception entries: the interrupt
//! level the entry sets (0 for none) and the logical address it returns to,
//! which the runtime stores before it runs an entry.

use relift_ir::{Reg, RegDecl, RegFile, Width};

const fn d(name: &'static str, width: Width) -> RegDecl {
    RegDecl { name, width }
}

/// The slots: name and width.
pub static DECLS: [RegDecl; 22] = [
    d("ba", Width::W16),
    d("hl", Width::W16),
    d("ix", Width::W16),
    d("iy", Width::W16),
    d("sp", Width::W16),
    d("br", Width::W8),
    d("ep", Width::W8),
    d("xp", Width::W8),
    d("yp", Width::W8),
    d("nb", Width::W8),
    d("cb", Width::W8),
    d("fz", Width::W1),
    d("fc", Width::W1),
    d("fv", Width::W1),
    d("fn", Width::W1),
    d("fd", Width::W1),
    d("fu", Width::W1),
    d("fi0", Width::W1),
    d("fi1", Width::W1),
    d("cc", Width::new(4)),
    d("lvl", Width::new(2)),
    d("ret", Width::W16),
];

/// Data register pair BA (B high, A low).
pub const BA: Reg = Reg(0);
/// Index (data) register HL (H high, L low).
pub const HL: Reg = Reg(1);
/// Index register IX.
pub const IX: Reg = Reg(2);
/// Index register IY.
pub const IY: Reg = Reg(3);
/// Stack pointer (page 0).
pub const SP: Reg = Reg(4);
/// Base register: the high byte of an 8-bit absolute address.
pub const BR: Reg = Reg(5);
/// Expand page register of `[HL]` and the absolute addresses.
pub const EP: Reg = Reg(6);
/// Expand page register of `[IX]`.
pub const XP: Reg = Reg(7);
/// Expand page register of `[IY]`.
pub const YP: Reg = Reg(8);
/// New code bank register: the bank the next taken branch selects.
pub const NB: Reg = Reg(9);
/// Code bank register: the bank at logical 0x8000-0xFFFF.
pub const CB: Reg = Reg(10);
/// Zero flag.
pub const FZ: Reg = Reg(11);
/// Carry flag.
pub const FC: Reg = Reg(12);
/// Overflow flag.
pub const FV: Reg = Reg(13);
/// Negative flag.
pub const FN: Reg = Reg(14);
/// Decimal flag.
pub const FD: Reg = Reg(15);
/// Unpack flag.
pub const FU: Reg = Reg(16);
/// Interrupt flag I0.
pub const FI0: Reg = Reg(17);
/// Interrupt flag I1.
pub const FI1: Reg = Reg(18);
/// Customize condition flags F0 to F3.
pub const CC: Reg = Reg(19);
/// The interrupt level an exception entry sets (slot `lvl`), 0 for none.
pub const LVL: Reg = Reg(20);
/// The logical address an exception entry returns to (slot `ret`).
pub const PC: Reg = Reg(21);

/// The slots of SC's bits, bit 7 first: I1 I0 U D N V C Z.
pub const SC_BITS: [Reg; 8] = [FI1, FI0, FU, FD, FN, FV, FC, FZ];

/// The register file.
pub fn regs() -> RegFile {
    RegFile::new("s1c88", &DECLS)
}
