//! The A64 register file the lifter declares to `relift-ir`.
//!
//! Slots: `x0` to `x30` (indexes 0 to 30), `sp` (31), the flags `n`, `z`,
//! `c`, `v` as one-bit slots (32 to 35), `v0` to `v31` as 128-bit slots (36 to
//! 67), then `fpcr`, `fpsr`, `tpidr_el0` and `tpidrro_el0`, the `fp_flags`
//! pseudo-register, and the pointer authentication keys (73 to 82), each key
//! as its high and low halves in the order IA, IB, DA, DB, GA, then
//! `PSTATE.DIT` (83) as a one-bit slot.

use relift_ir::{Reg, RegDecl, RegFile, Width};

const fn decl(name: &'static str, width: Width) -> RegDecl {
    RegDecl { name, width }
}

static DECLS: [RegDecl; 84] = [
    decl("x0", Width::W64),
    decl("x1", Width::W64),
    decl("x2", Width::W64),
    decl("x3", Width::W64),
    decl("x4", Width::W64),
    decl("x5", Width::W64),
    decl("x6", Width::W64),
    decl("x7", Width::W64),
    decl("x8", Width::W64),
    decl("x9", Width::W64),
    decl("x10", Width::W64),
    decl("x11", Width::W64),
    decl("x12", Width::W64),
    decl("x13", Width::W64),
    decl("x14", Width::W64),
    decl("x15", Width::W64),
    decl("x16", Width::W64),
    decl("x17", Width::W64),
    decl("x18", Width::W64),
    decl("x19", Width::W64),
    decl("x20", Width::W64),
    decl("x21", Width::W64),
    decl("x22", Width::W64),
    decl("x23", Width::W64),
    decl("x24", Width::W64),
    decl("x25", Width::W64),
    decl("x26", Width::W64),
    decl("x27", Width::W64),
    decl("x28", Width::W64),
    decl("x29", Width::W64),
    decl("x30", Width::W64),
    decl("sp", Width::W64),
    decl("n", Width::W1),
    decl("z", Width::W1),
    decl("c", Width::W1),
    decl("v", Width::W1),
    decl("v0", Width::W128),
    decl("v1", Width::W128),
    decl("v2", Width::W128),
    decl("v3", Width::W128),
    decl("v4", Width::W128),
    decl("v5", Width::W128),
    decl("v6", Width::W128),
    decl("v7", Width::W128),
    decl("v8", Width::W128),
    decl("v9", Width::W128),
    decl("v10", Width::W128),
    decl("v11", Width::W128),
    decl("v12", Width::W128),
    decl("v13", Width::W128),
    decl("v14", Width::W128),
    decl("v15", Width::W128),
    decl("v16", Width::W128),
    decl("v17", Width::W128),
    decl("v18", Width::W128),
    decl("v19", Width::W128),
    decl("v20", Width::W128),
    decl("v21", Width::W128),
    decl("v22", Width::W128),
    decl("v23", Width::W128),
    decl("v24", Width::W128),
    decl("v25", Width::W128),
    decl("v26", Width::W128),
    decl("v27", Width::W128),
    decl("v28", Width::W128),
    decl("v29", Width::W128),
    decl("v30", Width::W128),
    decl("v31", Width::W128),
    decl("fpcr", Width::W32),
    decl("fpsr", Width::W32),
    decl("tpidr_el0", Width::W64),
    decl("tpidrro_el0", Width::W64),
    decl("fp_flags", Width::W1),
    decl("apiakeyhi_el1", Width::W64),
    decl("apiakeylo_el1", Width::W64),
    decl("apibkeyhi_el1", Width::W64),
    decl("apibkeylo_el1", Width::W64),
    decl("apdakeyhi_el1", Width::W64),
    decl("apdakeylo_el1", Width::W64),
    decl("apdbkeyhi_el1", Width::W64),
    decl("apdbkeylo_el1", Width::W64),
    decl("apgakeyhi_el1", Width::W64),
    decl("apgakeylo_el1", Width::W64),
    decl("dit", Width::W1),
];

