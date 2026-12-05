//! What the macOS layer tells a program about its CPU: the commpage
//! capability bits and the `hw.optional.*` sysctls, both from one profile
//! ([`MACOS_CPU`]), so they cannot disagree and never advertise a feature
//! relift does not lift. [`c_source`] writes
//! `runtime/guests/macos/cpu_profile.c`, which the runtime answers from; a
//! test keeps the committed file equal to it.
//!
//! Names, sysctl numbers and bit positions are xnu's
//! (`osfmk/arm/cpu_capabilities.h`, `cpu_capabilities_public.h`,
//! `arm_features.inc`, `bsd/kern/kern_mib.c`); whether a feature is present
//! is the profile's alone.

use std::fmt::Write as _;

use relift_cpu_arm64::decode::{Feature, Features};

/// The CPU relift models for macOS programs.
pub const MACOS_CPU: Features = Features::APPLE_M2;

/// The size of `hw.optional.arm.caps` on macOS 26.4.1 (25E253), read on the
/// Mac: the ABI of the bitmap a program receives.
pub const CAPS_BYTES: usize = 12;

/// How a sysctl or commpage feature is decided.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Source {
    /// Present when the profile has every one of these features.
    Feat(&'static [&'static str]),
    /// Never present: a feature relift does not model, or one with no
    /// relift feature behind it.
    Never,
    /// Always present (AArch64 itself, floating point, and machine
    /// properties that change no instruction's meaning).
    Always,
}

/// One `hw.optional` feature: its xnu name, how it is decided, its
/// `CAP_BIT_*` index in `hw.optional.arm.caps` and its commpage bit (0 for
/// none).
#[derive(Clone, Copy, Debug)]
pub struct Flag {
    /// The sysctl name.
    pub sysctl: &'static str,
    /// How it is decided.
    pub source: Source,
    /// Its bit in `hw.optional.arm.caps`, if it has one.
    pub cap_bit: Option<u32>,
    /// Its commpage capability bit, 0 for none.
    pub commpage: u64,
}

const fn f(sysctl: &'static str, source: Source, cap_bit: Option<u32>, commpage: u64) -> Flag {
    Flag {
        sysctl,
        source,
        cap_bit,
        commpage,
    }
}

use Source::{Always, Feat, Never};

