//! The Allegrex register file, with the model's register names: slots 0 to
//! 31 are the general registers `r0` to `r31` (`r0` reads 0 and is never
//! written), then `HI` and `LO`, the COP0 registers the overlay keeps and
//! the LL/SC link (`CP0LLBit`, `CP0LLAddr`). The model's registers are 64
//! bits; `St` sign-extends a read of a general register, HI or LO and keeps
//! the low word of a write. The PC is not a slot: a block's exit gives it.

use relift_ir::{Reg, RegDecl, RegFile, Width};

const fn decl(name: &'static str, width: Width) -> RegDecl {
    RegDecl { name, width }
}

static DECLS: [RegDecl; 40] = [
    decl("r0", Width::W32),
    decl("r1", Width::W32),
    decl("r2", Width::W32),
    decl("r3", Width::W32),
    decl("r4", Width::W32),
    decl("r5", Width::W32),
    decl("r6", Width::W32),
    decl("r7", Width::W32),
    decl("r8", Width::W32),
    decl("r9", Width::W32),
    decl("r10", Width::W32),
    decl("r11", Width::W32),
    decl("r12", Width::W32),
    decl("r13", Width::W32),
    decl("r14", Width::W32),
    decl("r15", Width::W32),
    decl("r16", Width::W32),
    decl("r17", Width::W32),
    decl("r18", Width::W32),
    decl("r19", Width::W32),
    decl("r20", Width::W32),
    decl("r21", Width::W32),
    decl("r22", Width::W32),
    decl("r23", Width::W32),
    decl("r24", Width::W32),
    decl("r25", Width::W32),
    decl("r26", Width::W32),
    decl("r27", Width::W32),
    decl("r28", Width::W32),
    decl("r29", Width::W32),
    decl("r30", Width::W32),
    decl("r31", Width::W32),
    decl("HI", Width::W32),
    decl("LO", Width::W32),
    decl("CP0BadVAddr", Width::W32),
    decl("CP0Status", Width::W32),
    decl("CP0Cause", Width::W32),
    decl("CP0EPC", Width::W32),
    decl("CP0LLBit", Width::W1),
    decl("CP0LLAddr", Width::W64),
];

/// The register file.
pub fn regs() -> RegFile {
    RegFile::new("allegrex", &DECLS)
}

/// General register `n` (0 to 31).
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

/// `HI`.
pub const HI: Reg = Reg(32);
/// `LO`.
pub const LO: Reg = Reg(33);
/// `CP0BadVAddr` (8).
pub const BAD_VADDR: Reg = Reg(34);
/// `CP0Status` (12).
pub const STATUS: Reg = Reg(35);
/// `CP0Cause` (13).
pub const CAUSE: Reg = Reg(36);
/// `CP0EPC` (14).
pub const EPC: Reg = Reg(37);
/// The LL/SC link bit.
pub const LL_BIT: Reg = Reg(38);
/// The physical address of the last LL.
pub const LL_ADDR: Reg = Reg(39);
