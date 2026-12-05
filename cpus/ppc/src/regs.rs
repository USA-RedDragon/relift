//! The PowerPC register file: the 32 general registers `r0` to `r31` (64
//! bits; a 32-bit profile keeps the high words zero), the 32 condition
//! register bits `cr0` to `cr31` (ISA bit `32 + i` of CR is `cr<i>`, so
//! field n is `cr<4n>` to `cr<4n+3>`: LT, GT, EQ, SO), LR, CTR, and the XER
//! fields SO, OV, CA and the byte count, the 32 floating-point registers
//! `f0` to `f31` and FPSCR, and the 750's paired-single second halves `p0`
//! to `p31` (ps1 of `f0` to `f31`), its graphics quantization registers
//! GQR0 to GQR7 and HID2. The PC is not a slot: a block's exit gives it.

use relift_ir::{Reg, RegDecl, RegFile, Width};

const fn decl(name: &'static str, width: Width) -> RegDecl {
    RegDecl { name, width }
}

/// The slot declarations, in slot order.
pub static DECLS: [RegDecl; 144] = [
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
    decl("f0", Width::W64),
    decl("f1", Width::W64),
    decl("f2", Width::W64),
    decl("f3", Width::W64),
    decl("f4", Width::W64),
    decl("f5", Width::W64),
    decl("f6", Width::W64),
    decl("f7", Width::W64),
    decl("f8", Width::W64),
    decl("f9", Width::W64),
    decl("f10", Width::W64),
    decl("f11", Width::W64),
    decl("f12", Width::W64),
    decl("f13", Width::W64),
    decl("f14", Width::W64),
    decl("f15", Width::W64),
    decl("f16", Width::W64),
    decl("f17", Width::W64),
    decl("f18", Width::W64),
    decl("f19", Width::W64),
    decl("f20", Width::W64),
    decl("f21", Width::W64),
    decl("f22", Width::W64),
    decl("f23", Width::W64),
    decl("f24", Width::W64),
    decl("f25", Width::W64),
    decl("f26", Width::W64),
    decl("f27", Width::W64),
    decl("f28", Width::W64),
    decl("f29", Width::W64),
    decl("f30", Width::W64),
    decl("f31", Width::W64),
    decl("fpscr", Width::W32),
    decl("p0", Width::W64),
    decl("p1", Width::W64),
    decl("p2", Width::W64),
    decl("p3", Width::W64),
    decl("p4", Width::W64),
    decl("p5", Width::W64),
    decl("p6", Width::W64),
    decl("p7", Width::W64),
    decl("p8", Width::W64),
    decl("p9", Width::W64),
    decl("p10", Width::W64),
    decl("p11", Width::W64),
    decl("p12", Width::W64),
    decl("p13", Width::W64),
    decl("p14", Width::W64),
    decl("p15", Width::W64),
    decl("p16", Width::W64),
    decl("p17", Width::W64),
    decl("p18", Width::W64),
    decl("p19", Width::W64),
    decl("p20", Width::W64),
    decl("p21", Width::W64),
    decl("p22", Width::W64),
    decl("p23", Width::W64),
    decl("p24", Width::W64),
    decl("p25", Width::W64),
    decl("p26", Width::W64),
    decl("p27", Width::W64),
    decl("p28", Width::W64),
    decl("p29", Width::W64),
    decl("p30", Width::W64),
    decl("p31", Width::W64),
    decl("gqr0", Width::W32),
    decl("gqr1", Width::W32),
    decl("gqr2", Width::W32),
    decl("gqr3", Width::W32),
    decl("gqr4", Width::W32),
    decl("gqr5", Width::W32),
    decl("gqr6", Width::W32),
    decl("gqr7", Width::W32),
    decl("hid2", Width::W32),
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

/// Floating-point register `n` (0 to 31).
pub fn fpr(n: u8) -> Reg {
    assert!(n < 32, "f{n} is not a floating-point register");
    Reg(70 + u16::from(n))
}

/// The floating-point status and control register.
pub const FPSCR: Reg = Reg(102);

/// The second half (ps1) of floating-point register `n` on the 750.
pub fn ps1(n: u8) -> Reg {
    assert!(n < 32, "p{n} is not a paired-single register");
    Reg(103 + u16::from(n))
}

/// Graphics quantization register `n` (0 to 7) of the 750.
pub fn gqr(n: u8) -> Reg {
    assert!(n < 8, "gqr{n} is not a quantization register");
    Reg(135 + u16::from(n))
}

/// The 750's hardware implementation register 2.
pub const HID2: Reg = Reg(143);