/// The A64 register file.
pub fn regs() -> RegFile {
    // Built once: `RegFile::new` checks the names pairwise, and every
    // lifted instruction asks for the file.
    static FILE: std::sync::OnceLock<RegFile> = std::sync::OnceLock::new();
    *FILE.get_or_init(|| RegFile::new("arm64", &DECLS))
}

/// General register `x<n>` for `n` in 0 to 30.
pub fn x(n: u32) -> Reg {
    assert!(n < 31, "x{n} is not a general register");
    Reg(n as u16)
}

/// The stack pointer.
pub const SP: Reg = Reg(31);
/// The negative flag.
pub const N: Reg = Reg(32);
/// The zero flag.
pub const Z: Reg = Reg(33);
/// The carry flag.
pub const C: Reg = Reg(34);
/// The overflow flag.
pub const V: Reg = Reg(35);

/// SIMD and floating-point register `v<n>` for `n` in 0 to 31.
pub fn vreg(n: u32) -> Reg {
    assert!(n < 32, "v{n} is not a vector register");
    Reg(36 + n as u16)
}

/// The floating-point control register.
pub const FPCR: Reg = Reg(68);
/// The floating-point status register.
pub const FPSR: Reg = Reg(69);
/// The read-write thread pointer.
pub const TPIDR_EL0: Reg = Reg(70);
/// The read-only thread pointer.
pub const TPIDRRO_EL0: Reg = Reg(71);
/// Not guest state: 1 in a program that produces FPSR flags (the build's
/// FPSR census found a read that can be used), else 0. Read-only; blocks
/// whose flags the host cannot give leave for the slow path while it is 1.
pub const FP_FLAGS: Reg = Reg(72);
/// `PSTATE.DIT`, data independent timing (FEAT_DIT): it changes no result,
/// only what the guest reads back.
pub const DIT: Reg = Reg(83);

/// A pointer authentication key.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum PacKey {
    /// Instruction key A.
    IA,
    /// Instruction key B.
    IB,
    /// Data key A.
    DA,
    /// Data key B.
    DB,
    /// The generic key.
    GA,
}

/// The keys differential checks run with, in slot order (each key's high
/// then low half): splitmix64 from the seed `0x5041_432d_4b45_5953`.
pub const CHECK_PAC_KEYS: [u64; 10] = [
    0x2eb2_b0d2_211b_2edf,
    0x4c78_4dc6_d2cf_feba,
    0x38ea_6ed4_fec1_3473,
    0xaec0_a835_17b1_49ad,
    0xfd9c_03e5_0d7d_bd1b,
    0xbf4f_9867_2ac7_2be8,
    0x5403_f122_8efd_5e06,
    0x0ed7_a156_a4b6_fb36,
    0x0b90_a9ee_150d_85bf,
    0x0874_0121_ed50_65d6,
];

impl PacKey {
    /// Every key, in slot order.
    pub const ALL: [PacKey; 5] = [PacKey::IA, PacKey::IB, PacKey::DA, PacKey::DB, PacKey::GA];

    /// The key of the system register named `AP<key>Key{Hi,Lo}_EL1`, and
    /// whether it is the high half.
    pub fn of_register(name: &str) -> Option<(PacKey, bool)> {
        let rest = name.strip_prefix("AP")?.strip_suffix("_EL1")?;
        let (k, hi) = match rest.strip_suffix("KeyHi") {
            Some(k) => (k, true),
            None => (rest.strip_suffix("KeyLo")?, false),
        };
        let key = PacKey::ALL.into_iter().find(|p| format!("{p:?}") == k)?;
        Some((key, hi))
    }

    /// The slot holding the high (`hi`) or low half of the key. Read-only
    /// for the guest: the HLE kernel chooses the keys.
    pub fn reg(self, hi: bool) -> Reg {
        Reg(73 + 2 * self as u16 + u16::from(!hi))
    }
}
