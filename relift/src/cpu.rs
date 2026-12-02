//! The CPU a host build compiles for: the setting `cpu` (`relift build
//! --cpu NAME`, `cpu = "NAME"` in `relift.toml`, `RELIFT_CPU`).
//!
//! A relift game is always built on the player's own computer, so by
//! default the lifted C and the runtime are compiled for that computer's CPU
//! (`this-computer`, the compiler's `native`). A player who builds on one
//! computer and plays on another picks a plain-words choice that covers the
//! other one ([`CHOICES`]); a compiler CPU name (`znver3`, `x86-64-v2`,
//! `apple-m2`) is accepted too. The build asks the compiler which
//! instruction set extensions the choice enables, records them in the
//! program's info document (`needs.cpu`), and the program checks them at
//! start (`runtime/core/cpucheck.c`). Builds for a phone or another
//! `--target` keep that target's own flags.

use std::collections::BTreeSet;
use std::path::Path;
use std::process::Stdio;
use std::sync::Mutex;

use relift_info::{CpuNeed, Info};

use crate::import::BoxError;
use crate::settings::Settings;

/// The host architectures a CPU choice can name a CPU for.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Arch {
    /// x86-64 (`-march=`).
    X86_64,
    /// AArch64 (`-mcpu=`).
    Aarch64,
}

impl Arch {
    /// The architecture this relift runs on, which a host build is for.
    #[must_use]
    pub fn host() -> Option<Arch> {
        if cfg!(target_arch = "x86_64") {
            Some(Arch::X86_64)
        } else if cfg!(target_arch = "aarch64") {
            Some(Arch::Aarch64)
        } else {
            None
        }
    }

    fn label(self) -> &'static str {
        match self {
            Arch::X86_64 => "x86-64",
            Arch::Aarch64 => "arm64",
        }
    }
}

/// One plain-words choice of the `cpu` setting and the compiler CPU it
/// stands for on each architecture: the lowest one that every CPU of the
/// family has (docs/guides/usage.md, "Building for another computer",
/// gives the sources).
#[derive(Clone, Copy, Debug)]
pub struct Choice {
    /// The setting's value.
    pub key: &'static str,
    /// What players see.
    pub name: &'static str,
    /// The compiler CPU on an x86-64 host.
    pub x86_64: Option<&'static str>,
    /// The compiler CPU on an arm64 host.
    pub aarch64: Option<&'static str>,
}

/// The default choice: the building computer's own CPU.
pub const THIS_COMPUTER: &str = "this-computer";

/// The choices, in the order help and docs list them.
pub const CHOICES: &[Choice] = &[
    Choice {
        key: THIS_COMPUTER,
        name: "this computer",
        x86_64: Some("native"),
        aarch64: Some("native"),
    },
    Choice {
        key: "modern-pc",
        name: "AMD Ryzen 3000 / Intel Core 10th gen or newer",
        x86_64: Some("x86-64-v3"),
        aarch64: None,
    },
    Choice {
        key: "ryzen-3000",
        name: "AMD Ryzen 3000 or newer",
        x86_64: Some("znver1"),
        aarch64: None,
    },
    Choice {
        key: "intel-core-10",
        name: "Intel Core 10th gen or newer",
        x86_64: Some("skylake"),
        aarch64: None,
    },
    Choice {
        key: "steam-deck",
        name: "Steam Deck",
        x86_64: Some("znver2"),
        aarch64: None,
    },
    Choice {
        key: "any-pc",
        name: "any 64-bit PC",
        x86_64: Some("x86-64"),
        aarch64: None,
    },
    Choice {
        key: "apple-silicon",
        name: "Apple silicon Mac",
        x86_64: None,
        aarch64: Some("apple-m1"),
    },
    Choice {
        key: "any-arm64",
        name: "any 64-bit Arm computer",
        x86_64: None,
        aarch64: Some("generic"),
    },
];

