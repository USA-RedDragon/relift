//! The R5900 (Emotion Engine core) register file, with the model's
//! register names: slots 0 to 31 are the general registers `r0` to `r31`,
//! 128 bits each (`r0` reads 0 and is never written). Then the two
//! multiply/divide pipelines' `HI` and `LO` (pipeline 0, the model's
//! registers) and `HI1` and `LO1` (pipeline 1, the upper halves the MMI
//! sees as 128-bit HI and LO), 64 bits each, the shift amount register
//! `SA`, and the COP0 registers the templates name. Every slot has the
//! width of its model register; a 64-bit instruction reads the low half of
//! a general register and keeps the upper half when it writes. The PC is
//! not a slot: a block's exit gives it.

use relift_ir::{Reg, RegDecl, RegFile, Width};

const fn decl(name: &'static str, width: Width) -> RegDecl {
    RegDecl { name, width }
}

static DECLS: [RegDecl; 42] = [
    decl("r0", Width::W128),
    decl("r1", Width::W128),
    decl("r2", Width::W128),
    decl("r3", Width::W128),
    decl("r4", Width::W128),
    decl("r5", Width::W128),
    decl("r6", Width::W128),
    decl("r7", Width::W128),
    decl("r8", Width::W128),
    decl("r9", Width::W128),
    decl("r10", Width::W128),
    decl("r11", Width::W128),
    decl("r12", Width::W128),
    decl("r13", Width::W128),
    decl("r14", Width::W128),
    decl("r15", Width::W128),
    decl("r16", Width::W128),
    decl("r17", Width::W128),
    decl("r18", Width::W128),
    decl("r19", Width::W128),
    decl("r20", Width::W128),
    decl("r21", Width::W128),
    decl("r22", Width::W128),
    decl("r23", Width::W128),
    decl("r24", Width::W128),
    decl("r25", Width::W128),
    decl("r26", Width::W128),
    decl("r27", Width::W128),
    decl("r28", Width::W128),
    decl("r29", Width::W128),
    decl("r30", Width::W128),
    decl("r31", Width::W128),
    decl("HI", Width::W64),
    decl("LO", Width::W64),
    decl("HI1", Width::W64),
    decl("LO1", Width::W64),
    decl("SA", Width::W32),
    // coverage: ps2/modes cop0.12
    decl("CP0Status", Width::W32),
    // coverage: ps2/modes cop0.13
    decl("CP0Cause", Width::W32),
    // coverage: ps2/modes cop0.14
    decl("CP0EPC", Width::W64),
    // coverage: ps2/modes cop0.8
    decl("CP0BadVAddr", Width::W64),
    // coverage: ps2/modes cop0.30
    decl("CP0ErrorEPC", Width::W64),
];

/// The register file.
pub fn regs() -> RegFile {
    RegFile::new("r5900", &DECLS)
}

/// General register `n` (0 to 31), 128 bits.
pub fn gpr(n: u8) -> Reg {
    assert!(n < 32, "no general register {n}");
    Reg(u16::from(n))
}

/// The slot of the model register `name`, if the file has one.
pub fn slot(name: &str) -> Option<Reg> {
    DECLS
        .iter()
        .position(|d| d.name == name)
        .map(|i| Reg(i as u16))
}

/// `HI` (pipeline 0; bits 63..0 of the MMI's 128-bit HI).
pub const HI: Reg = Reg(32);
/// `LO` (pipeline 0; bits 63..0 of the MMI's 128-bit LO).
pub const LO: Reg = Reg(33);
/// `HI1` (pipeline 1; bits 127..64 of the MMI's 128-bit HI).
pub const HI1: Reg = Reg(34);
/// `LO1` (pipeline 1; bits 127..64 of the MMI's 128-bit LO).
pub const LO1: Reg = Reg(35);
/// `SA`, the shift amount QFSRV uses.
pub const SA: Reg = Reg(36);
/// `CP0Status` (12).
pub const STATUS: Reg = Reg(37);
