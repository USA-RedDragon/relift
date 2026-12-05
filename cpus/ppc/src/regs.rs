//! The PowerPC register file: the 32 general registers `r0` to `r31` (64
//! bits; a 32-bit profile keeps the high words zero), the 32 condition
//! register bits `cr0` to `cr31` (ISA bit `32 + i` of CR is `cr<i>`, so
//! field n is `cr<4n>` to `cr<4n+3>`: LT, GT, EQ, SO), LR, CTR, and the XER
//! fields SO, OV, CA and the byte count. The PC is not a slot: a block's
//! exit gives it.

use relift_ir::{Reg, RegDecl, RegFile, Width};

const fn decl(name: &'static str, width: Width) -> RegDecl {
    RegDecl { name, width }
}

/// The slot declarations, in slot order.
pub static DECLS: [RegDecl; 70] = [
    decl("r0", Width::W64),
    decl("r1", Width::W64),
    decl("r2", Width::W64),
    decl("r3", Width::W64),
    decl("r4", Width::W64),
    decl("r5", Width::W64),
    decl("r6", Width::W64),
    decl("r7", Width::W64),
    decl("r8", Width::W64),
    decl("r9", Width::W64),
    decl("r10", Width::W64),
    decl("r11", Width::W64),
    decl("r12", Width::W64),
    decl("r13", Width::W64),
    decl("r14", Width::W64),
    decl("r15", Width::W64),
    decl("r16", Width::W64),
    decl("r17", Width::W64),
    decl("r18", Width::W64),
    decl("r19", Width::W64),
    decl("r20", Width::W64),
    decl("r21", Width::W64),
    decl("r22", Width::W64),
    decl("r23", Width::W64),
    decl("r24", Width::W64),
    decl("r25", Width::W64),
    decl("r26", Width::W64),
    decl("r27", Width::W64),
    decl("r28", Width::W64),
    decl("r29", Width::W64),
    decl("r30", Width::W64),
    decl("r31", Width::W64),
    decl("cr0", Width::W1),
    decl("cr1", Width::W1),
    decl("cr2", Width::W1),
    decl("cr3", Width::W1),
    decl("cr4", Width::W1),
    decl("cr5", Width::W1),
    decl("cr6", Width::W1),
    decl("cr7", Width::W1),
    decl("cr8", Width::W1),
    decl("cr9", Width::W1),
    decl("cr10", Width::W1),
    decl("cr11", Width::W1),
    decl("cr12", Width::W1),
    decl("cr13", Width::W1),
    decl("cr14", Width::W1),
    decl("cr15", Width::W1),
    decl("cr16", Width::W1),
    decl("cr17", Width::W1),
    decl("cr18", Width::W1),
    decl("cr19", Width::W1),
    decl("cr20", Width::W1),
    decl("cr21", Width::W1),
    decl("cr22", Width::W1),
    decl("cr23", Width::W1),
    decl("cr24", Width::W1),
    decl("cr25", Width::W1),
    decl("cr26", Width::W1),
    decl("cr27", Width::W1),
    decl("cr28", Width::W1),
    decl("cr29", Width::W1),
    decl("cr30", Width::W1),
    decl("cr31", Width::W1),
    decl("lr", Width::W64),
    decl("ctr", Width::W64),
    decl("so", Width::W1),
    decl("ov", Width::W1),
    decl("ca", Width::W1),
    decl("xerbc", Width::new(7)),
];

/// The register file.
pub fn regs() -> RegFile {
    RegFile::new("ppc", &DECLS)
}

/// General register `n` (0 to 31).
pub fn gpr(n: u8) -> Reg {
    assert!(n < 32, "r{n} is not a general register");
    Reg(u16::from(n))
}

/// Condition register bit `i` (0 to 31): ISA bit `32 + i`.
pub fn cr(i: u8) -> Reg {
    assert!(i < 32, "cr{i} is not a condition register bit");
    Reg(32 + u16::from(i))
}

/// The link register.
pub const LR: Reg = Reg(64);
/// The count register.
pub const CTR: Reg = Reg(65);
/// XER summary overflow.
pub const SO: Reg = Reg(66);
/// XER overflow.
pub const OV: Reg = Reg(67);
/// XER carry.
pub const CA: Reg = Reg(68);
/// XER byte count (bits 57 to 63 in IBM order).
pub const XERBC: Reg = Reg(69);