/// The extensions the start check tests, by the compiler macro that says
/// the code may use them. The names match `runtime/core/cpucheck.c`.
const X86_FEATURES: &[(&str, &str)] = &[
    ("__SSE3__", "sse3"),
    ("__PCLMUL__", "pclmul"),
    ("__SSSE3__", "ssse3"),
    ("__FMA__", "fma"),
    ("__GCC_HAVE_SYNC_COMPARE_AND_SWAP_16", "cx16"),
    ("__SSE4_1__", "sse4.1"),
    ("__SSE4_2__", "sse4.2"),
    ("__MOVBE__", "movbe"),
    ("__POPCNT__", "popcnt"),
    ("__AES__", "aes"),
    ("__AVX__", "avx"),
    ("__F16C__", "f16c"),
    ("__BMI__", "bmi"),
    ("__AVX2__", "avx2"),
    ("__BMI2__", "bmi2"),
    ("__AVX512F__", "avx512f"),
    ("__AVX512DQ__", "avx512dq"),
    ("__ADX__", "adx"),
    ("__AVX512IFMA__", "avx512ifma"),
    ("__AVX512CD__", "avx512cd"),
    ("__SHA__", "sha"),
    ("__AVX512BW__", "avx512bw"),
    ("__AVX512VL__", "avx512vl"),
    ("__AVX512VBMI__", "avx512vbmi"),
    ("__AVX512VBMI2__", "avx512vbmi2"),
    ("__GFNI__", "gfni"),
    ("__VAES__", "vaes"),
    ("__VPCLMULQDQ__", "vpclmulqdq"),
    ("__AVX512VNNI__", "avx512vnni"),
    ("__AVX512BITALG__", "avx512bitalg"),
    ("__AVX512VPOPCNTDQ__", "avx512vpopcntdq"),
    ("__AVX512FP16__", "avx512fp16"),
    ("__AVXVNNI__", "avxvnni"),
    ("__AVX512BF16__", "avx512bf16"),
    ("__LAHF_SAHF__", "sahf"),
    ("__LZCNT__", "lzcnt"),
    ("__SSE4A__", "sse4a"),
    ("__PRFCHW__", "prfchw"),
];

/// x86 extensions the compiler uses only for their intrinsics or for
/// system code, never for C on its own, so the check leaves them out.
const X86_QUIET: &[&str] = &[
    "AMX_BF16",
    "AMX_COMPLEX",
    "AMX_FP16",
    "AMX_INT8",
    "AMX_TILE",
    "CLDEMOTE",
    "CLFLUSHOPT",
    "CLWB",
    "CLZERO",
    "CMPCCXADD",
    "CRC32",
    "ENQCMD",
    "FSGSBASE",
    "HRESET",
    "INVPCID",
    "KL",
    "MOVDIR64B",
    "MOVDIRI",
    "MWAITX",
    "PCONFIG",
    "PKU",
    "PREFETCHI",
    "PTWRITE",
    "RAOINT",
    "RDPID",
    "RDPRU",
    "RDRND",
    "RDSEED",
    "RTM",
    "SERIALIZE",
    "SGX",
    "SHSTK",
    "TSXLDTRK",
    "UINTR",
    "USERMSR",
    "WAITPKG",
    "WBNOINVD",
    "WIDEKL",
    "XSAVE",
    "XSAVEC",
    "XSAVEOPT",
    "XSAVES",
];

const ARM_FEATURES: &[(&str, &str)] = &[
    ("__ARM_FEATURE_AES", "aes"),
    ("__ARM_FEATURE_SHA2", "sha2"),
    ("__ARM_FEATURE_CRC32", "crc32"),
    ("__ARM_FEATURE_ATOMICS", "lse"),
    ("__ARM_FEATURE_FP16_SCALAR_ARITHMETIC", "fp16"),
    ("__ARM_FEATURE_FP16_VECTOR_ARITHMETIC", "fp16"),
    ("__ARM_FEATURE_QRDMX", "rdm"),
    ("__ARM_FEATURE_JCVT", "jscvt"),
    ("__ARM_FEATURE_COMPLEX", "fcma"),
    ("__ARM_FEATURE_RCPC", "rcpc"),
    ("__ARM_FEATURE_SHA3", "sha3"),
    ("__ARM_FEATURE_DOTPROD", "dotprod"),
    ("__ARM_FEATURE_FP16_FML", "fhm"),
    ("__ARM_FEATURE_SVE", "sve"),
    ("__ARM_FEATURE_SVE2", "sve2"),
    ("__ARM_FEATURE_FRINT", "frint"),
    ("__ARM_FEATURE_MATMUL_INT8", "i8mm"),
    ("__ARM_FEATURE_BF16_VECTOR_ARITHMETIC", "bf16"),
];

