//! The R5900 (Emotion Engine core) register file, with the model's
//! register names: slots 0 to 31 are the general registers `r0` to `r31`,
//! 128 bits each (`r0` reads 0 and is never written). Then the two
//! multiply/divide pipelines' `HI` and `LO` (pipeline 0, the model's
//! registers) and `HI1` and `LO1` (pipeline 1, the upper halves the MMI
//! sees as 128-bit HI and LO), 64 bits each, the shift amount register
//! `SA`, the COP0 registers the templates name, then the FPU's 32-bit
//! registers `f0` to `f31`, its accumulator `FACC` and its control and
//! status register `FCR31`, then VU0's (COP2) vector registers `vf0` to
//! `vf31` (128 bits), integer registers `vi0` to `vi15` (16 bits), `VU_ACC`
//! and the control registers the model keeps (`VU_STATUS` to `VU_CMSAR1`). Every slot has the
//! width of its model register; a 64-bit instruction reads the low half of
//! a general register and keeps the upper half when it writes. The PC is
//! not a slot: a block's exit gives it.

use relift_ir::{Reg, RegDecl, RegFile, Width};

const fn decl(name: &'static str, width: Width) -> RegDecl {
    RegDecl { name, width }
}

static DECLS: [RegDecl; 134] = [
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
    decl("f0", Width::W32),
    decl("f1", Width::W32),
    decl("f2", Width::W32),
    decl("f3", Width::W32),
    decl("f4", Width::W32),
    decl("f5", Width::W32),
    decl("f6", Width::W32),
    decl("f7", Width::W32),
    decl("f8", Width::W32),
    decl("f9", Width::W32),
    decl("f10", Width::W32),
    decl("f11", Width::W32),
    decl("f12", Width::W32),
    decl("f13", Width::W32),
    decl("f14", Width::W32),
    decl("f15", Width::W32),
    decl("f16", Width::W32),
    decl("f17", Width::W32),
    decl("f18", Width::W32),
    decl("f19", Width::W32),
    decl("f20", Width::W32),
    decl("f21", Width::W32),
    decl("f22", Width::W32),
    decl("f23", Width::W32),
    decl("f24", Width::W32),
    decl("f25", Width::W32),
    decl("f26", Width::W32),
    decl("f27", Width::W32),
    decl("f28", Width::W32),
    decl("f29", Width::W32),
    decl("f30", Width::W32),
    decl("f31", Width::W32),
    decl("FACC", Width::W32),
    decl("FCR31", Width::W32),
    decl("vf0", Width::W128),
    decl("vf1", Width::W128),
    decl("vf2", Width::W128),
    decl("vf3", Width::W128),
    decl("vf4", Width::W128),
    decl("vf5", Width::W128),
    decl("vf6", Width::W128),
    decl("vf7", Width::W128),
    decl("vf8", Width::W128),
    decl("vf9", Width::W128),
    decl("vf10", Width::W128),
    decl("vf11", Width::W128),
    decl("vf12", Width::W128),
    decl("vf13", Width::W128),
    decl("vf14", Width::W128),
    decl("vf15", Width::W128),
    decl("vf16", Width::W128),
    decl("vf17", Width::W128),
    decl("vf18", Width::W128),
    decl("vf19", Width::W128),
    decl("vf20", Width::W128),
    decl("vf21", Width::W128),
    decl("vf22", Width::W128),
    decl("vf23", Width::W128),
    decl("vf24", Width::W128),
    decl("vf25", Width::W128),
    decl("vf26", Width::W128),
    decl("vf27", Width::W128),
    decl("vf28", Width::W128),
    decl("vf29", Width::W128),
    decl("vf30", Width::W128),
    decl("vf31", Width::W128),
    decl("vi0", Width::W16),
    decl("vi1", Width::W16),
    decl("vi2", Width::W16),
    decl("vi3", Width::W16),
    decl("vi4", Width::W16),
    decl("vi5", Width::W16),
    decl("vi6", Width::W16),
    decl("vi7", Width::W16),
    decl("vi8", Width::W16),
    decl("vi9", Width::W16),
    decl("vi10", Width::W16),
    decl("vi11", Width::W16),
    decl("vi12", Width::W16),
    decl("vi13", Width::W16),
    decl("vi14", Width::W16),
    decl("vi15", Width::W16),
    decl("VU_ACC", Width::W128),
    decl("VU_STATUS", Width::W32),
    decl("VU_MAC", Width::W32),
    decl("VU_CLIP", Width::W32),
    decl("VU_R", Width::W32),
    decl("VU_I", Width::W32),
    decl("VU_Q", Width::W32),
    decl("VU_VI24", Width::W32),
    decl("VU_CMSAR0", Width::W32),
    decl("VU_CMSAR1", Width::W32),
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
/// FPU register `n` (0 to 31), 32 bits.
pub fn fpr(n: u8) -> Reg {
    assert!(n < 32, "no FPU register {n}");
    Reg(42 + u16::from(n))
}

/// `FACC`, the FPU accumulator.
pub const FACC: Reg = Reg(74);
/// `FCR31`, the FPU control and status register.
pub const FCR31: Reg = Reg(75);
/// VU0 vector register `n` (0 to 31), 128 bits.
pub fn vf(n: u8) -> Reg {
    assert!(n < 32, "no VF register {n}");
    Reg(76 + u16::from(n))
}

/// VU0 integer register `n` (0 to 15), 16 bits.
pub fn vi(n: u8) -> Reg {
    assert!(n < 16, "no VI register {n}");
    Reg(108 + u16::from(n))
}
