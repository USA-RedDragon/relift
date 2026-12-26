//! The RISC-V register files: slots 0 to 31 are the general registers `x0`
//! to `x31` of XLEN bits (`x0` reads 0 and is never written). The PC is not
//! a slot: a block's exit gives it.

use relift_ir::{Reg, RegDecl, RegFile, Width};

const fn decl(name: &'static str, width: Width) -> RegDecl {
    RegDecl { name, width }
}

macro_rules! file {
    ($w:expr) => {
        [
            decl("x0", $w),
            decl("x1", $w),
            decl("x2", $w),
            decl("x3", $w),
            decl("x4", $w),
            decl("x5", $w),
            decl("x6", $w),
            decl("x7", $w),
            decl("x8", $w),
            decl("x9", $w),
            decl("x10", $w),
            decl("x11", $w),
            decl("x12", $w),
            decl("x13", $w),
            decl("x14", $w),
            decl("x15", $w),
            decl("x16", $w),
            decl("x17", $w),
            decl("x18", $w),
            decl("x19", $w),
            decl("x20", $w),
            decl("x21", $w),
            decl("x22", $w),
            decl("x23", $w),
            decl("x24", $w),
            decl("x25", $w),
            decl("x26", $w),
            decl("x27", $w),
            decl("x28", $w),
            decl("x29", $w),
            decl("x30", $w),
            decl("x31", $w),
        ]
    };
}

static RV64: [RegDecl; 32] = file!(Width::W64);
static RV32: [RegDecl; 32] = file!(Width::W32);

/// The register file of an XLEN of 64 or 32.
pub fn regs(xlen: u32) -> RegFile {
    match xlen {
        64 => RegFile::new("riscv64", &RV64),
        32 => RegFile::new("riscv32", &RV32),
        _ => panic!("no RISC-V register file of XLEN {xlen}"),
    }
}

/// General register `n` (0 to 31).
pub fn x(n: u8) -> Reg {
    assert!(n < 32, "no general register x{n}");
    Reg(u16::from(n))
}