const ARM_QUIET: &[&str] = &[
    "BF16",
    "BF16_SCALAR_ARITHMETIC",
    "BTI",
    "BTI_DEFAULT",
    "CRYPTO",
    "GCS",
    "GCS_DEFAULT",
    "LS64",
    "MEMORY_TAGGING",
    "PAC_DEFAULT",
    "PAUTH",
    "PAUTH_LR",
    "RNG",
    "SHA512",
    "SM3",
    "SM4",
    "SME",
    "SME2",
    "SME_F64F64",
    "SME_I16I64",
];

/// A parsed `cpu` setting: the choice and the compiler CPU it stands for.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Parsed {
    /// The setting's value as given (a choice key, or a compiler CPU name).
    pub choice: String,
    /// The choice in plain words.
    pub name: String,
    /// The compiler CPU (`native` for this computer).
    pub compiler: String,
}

fn names(arch: Arch) -> String {
    CHOICES
        .iter()
        .filter(|c| for_arch(c, arch).is_some())
        .map(|c| c.key)
        .collect::<Vec<_>>()
        .join(", ")
}

fn for_arch(c: &Choice, arch: Arch) -> Option<&'static str> {
    match arch {
        Arch::X86_64 => c.x86_64,
        Arch::Aarch64 => c.aarch64,
    }
}

/// Whether `value` has the form of a `cpu` value: a choice or a compiler
/// CPU name, whichever architecture it is for.
///
/// # Errors
///
/// It has neither form.
pub fn check_form(value: &str) -> Result<(), String> {
    let v = value.trim();
    if v.is_empty() || v == "native" || CHOICES.iter().any(|c| c.key == v) || compiler_name(v) {
        Ok(())
    } else {
        Err(format!(
            "cpu: {value:?} is not a choice ({}) or a compiler CPU name",
            CHOICES.iter().map(|c| c.key).collect::<Vec<_>>().join(", ")
        ))
    }
}

fn compiler_name(v: &str) -> bool {
    v.bytes().next().is_some_and(|b| b.is_ascii_alphanumeric())
        && v.bytes()
            .all(|b| b.is_ascii_lowercase() || b.is_ascii_digit() || b"-_.+".contains(&b))
}

/// Parses the `cpu` setting for a build on `arch`.
///
/// # Errors
///
/// The value is no choice and no compiler CPU name, or a choice for
/// another architecture.
pub fn parse(value: &str, arch: Arch) -> Result<Parsed, String> {
    let v = value.trim();
    let v = if v.is_empty() || v == "native" {
        THIS_COMPUTER
    } else {
        v
    };
    if let Some(c) = CHOICES.iter().find(|c| c.key == v) {
        let Some(compiler) = for_arch(c, arch) else {
            return Err(format!(
                "cpu: {} ({}) is not for this computer's architecture ({}); the choices here are {}",
                c.key,
                c.name,
                arch.label(),
                names(arch)
            ));
        };
        return Ok(Parsed {
            choice: c.key.into(),
            name: c.name.into(),
            compiler: compiler.into(),
        });
    }
    if compiler_name(v) {
        return Ok(Parsed {
            choice: v.into(),
            name: format!("the compiler's {v} CPU"),
            compiler: v.into(),
        });
    }
    Err(format!(
        "cpu: {value:?} is not a choice ({}) or a compiler CPU name",
        names(arch)
    ))
}

/// The compiler flag that selects `cpu` on `arch`: clang's `-march=` on
/// x86-64 and `-mcpu=` on arm64; zig cc (`zig`) takes `-mcpu=` with its
/// own spelling, `_` for `-` and `.`, as in `x86_64_v3`.
#[must_use]
pub fn flag(arch: Arch, cpu: &str, zig: bool) -> String {
    if zig {
        let name = if cpu == "native" {
            cpu.to_string()
        } else {
            cpu.replace(['-', '.'], "_")
        };
        return format!("-mcpu={name}");
    }
    match arch {
        Arch::X86_64 => format!("-march={cpu}"),
        Arch::Aarch64 => format!("-mcpu={cpu}"),
    }
}