/// Every `hw.optional` sysctl macOS 26 has on arm64 (`sysctl -N hw.optional`
/// on the Mac, without the x86 names, which arm64 refuses), in xnu's order,
/// and the commpage-only bits after them: FMA and the ARMv8 Crypto
/// extension (AES, PMULL, SHA1 and SHA256 together). Watchpoints and
/// breakpoints are absent: relift implements no debug registers.
pub const FLAGS: &[Flag] = &[
    f(
        "hw.optional.arm.FEAT_CRC32",
        Feat(&["CRC32"]),
        Some(51),
        0x0400_0000,
    ),
    f(
        "hw.optional.arm.FEAT_FlagM",
        Feat(&["FlagM"]),
        Some(0),
        0x0100_0000_0000,
    ),
    f(
        "hw.optional.arm.FEAT_FlagM2",
        Feat(&["FlagM2"]),
        Some(1),
        0x0200_0000_0000,
    ),
    f("hw.optional.arm.FEAT_FHM", Feat(&["FHM"]), Some(2), 0x4000),
    f(
        "hw.optional.arm.FEAT_DotProd",
        Feat(&["DotProd"]),
        Some(3),
        0x0400_0000_0000,
    ),
    f(
        "hw.optional.arm.FEAT_SHA3",
        Feat(&["SHA3"]),
        Some(4),
        0x1_0000_0000,
    ),
    f(
        "hw.optional.arm.FEAT_RDM",
        Feat(&["RDM"]),
        Some(5),
        0x0800_0000_0000,
    ),
    f(
        "hw.optional.arm.FEAT_LSE",
        Feat(&["LSE"]),
        Some(6),
        0x0200_0000,
    ),
    f("hw.optional.arm.FEAT_SHA256", Feat(&["SHA256"]), Some(7), 0),
    f(
        "hw.optional.arm.FEAT_SHA512",
        Feat(&["SHA512"]),
        Some(8),
        0x8000_0000,
    ),
    f("hw.optional.arm.FEAT_SHA1", Feat(&["SHA1"]), Some(9), 0),
    f("hw.optional.arm.FEAT_AES", Feat(&["AES"]), Some(10), 0),
    f("hw.optional.arm.FEAT_PMULL", Feat(&["PMULL"]), Some(11), 0),
    f(
        "hw.optional.arm.FEAT_SPECRES",
        Never,
        Some(12),
        0x1000_0000_0000,
    ),
    f("hw.optional.arm.FEAT_SPECRES2", Never, Some(66), 0),
    f(
        "hw.optional.arm.FEAT_SB",
        Feat(&["SB"]),
        Some(13),
        0x2000_0000_0000,
    ),
    f(
        "hw.optional.arm.FEAT_FRINTTS",
        Feat(&["FRINTTS"]),
        Some(14),
        0x4000_0000_0000,
    ),
    f(
        "hw.optional.arm.FEAT_PACIMP",
        Feat(&["PACIMP"]),
        Some(58),
        0x8000_0000_0000,
    ),
    f(
        "hw.optional.arm.FEAT_LRCPC",
        Feat(&["LRCPC"]),
        Some(15),
        0x1_0000_0000_0000,
    ),
    f(
        "hw.optional.arm.FEAT_LRCPC2",
        Feat(&["LRCPC2"]),
        Some(16),
        0x2_0000_0000_0000,
    ),
    f(
        "hw.optional.arm.FEAT_FCMA",
        Feat(&["FCMA"]),
        Some(17),
        0x2_0000_0000,
    ),
    f(
        "hw.optional.arm.FEAT_JSCVT",
        Feat(&["JSCVT"]),
        Some(18),
        0x4_0000_0000_0000,
    ),
    f(
        "hw.optional.arm.FEAT_PAuth",
        Feat(&["PAuth"]),
        Some(19),
        0x8_0000_0000_0000,
    ),
    f(
        "hw.optional.arm.FEAT_PAuth2",
        Feat(&["PAuth2"]),
        Some(20),
        0,
    ),
    f("hw.optional.arm.FEAT_FPAC", Feat(&["FPAC"]), Some(21), 0),
    f(
        "hw.optional.arm.FEAT_FPACCOMBINE",
        Feat(&["FPACCOMBINE"]),
        Some(68),
        0,
    ),
    f(
        "hw.optional.arm.FEAT_DPB",
        Feat(&["DPB"]),
        Some(22),
        0x10_0000_0000_0000,
    ),
    f(
        "hw.optional.arm.FEAT_DPB2",
        Feat(&["DPB2"]),
        Some(23),
        0x20_0000_0000_0000,
    ),
    f("hw.optional.arm.FEAT_BF16", Feat(&["BF16"]), Some(24), 0),
    f("hw.optional.arm.FEAT_EBF16", Never, Some(65), 0),
    f("hw.optional.arm.FEAT_I8MM", Feat(&["I8MM"]), Some(25), 0),
    f("hw.optional.arm.FEAT_WFxT", Feat(&["WFxT"]), Some(26), 0),
    f("hw.optional.arm.FEAT_RPRES", Never, Some(27), 0),
    f("hw.optional.arm.FEAT_CSSC", Feat(&["CSSC"]), Some(67), 0),
    f("hw.optional.arm.FEAT_HBC", Feat(&["HBC"]), Some(64), 0),
    f("hw.optional.arm.FEAT_ECV", Feat(&["ECV"]), Some(28), 0),
    f("hw.optional.arm.FEAT_AFP", Never, Some(29), 0x4_0000_0000),
    f(
        "hw.optional.arm.FEAT_LSE2",
        Feat(&["LSE2"]),
        Some(30),
        0x40_0000_0000_0000,
    ),
    f(
        "hw.optional.arm.FEAT_CSV2",
        Feat(&["CSV2"]),
        Some(31),
        0x80_0000_0000_0000,
    ),
    f(
        "hw.optional.arm.FEAT_CSV3",
        Feat(&["CSV3"]),
        Some(32),
        0x100_0000_0000_0000,
    ),
    f(
        "hw.optional.arm.FEAT_DIT",
        Feat(&["DIT"]),
        Some(33),
        0x200_0000_0000_0000,
    ),
    f(
        "hw.optional.arm.AdvSIMD",
        Feat(&["AdvSIMD"]),
        Some(49),
        0x100,
    ),
    f(
        "hw.optional.arm.AdvSIMD_HPFPCvt",
        Feat(&["AdvSIMD"]),
        Some(50),
        0x200,
    ),
    f("hw.optional.arm.FEAT_FP16", Feat(&["FP16"]), Some(34), 0x8),
    f("hw.optional.arm.FEAT_SSBS", Feat(&["SSBS"]), Some(35), 0),
    f("hw.optional.arm.FEAT_BTI", Feat(&["BTI"]), Some(36), 0),
    f(
        "hw.optional.arm.FEAT_SME",
        Feat(&["SME"]),
        Some(40),
        0x800_0000_0000_0000,
    ),
    f(
        "hw.optional.arm.FEAT_SME2",
        Feat(&["SME2"]),
        Some(41),
        0x1000_0000_0000_0000,
    ),
    f("hw.optional.arm.FEAT_SME2p1", Feat(&["SME2p1"]), None, 0),
    f("hw.optional.arm.FEAT_MTE", Feat(&["MTE"]), None, 0),
    f("hw.optional.arm.FEAT_MTE2", Feat(&["MTE2"]), None, 0),
    f("hw.optional.arm.FEAT_MTE3", Never, None, 0),
    f("hw.optional.arm.FEAT_MTE4", Never, None, 0),
    f("hw.optional.arm.FEAT_MTE_ASYNC", Never, None, 0),
    f("hw.optional.arm.FEAT_MTE_STORE_ONLY", Never, None, 0),
    f("hw.optional.arm.SME_F32F32", Never, Some(52), 0),
    f("hw.optional.arm.SME_BI32I32", Never, Some(53), 0),
    f("hw.optional.arm.SME_B16F32", Never, Some(54), 0),
    f("hw.optional.arm.SME_F16F32", Never, Some(55), 0),
    f("hw.optional.arm.SME_I8I32", Never, Some(56), 0),
    f("hw.optional.arm.SME_I16I32", Never, Some(57), 0),
    f(
        "hw.optional.arm.FEAT_SME_F64F64",
        Feat(&["SME_F64F64"]),
        Some(42),
        0,
    ),
    f(
        "hw.optional.arm.FEAT_SME_I16I64",
        Feat(&["SME_I16I64"]),
        Some(43),
        0,
    ),
    f(
        "hw.optional.arm.FEAT_SME_F16F16",
        Feat(&["SME_F16F16"]),
        None,
        0,
    ),
    f(
        "hw.optional.arm.FEAT_SME_B16B16",
        Feat(&["SME_B16B16"]),
        None,
        0,
    ),
    f(
        "hw.optional.arm.FEAT_SVE_B16B16",
        Feat(&["SVE_B16B16"]),
        None,
        0,
    ),
    f(
        "hw.optional.arm.FP_SyncExceptions",
        Never,
        Some(73),
        0x400_0000_0000_0000,
    ),
    f("hw.optional.arm.FEAT_MTE_CANONICAL_TAGS", Never, None, 0),
    f("hw.optional.arm.FEAT_MTE_NO_ADDRESS_TAGS", Never, None, 0),
    f("hw.optional.arm.sme_max_svl_b", Never, None, 0),
    f("hw.optional.floatingpoint", Feat(&["FP"]), None, 0x400),
    f("hw.optional.neon", Feat(&["AdvSIMD"]), None, 0),
    f("hw.optional.neon_hpfp", Feat(&["AdvSIMD"]), None, 0),
    f("hw.optional.neon_fp16", Feat(&["FP16"]), None, 0),
    f("hw.optional.armv8_crc32", Feat(&["CRC32"]), None, 0),
    f("hw.optional.armv8_gpi", Feat(&["PACIMP"]), None, 0),
    f("hw.optional.armv8_1_atomics", Feat(&["LSE"]), None, 0),
    f("hw.optional.armv8_2_fhm", Feat(&["FHM"]), None, 0),
    f("hw.optional.armv8_2_sha512", Feat(&["SHA512"]), None, 0),
    f("hw.optional.armv8_2_sha3", Feat(&["SHA3"]), None, 0),
    f("hw.optional.armv8_3_compnum", Feat(&["FCMA"]), None, 0),
    f("hw.optional.watchpoint", Never, None, 0),
    f("hw.optional.breakpoint", Never, None, 0),
    f("hw.optional.ucnormal_mem", Always, None, 0x800),
    f("hw.optional.arm64", Always, None, 0),
    f("", Feat(&["FP"]), None, 0x2000),
    f(
        "",
        Feat(&["AES", "PMULL", "SHA1", "SHA256"]),
        None,
        0x0100_0000,
    ),
];

