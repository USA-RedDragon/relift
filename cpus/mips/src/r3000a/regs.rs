//! The R3000A register file, with the model's register names: slots 0 to
//! 31 are the general registers `r0` to `r31` (`r0` reads 0 and is never
//! written), then `HI` and `LO`, the COP0 registers the overlay keeps, the
//! load in flight (`LoadReg`, `LoadVal`), the breakpoint registers and the GTE's 32 data (`GD0..`)
//! and 32 control (`GC0..`) registers, all 32 bits. The model's registers are 64
//! bits; `St` sign-extends a read and keeps the low word of a write. The
//! PC is not a slot: a block's exit gives it.

use relift_ir::{Reg, RegDecl, RegFile, Width};

const fn decl(name: &'static str, width: Width) -> RegDecl {
    RegDecl { name, width }
}

static DECLS: [RegDecl; 110] = [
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
    decl("LoadReg", Width::W32),
    decl("LoadVal", Width::W32),
    decl("BPC", Width::W32),
    decl("BDA", Width::W32),
    decl("JUMPDEST", Width::W32),
    decl("DCIC", Width::W32),
    decl("BDAM", Width::W32),
    decl("BPCM", Width::W32),
    decl("GD0", Width::W32),
    decl("GD1", Width::W32),
    decl("GD2", Width::W32),
    decl("GD3", Width::W32),
    decl("GD4", Width::W32),
    decl("GD5", Width::W32),
    decl("GD6", Width::W32),
    decl("GD7", Width::W32),
    decl("GD8", Width::W32),
    decl("GD9", Width::W32),
    decl("GD10", Width::W32),
    decl("GD11", Width::W32),
    decl("GD12", Width::W32),
    decl("GD13", Width::W32),
    decl("GD14", Width::W32),
    decl("GD15", Width::W32),
    decl("GD16", Width::W32),
    decl("GD17", Width::W32),
    decl("GD18", Width::W32),
    decl("GD19", Width::W32),
    decl("GD20", Width::W32),
    decl("GD21", Width::W32),
    decl("GD22", Width::W32),
    decl("GD23", Width::W32),
    decl("GD24", Width::W32),
    decl("GD25", Width::W32),
    decl("GD26", Width::W32),
    decl("GD27", Width::W32),
    decl("GD28", Width::W32),
    decl("GD29", Width::W32),
    decl("GD30", Width::W32),
    decl("GD31", Width::W32),
    decl("GC0", Width::W32),
    decl("GC1", Width::W32),
    decl("GC2", Width::W32),
    decl("GC3", Width::W32),
    decl("GC4", Width::W32),
    decl("GC5", Width::W32),
    decl("GC6", Width::W32),
    decl("GC7", Width::W32),
    decl("GC8", Width::W32),
    decl("GC9", Width::W32),
    decl("GC10", Width::W32),
    decl("GC11", Width::W32),
    decl("GC12", Width::W32),
    decl("GC13", Width::W32),
    decl("GC14", Width::W32),
    decl("GC15", Width::W32),
    decl("GC16", Width::W32),
    decl("GC17", Width::W32),
    decl("GC18", Width::W32),
    decl("GC19", Width::W32),
    decl("GC20", Width::W32),
    decl("GC21", Width::W32),
    decl("GC22", Width::W32),
    decl("GC23", Width::W32),
    decl("GC24", Width::W32),
    decl("GC25", Width::W32),
    decl("GC26", Width::W32),
    decl("GC27", Width::W32),
    decl("GC28", Width::W32),
    decl("GC29", Width::W32),
    decl("GC30", Width::W32),
    decl("GC31", Width::W32),
];

/// The register file.
pub fn regs() -> RegFile {
    RegFile::new("r3000a", &DECLS)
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
/// `CP0Status` (SR, 12).
pub const STATUS: Reg = Reg(35);
/// `CP0Cause` (13).
pub const CAUSE: Reg = Reg(36);
/// `CP0EPC` (14).
pub const EPC: Reg = Reg(37);
/// The register a load in flight writes, 0 for none.
pub const LOAD_REG: Reg = Reg(38);
/// The value a load in flight writes.
pub const LOAD_VAL: Reg = Reg(39);
const GD0: u16 = 46;
const GC0: u16 = 78;

/// GTE data register `n` (0 to 31).
pub fn gte_data(n: u8) -> Reg {
    assert!(n < 32, "no GTE data register {n}");
    Reg(GD0 + u16::from(n))
}

/// GTE control register `n` (0 to 31).
pub fn gte_ctrl(n: u8) -> Reg {
    assert!(n < 32, "no GTE control register {n}");
    Reg(GC0 + u16::from(n))
}