/// The macro names a compiler predefines (`-E -dM`).
#[must_use]
pub fn macros(text: &str) -> BTreeSet<String> {
    text.lines()
        .filter_map(|l| l.strip_prefix("#define "))
        .filter_map(|l| l.split_whitespace().next())
        .map(String::from)
        .collect()
}

/// The CPU the compiler's `-###` line compiles for (`-target-cpu`); zig cc
/// prints more than one compile line, and the last one is the program's.
#[must_use]
pub fn target_cpu(text: &str) -> Option<String> {
    let mut found = None;
    for line in text.lines() {
        let words: Vec<&str> = line.split_whitespace().collect();
        for w in words.windows(2) {
            if w[0].trim_matches('"') == "-target-cpu" {
                found = Some(w[1].trim_matches('"').to_string());
            }
        }
    }
    found
}

/// The extensions of `have` that the start check tests, in its order, and
/// the ones beyond `baseline` it does not know.
#[must_use]
pub fn features(
    arch: Arch,
    have: &BTreeSet<String>,
    baseline: &BTreeSet<String>,
) -> (Vec<String>, Vec<String>) {
    let (table, quiet, prefix) = match arch {
        Arch::X86_64 => (X86_FEATURES, X86_QUIET, "__"),
        Arch::Aarch64 => (ARM_FEATURES, ARM_QUIET, "__ARM_FEATURE_"),
    };
    let mut checked: Vec<String> = Vec::new();
    for (m, name) in table {
        if have.contains(*m) && !checked.iter().any(|c| c == name) {
            checked.push((*name).to_string());
        }
    }
    let unknown = have
        .iter()
        .filter(|m| !baseline.contains(*m) && !table.iter().any(|(t, _)| t == m))
        .filter_map(|m| {
            let core = m.strip_prefix(prefix)?;
            let core = match arch {
                Arch::X86_64 => core.strip_suffix("__")?,
                Arch::Aarch64 => core,
            };
            let upper = core
                .bytes()
                .all(|b| b.is_ascii_uppercase() || b.is_ascii_digit() || b == b'_');
            (upper && !quiet.contains(&core)).then(|| core.to_ascii_lowercase())
        })
        .collect();
    (checked, unknown)
}

/// A resolved CPU target of a host build.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Target {
    /// The architecture.
    pub arch: Arch,
    /// The parsed setting.
    pub parsed: Parsed,
    /// The compiler's name of the CPU (`znver4` for `native` on a Zen 4).
    pub cpu: String,
    /// The extensions the start check tests.
    pub features: Vec<String>,
    /// Extensions beyond the baseline that relift does not know.
    pub unchecked: Vec<String>,
}

impl Target {
    /// The compile flags of a host build with compiler `cc` (zig cc when it
    /// is two words).
    #[must_use]
    pub fn flags(&self, cc: &[String]) -> Vec<String> {
        vec![flag(self.arch, &self.parsed.compiler, cc.len() > 1)]
    }

    /// Whether the code may use `feature`.
    #[must_use]
    pub fn has(&self, feature: &str) -> bool {
        self.features.iter().any(|f| f == feature)
    }

    /// The `needs.cpu` section of the info document.
    #[must_use]
    pub fn need(&self) -> CpuNeed {
        CpuNeed {
            choice: self.parsed.choice.clone(),
            name: self.parsed.name.clone(),
            cpu: self.cpu.clone(),
            features: self.features.clone(),
            unchecked: self.unchecked.clone(),
        }
    }
}

fn run(cc: &[String], args: &[String]) -> Result<(String, String), BoxError> {
    let (prog, pre) = cc.split_first().ok_or("no C compiler")?;
    let out = relift_proc::command(prog)
        .args(pre)
        .args(args)
        .stdin(Stdio::null())
        .output()
        .map_err(|e| format!("{prog}: {e}"))?;
    let stderr = String::from_utf8_lossy(&out.stderr).into_owned();
    if !out.status.success() {
        return Err(format!("{} {}: {}", prog, args.join(" "), stderr.trim()).into());
    }
    Ok((String::from_utf8_lossy(&out.stdout).into_owned(), stderr))
}

