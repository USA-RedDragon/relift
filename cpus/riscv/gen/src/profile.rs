//! The RISC-V profiles the generator writes: each is a base width (XLEN),
//! the extensions the hart has, the privilege its code runs at and the
//! overlay that fixes the model's configuration values for it.

/// A profile.
pub struct Profile {
    /// The name in `census.tsv` and the overlay's `$relift profile` line.
    pub name: &'static str,
    /// The module of its templates: `cpus/riscv/src/lift/generated/<module>`.
    pub module: &'static str,
    /// Its bit in a decode row's profile set.
    pub bit: u8,
    /// XLEN.
    pub xlen: u32,
    /// The model's `extension` members the hart has (`hartSupports` and
    /// `currentlyEnabled` are true for these and false for every other).
    pub exts: &'static [&'static str],
    /// The `Privilege` member the code runs at.
    pub privilege: &'static str,
}

/// RV64I with M, Zicsr, Zifencei and the counters, on a hart with user
/// mode, supervisor mode and Sv39 paging, as Linux runs programs.
const USER_IM64: &[&str] = &[
    "Ext_M",
    "Ext_Zmmul",
    "Ext_Zicsr",
    "Ext_Zifencei",
    "Ext_Zicntr",
    "Ext_U",
    "Ext_S",
    "Ext_Sv39",
];

/// The same for RV32 with Sv32 paging.
const USER_IM32: &[&str] = &[
    "Ext_M",
    "Ext_Zmmul",
    "Ext_Zicsr",
    "Ext_Zifencei",
    "Ext_Zicntr",
    "Ext_U",
    "Ext_S",
    "Ext_Sv32",
];

/// RV64I with M, Zicsr and Zifencei, user mode.
pub const RV64I_M: Profile = Profile {
    name: "rv64i_m",
    module: "rv64",
    bit: 1,
    xlen: 64,
    exts: USER_IM64,
    privilege: "User",
};

/// RV32I with M, Zicsr and Zifencei, user mode.
pub const RV32I_M: Profile = Profile {
    name: "rv32i_m",
    module: "rv32",
    bit: 2,
    xlen: 32,
    exts: USER_IM32,
    privilege: "User",
};

/// Every profile, in table order.
pub const PROFILES: &[&Profile] = &[&RV64I_M, &RV32I_M];

/// The template class of each instruction constructor the profiles take,
/// with the source of its clauses. A constructor not listed is outside
/// every profile: its decode rows are not written. A, F, D and C add their
/// own classes (`amo`, `fp`, and a 16-bit decode group for `encdec_compressed`).
pub const CLASSES: &[(&str, &str)] = &[
    ("UTYPE", "int"),
    ("ITYPE", "int"),
    ("SHIFTIOP", "int"),
    ("RTYPE", "int"),
    ("ADDIW", "int"),
    ("RTYPEW", "int"),
    ("SHIFTIWOP", "int"),
    ("MUL", "mul"),
    ("DIV", "mul"),
    ("REM", "mul"),
    ("MULW", "mul"),
    ("DIVW", "mul"),
    ("REMW", "mul"),
    ("LOAD", "ldst"),
    ("STORE", "ldst"),
    ("JAL", "branch"),
    ("JALR", "branch"),
    ("BTYPE", "branch"),
    ("FENCE", "system"),
    ("FENCE_TSO", "system"),
    ("FENCEI", "system"),
    ("ECALL", "system"),
    ("EBREAK", "system"),
    ("CSRReg", "csr"),
    ("CSRImm", "csr"),
    ("MRET", "privileged"),
    ("SRET", "privileged"),
    ("WFI", "privileged"),
    ("SFENCE_VMA", "privileged"),
];