/// Whether `flag` is present on a CPU with the features `cpu`. A name
/// relift has no feature for is never present.
pub fn present(flag: &Flag, cpu: Features) -> bool {
    match flag.source {
        Always => true,
        Never => false,
        Feat(names) => names
            .iter()
            .all(|n| Feature::from_name(n).is_some_and(|g| cpu.has(g))),
    }
}

/// The commpage capability bits of the features of `cpu`.
pub fn commpage_bits(cpu: Features) -> u64 {
    FLAGS
        .iter()
        .filter(|fl| fl.commpage != 0 && present(fl, cpu))
        .fold(0, |a, fl| a | fl.commpage)
}

/// The `hw.optional.arm.caps` bytes of `cpu`.
pub fn caps(cpu: Features) -> [u8; CAPS_BYTES] {
    let mut b = [0u8; CAPS_BYTES];
    for fl in FLAGS.iter().filter(|fl| present(fl, cpu)) {
        if let Some(n) = fl.cap_bit {
            b[(n / 8) as usize] |= 1 << (n % 8);
        }
    }
    b
}

/// `runtime/guests/macos/cpu_profile.c` for `cpu`.
pub fn c_source(cpu: Features) -> String {
    let mut s = String::new();
    s.push_str(
        "/**\n * @file cpu_profile.c\n * @brief The CPU the macOS layer advertises: the hw.optional sysctls, \
         hw.optional.arm.caps and the commpage\n * capability bits, from relift's macOS profile (Features::APPLE_M2). \
         Written by guests/macos/guest/src/profile.rs\n * (cargo run -p relift-macos --example cpu_profile); do not edit \
         by hand.\n */\n#include \"mac_priv.h\"\n\nconst mac_cpu_flag mac_cpu_flags[] = {\n",
    );
    let named: Vec<&Flag> = FLAGS.iter().filter(|fl| !fl.sysctl.is_empty()).collect();
    for fl in &named {
        let _ = writeln!(
            s,
            "    {{ \"{}\", {}u }},",
            fl.sysctl,
            u32::from(present(fl, cpu))
        );
    }
    s.push_str("};\n\n");
    let _ = writeln!(s, "const uint32_t mac_cpu_flag_count = {}u;\n", named.len());
    let bytes: Vec<String> = caps(cpu).iter().map(|b| format!("0x{b:02x}")).collect();
    let _ = writeln!(
        s,
        "const uint8_t mac_cpu_caps[{CAPS_BYTES}] = {{ {} }};\n",
        bytes.join(", ")
    );
    let _ = writeln!(
        s,
        "const uint64_t mac_cpu_commpage_features = 0x{:016x}ull;",
        commpage_bits(cpu)
    );
    s
}