fn probe(
    cc: &[String],
    cpu_flag: &[String],
) -> Result<(BTreeSet<String>, Option<String>), BoxError> {
    let base = ["-x", "c", "-"].map(String::from);
    let dm: Vec<String> = cpu_flag
        .iter()
        .cloned()
        .chain(["-E".into(), "-dM".into()])
        .chain(base.iter().cloned())
        .collect();
    let (text, _) = run(cc, &dm)?;
    let hash: Vec<String> = cpu_flag
        .iter()
        .cloned()
        .chain(["-###".into(), "-c".into()])
        .chain(base.iter().cloned())
        .chain(["-o".into(), "relift-cpu-probe.o".into()])
        .collect();
    let (_, lines) = run(cc, &hash)?;
    Ok((macros(&text), target_cpu(&lines)))
}

/// Resolves `parsed` on `arch` with compiler `cc`: asks the compiler which
/// CPU and which extensions the choice gives.
///
/// # Errors
///
/// The compiler does not run or does not know the CPU.
pub fn resolve(parsed: Parsed, arch: Arch, cc: &[String]) -> Result<Target, BoxError> {
    let zig = cc.len() > 1;
    let extra: Vec<String> = match arch {
        Arch::X86_64 => vec!["-mcx16".into()],
        Arch::Aarch64 => Vec::new(),
    };
    let with = |cpu: &str| -> Vec<String> {
        std::iter::once(flag(arch, cpu, zig))
            .chain(extra.iter().cloned())
            .collect()
    };
    let baseline_cpu = match arch {
        Arch::X86_64 => "x86-64",
        Arch::Aarch64 => "generic",
    };
    let (have, cpu) = probe(cc, &with(&parsed.compiler)).map_err(|e| {
        format!(
            "cpu: the compiler does not take {:?} ({}): {e}",
            parsed.choice, parsed.name
        )
    })?;
    let (baseline, _) = probe(cc, &with(baseline_cpu))?;
    let (features, unchecked) = features(arch, &have, &baseline);
    let mut parsed = parsed;
    if parsed.compiler == "native" {
        parsed.name = match model() {
            Some(m) => format!("the computer it was built on ({m})"),
            None => "the computer it was built on".into(),
        };
    }
    Ok(Target {
        arch,
        cpu: cpu.unwrap_or_else(|| parsed.compiler.clone()),
        parsed,
        features,
        unchecked,
    })
}

/// The building computer's CPU name, as the CPU reports it.
#[must_use]
pub fn model() -> Option<String> {
    #[cfg(target_arch = "x86_64")]
    {
        use std::arch::x86_64::__cpuid;
        if __cpuid(0x8000_0000).eax < 0x8000_0004 {
            return None;
        }
        let mut b = Vec::with_capacity(48);
        for leaf in 0x8000_0002..=0x8000_0004u32 {
            let r = __cpuid(leaf);
            for v in [r.eax, r.ebx, r.ecx, r.edx] {
                b.extend_from_slice(&v.to_le_bytes());
            }
        }
        let s = String::from_utf8_lossy(&b)
            .trim_matches(['\0', ' '])
            .to_string();
        (!s.is_empty()).then_some(s)
    }
    #[cfg(all(target_arch = "aarch64", target_os = "macos"))]
    {
        let out = relift_proc::command("sysctl")
            .args(["-n", "machdep.cpu.brand_string"])
            .output()
            .ok()?;
        let s = String::from_utf8_lossy(&out.stdout).trim().to_string();
        (!s.is_empty()).then_some(s)
    }
    #[cfg(not(any(
        target_arch = "x86_64",
        all(target_arch = "aarch64", target_os = "macos")
    )))]
    {
        None
    }
}

static RESOLVED: Mutex<Option<(String, Vec<String>, Target)>> = Mutex::new(None);

/// The CPU target of a host build with these settings, resolved once per
/// process with the host C compiler.
///
/// # Errors
///
/// The setting is wrong for this computer, or the compiler does not take it.
pub fn host(settings: &Settings) -> Result<Target, BoxError> {
    let arch = Arch::host().ok_or("cpu: relift builds for x86-64 and arm64 hosts only")?;
    let cc = crate::build::c_compiler(&settings.toolchain)?;
    let mut memo = RESOLVED.lock().map_err(|_| "cpu: a build thread failed")?;
    if let Some((v, c, t)) = memo.as_ref()
        && *v == settings.cpu
        && *c == cc
    {
        return Ok(t.clone());
    }
    let t = resolve(parse(&settings.cpu, arch)?, arch, &cc)?;
    *memo = Some((settings.cpu.clone(), cc, t.clone()));
    Ok(t)
}

/// Records the CPU of a host build (`host`) in the info document; a build
/// for another target records none.
///
/// # Errors
///
/// As [`host`].
pub fn stamp(info: &mut Info, settings: &Settings, host_build: bool) -> Result<(), BoxError> {
    info.needs.cpu = if host_build {
        Some(host(settings)?.need())
    } else {
        None
    };
    Ok(())
}

/// Whether `src` is the runtime's start check, which is compiled without the
/// build's CPU flag so it runs on any CPU of the architecture.
#[must_use]
pub fn is_check_source(src: &Path) -> bool {
    src.ends_with(Path::new("core").join("cpucheck.c"))
}

/// The flags of the start check: `flags` without the CPU flags `cpu`, and
/// with `-DRL_CPU_CHECK` in a release build, which runs it from a
/// constructor (a dev build's runtime library cannot see the program's
/// record of its CPU).
#[must_use]
pub fn check_flags(flags: &[String], cpu: &[String], release: bool) -> Vec<String> {
    flags
        .iter()
        .filter(|f| !cpu.contains(f))
        .cloned()
        .chain(release.then(|| "-DRL_CPU_CHECK".to_string()))
        .collect()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn plain_choices_map_to_the_compiler_cpu_of_the_host_architecture() {
        let p = parse("ryzen-3000", Arch::X86_64).unwrap();
        assert_eq!(p.compiler, "znver1");
        assert_eq!(p.name, "AMD Ryzen 3000 or newer");
        assert_eq!(
            parse("intel-core-10", Arch::X86_64).unwrap().compiler,
            "skylake"
        );
        assert_eq!(
            parse("steam-deck", Arch::X86_64).unwrap().compiler,
            "znver2"
        );
        assert_eq!(
            parse("modern-pc", Arch::X86_64).unwrap().compiler,
            "x86-64-v3"
        );
        assert_eq!(parse("any-pc", Arch::X86_64).unwrap().compiler, "x86-64");
        assert_eq!(
            parse("apple-silicon", Arch::Aarch64).unwrap().compiler,
            "apple-m1"
        );
        for v in ["", "native", " this-computer "] {
            let p = parse(v, Arch::X86_64).unwrap();
            assert_eq!(
                (p.choice.as_str(), p.compiler.as_str()),
                (THIS_COMPUTER, "native")
            );
        }
    }

    #[test]
    fn compiler_names_pass_and_other_words_and_architectures_fail() {
        let p = parse("znver3", Arch::X86_64).unwrap();
        assert_eq!(
            (p.compiler.as_str(), p.name.as_str()),
            ("znver3", "the compiler's znver3 CPU")
        );
        assert!(parse("x86-64-v2", Arch::X86_64).is_ok());
        let e = parse("apple-silicon", Arch::X86_64).unwrap_err();
        assert!(
            e.contains("not for this computer's architecture (x86-64)"),
            "{e}"
        );
        assert!(e.contains("modern-pc"), "{e}");
        let e = parse("Ryzen 5000!", Arch::X86_64).unwrap_err();
        assert!(e.contains("not a choice"), "{e}");
        assert!(check_form("ryzen-3000").is_ok());
        assert!(check_form("apple-m2").is_ok());
        assert!(check_form("my cpu").is_err());
    }

    #[test]
    fn zig_takes_mcpu_in_its_own_spelling() {
        assert_eq!(flag(Arch::X86_64, "x86-64-v3", false), "-march=x86-64-v3");
        assert_eq!(flag(Arch::X86_64, "x86-64-v3", true), "-mcpu=x86_64_v3");
        assert_eq!(flag(Arch::X86_64, "native", true), "-mcpu=native");
        assert_eq!(flag(Arch::Aarch64, "apple-m1", false), "-mcpu=apple-m1");
        assert_eq!(flag(Arch::Aarch64, "apple-m1", true), "-mcpu=apple_m1");
    }

    #[test]
    fn the_feature_list_comes_from_the_macros_beyond_the_baseline() {
        let base = macros("#define __SSE2__ 1\n#define __x86_64__ 1\n");
        let have = macros(
            "#define __SSE2__ 1\n#define __AVX2__ 1\n#define __AVX__ 1\n#define __CLWB__ 1\n#define __APX_F__ 1\n#define __znver4 1\n#define __GCC_HAVE_SYNC_COMPARE_AND_SWAP_16 1\n",
        );
        let (f, u) = features(Arch::X86_64, &have, &base);
        assert_eq!(f, ["cx16", "avx", "avx2"]);
        assert_eq!(u, ["apx_f"]);
        let arm = macros(
            "#define __ARM_FEATURE_RCPC 1\n#define __ARM_FEATURE_FP16_SCALAR_ARITHMETIC 1\n#define __ARM_FEATURE_FP16_VECTOR_ARITHMETIC 1\n#define __ARM_FEATURE_SHA512 1\n",
        );
        let (f, u) = features(Arch::Aarch64, &arm, &BTreeSet::new());
        assert_eq!(f, ["fp16", "rcpc"]);
        assert!(u.is_empty());
    }

    #[test]
    fn the_target_cpu_is_the_last_compile_lines() {
        let t = " \"-cc1\" \"-target-cpu\" \"x86-64\"\n \"-cc1\" \"-triple\" \"x\" \"-target-cpu\" \"znver4\" \"-target-feature\"\n";
        assert_eq!(target_cpu(t).as_deref(), Some("znver4"));
        assert_eq!(target_cpu("nothing"), None);
    }

    #[test]
    fn every_checked_feature_is_one_the_runtime_check_knows() {
        let c = include_str!("../../runtime/core/cpucheck.c");
        for (_, name) in X86_FEATURES.iter().chain(ARM_FEATURES) {
            assert!(
                c.contains(&format!("\"{name}\"")),
                "{name} is not in cpucheck.c"
            );
        }
    }

    #[test]
    fn clang_and_zig_cc_resolve_a_choice_to_the_same_cpu_and_features() {
        let (Some(clang), Some(zig)) = (
            relift_build::find_tool("clang"),
            relift_build::find_tool("zig"),
        ) else {
            eprintln!("skipped: needs clang and zig");
            return;
        };
        let Some(arch) = Arch::host() else { return };
        let clang = vec![clang.display().to_string()];
        let zig = vec![
            zig.display().to_string(),
            "cc".into(),
            "-target".into(),
            format!("{}-linux-gnu.2.28", std::env::consts::ARCH),
        ];
        let choices: &[&str] = match arch {
            Arch::X86_64 => &[
                "this-computer",
                "modern-pc",
                "ryzen-3000",
                "steam-deck",
                "any-pc",
            ],
            Arch::Aarch64 => &["this-computer", "any-arm64"],
        };
        for c in choices {
            let a = resolve(parse(c, arch).unwrap(), arch, &clang).unwrap();
            let b = resolve(parse(c, arch).unwrap(), arch, &zig).unwrap();
            assert_eq!(a.cpu, b.cpu, "{c}");
            assert_eq!(a.features, b.features, "{c}");
            assert_ne!(a.cpu, "native", "{c}");
        }
        if arch == Arch::X86_64 {
            let v3 = resolve(parse("modern-pc", arch).unwrap(), arch, &zig).unwrap();
            assert_eq!(v3.flags(&zig), ["-mcpu=x86_64_v3"]);
            assert!(v3.has("avx2") && v3.has("fma") && !v3.has("avx512f"));
            let any = resolve(parse("any-pc", arch).unwrap(), arch, &clang).unwrap();
            assert_eq!(any.features, ["cx16"]);
        }
    }

    #[test]
    fn the_check_compiles_without_the_cpu_flag() {
        let flags = ["-O2".to_string(), "-march=znver4".into(), "-mcx16".into()];
        let cpu = ["-march=znver4".to_string()];
        assert_eq!(
            check_flags(&flags, &cpu, true),
            ["-O2", "-mcx16", "-DRL_CPU_CHECK"]
        );
        assert_eq!(check_flags(&flags, &cpu, false), ["-O2", "-mcx16"]);
        assert!(is_check_source(Path::new("/r/runtime/core/cpucheck.c")));
        assert!(!is_check_source(Path::new("/r/runtime/core/crash.c")));
    }
}
