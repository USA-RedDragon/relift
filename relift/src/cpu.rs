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

    fn baseline(self) -> &'static str {
        match self {
            Arch::X86_64 => "x86-64",
            Arch::Aarch64 => "generic",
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

pub use relift_cli_defaults::THIS_COMPUTER;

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

pub(crate) fn zig_link_flags(cc: &[String], cpu_flags: &[String]) -> Vec<String> {
    if !cc.get(1).is_some_and(|subcommand| subcommand == "cc") {
        return Vec::new();
    }
    cpu_flags
        .iter()
        .filter(|flag| flag.starts_with("-mcpu="))
        .cloned()
        .collect()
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

    /// The compile flags of a host build with compiler `cc`: [`Target::flags`]
    /// plus what keeps `cc` from crashing on this CPU, and the line the build
    /// prints when it adds any. On x86-64 it compiles [`WIDE_VECTOR_PROBE`]
    /// with the CPU flags; when that crashes and compiles with
    /// [`NARROW_VECTORS`], the build takes that flag. The answer is kept in
    /// `cache/cpu-probe`, one file per compiler identity and flags.
    ///
    /// For `native` the flags also name the CPU it resolved to
    /// ([`Target::native_tag`]): `-march=native` is the same text on every
    /// computer but other code on each, and the builds that cached objects
    /// key them by their flags, so a cache carried to another computer (a CI
    /// cache restored on a runner of another CPU) would link code the CPU
    /// cannot run.
    ///
    /// # Errors
    ///
    /// The cache folder cannot be written.
    pub fn build_flags(
        &self,
        cc: &[String],
        cache: &Path,
    ) -> Result<(Vec<String>, Option<String>), BoxError> {
        let mut flags = self.flags(cc);
        flags.extend(self.native_tag());
        if self.arch != Arch::X86_64 {
            return Ok((flags, None));
        }
        let probe_flags: Vec<String> = flags
            .iter()
            .cloned()
            .chain(["-mcx16".to_string()])
            .chain((cc.len() > 1).then(|| "-fno-sanitize=undefined".to_string()))
            .collect();
        let Some((found, version)) = wide_vector_probe(cc, &probe_flags, &cache.join("cpu-probe"))?
        else {
            return Ok((flags, None));
        };
        if found != Probe::NeedsNarrow {
            return Ok((flags, None));
        }
        flags.push(NARROW_VECTORS.into());
        let note = format!(
            "cpu: the C compiler ({version}) fails on 512-bit vector code for {}, so this build keeps vectors at 256 bits ({NARROW_VECTORS}); a compiler with the fix needs no change",
            self.cpu
        );
        Ok((flags, Some(note)))
    }

    /// For a `native` target, a define that names the CPU and extensions it
    /// resolved to (`-DRL_NATIVE_CPU=znver4_` and 8 hex digits of the
    /// extensions' hash); `None` for a named CPU, whose flag says it already.
    #[must_use]
    pub fn native_tag(&self) -> Option<String> {
        if self.parsed.compiler != "native" {
            return None;
        }
        let ext = [&self.features, &self.unchecked]
            .iter()
            .flat_map(|v| v.iter())
            .map(String::as_str)
            .collect::<Vec<_>>()
            .join(",");
        let hash: String = relift_switch_formats::sha256(ext.as_bytes())[..4]
            .iter()
            .map(|b| format!("{b:02x}"))
            .collect();
        let cpu = self.cpu.replace(|c: char| !c.is_ascii_alphanumeric(), "_");
        Some(format!("-DRL_NATIVE_CPU={cpu}_{hash}"))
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

/// C that LLVM 23.1.1's x86 code generator crashes on when it prefers 512-bit
/// vectors, as it does for Zen 4 and Zen 5 (llvm-project issue 228264, fixed
/// in 23.1.5): two pairs of 128-bit lanes cut to 64 bits and joined into one
/// 256-bit vector. Lifted code of AArch64 vector registers makes this shape.
/// `optnone` keeps the optimizer from reshaping it before code generation.
pub const WIDE_VECTOR_PROBE: &str = "\
typedef unsigned __int128 relift_w2 __attribute__((ext_vector_type(2)));
typedef unsigned long long relift_n2 __attribute__((ext_vector_type(2)));
typedef unsigned long long relift_n4 __attribute__((ext_vector_type(4)));
__attribute__((optnone, noinline)) void relift_probe(const relift_w2 *a, const relift_w2 *b, relift_n4 *r) {
    *r = __builtin_shufflevector(__builtin_convertvector(*a, relift_n2), __builtin_convertvector(*b, relift_n2), 0, 1, 2, 3);
}
";

/// The flag that keeps the compiler's vector code at 256 bits.
pub const NARROW_VECTORS: &str = "-mprefer-vector-width=256";

/// What [`WIDE_VECTOR_PROBE`] found for one compiler and its flags.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Probe {
    /// It compiles.
    Fine,
    /// It fails, and compiles with [`NARROW_VECTORS`].
    NeedsNarrow,
    /// It fails with [`NARROW_VECTORS`] too, so the probe says nothing.
    Unknown,
}

impl Probe {
    fn word(self) -> &'static str {
        match self {
            Probe::Fine => "fine",
            Probe::NeedsNarrow => "narrow",
            Probe::Unknown => "unknown",
        }
    }

    fn from_word(w: &str) -> Option<Probe> {
        [Probe::Fine, Probe::NeedsNarrow, Probe::Unknown]
            .into_iter()
            .find(|p| p.word() == w.trim())
    }
}

/// Runs [`WIDE_VECTOR_PROBE`] with compiler `cc` and `flags`, or reads its
/// earlier answer from `dir`; also gives the compiler's version line. `None`
/// when the compiler does not say its version. A [`Probe::Unknown`] answer
/// is not kept, so the next build asks again.
///
/// # Errors
///
/// `dir` cannot be written.
pub fn wide_vector_probe(
    cc: &[String],
    flags: &[String],
    dir: &Path,
) -> Result<Option<(Probe, String)>, BoxError> {
    use sha2::{Digest, Sha256};
    let Ok((version, _)) = run(cc, &["--version".to_string()]) else {
        return Ok(None);
    };
    let line = version
        .lines()
        .next()
        .unwrap_or_default()
        .trim()
        .to_string();
    let mut h = Sha256::new();
    for part in [cc, flags].into_iter().flatten() {
        h.update(part.as_bytes());
        h.update([0]);
    }
    h.update(version.as_bytes());
    h.update(WIDE_VECTOR_PROBE.as_bytes());
    let key: String = h.finalize()[..12]
        .iter()
        .map(|b| format!("{b:02x}"))
        .collect();
    let file = dir.join(&key);
    if let Some(p) = std::fs::read_to_string(&file)
        .ok()
        .and_then(|s| Probe::from_word(&s))
    {
        return Ok(Some((p, line)));
    }
    std::fs::create_dir_all(dir)?;
    let src = dir.join(format!("{key}-{}.c", std::process::id()));
    let obj = src.with_extension("o");
    relift_cache::write_if_changed(&src, WIDE_VECTOR_PROBE.as_bytes())?;
    let compiles = |extra: Option<&str>| {
        let args: Vec<String> = flags
            .iter()
            .cloned()
            .chain(extra.map(String::from))
            .chain(["-std=c11", "-O2", "-c"].map(String::from))
            .chain([
                src.display().to_string(),
                "-o".into(),
                obj.display().to_string(),
            ])
            .collect();
        run(cc, &args).is_ok()
    };
    let found = if compiles(None) {
        Probe::Fine
    } else if compiles(Some(NARROW_VECTORS)) {
        Probe::NeedsNarrow
    } else {
        Probe::Unknown
    };
    let _ = std::fs::remove_file(&src);
    let _ = std::fs::remove_file(&obj);
    if found != Probe::Unknown {
        relift_cache::write_if_changed(&file, format!("{}\n", found.word()).as_bytes())?;
    }
    Ok(Some((found, line)))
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

fn probe_macros(cc: &[String], cpu_flag: &[String]) -> Result<BTreeSet<String>, BoxError> {
    let dm: Vec<String> = cpu_flag
        .iter()
        .cloned()
        .chain(["-E", "-dM", "-x", "c", "-"].map(String::from))
        .collect();
    let (text, _) = run(cc, &dm)?;
    Ok(macros(&text))
}

fn probe(
    cc: &[String],
    cpu_flag: &[String],
) -> Result<(BTreeSet<String>, Option<String>), BoxError> {
    let have = probe_macros(cc, cpu_flag)?;
    let base = ["-x", "c", "-"].map(String::from);
    let hash: Vec<String> = cpu_flag
        .iter()
        .cloned()
        .chain(["-###".into(), "-c".into()])
        .chain(base.iter().cloned())
        .chain(["-o".into(), "relift-cpu-probe.o".into()])
        .collect();
    let (_, lines) = run(cc, &hash)?;
    Ok((have, target_cpu(&lines)))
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
    let baseline_cpu = arch.baseline();
    let (have, cpu) = probe(cc, &with(&parsed.compiler)).map_err(|e| {
        format!(
            "cpu: the compiler does not take {:?} ({}): {e}",
            parsed.choice, parsed.name
        )
    })?;
    let baseline = probe_macros(cc, &with(baseline_cpu))?;
    // A compiler names the host by one of the aliases of its CPU (Apple clang says apple-m2 for native where
    // zig cc says apple-a15, the same core): the name the compiler itself gives that CPU, when it means the
    // same extensions, is the one both compilers agree on.
    let cpu = match cpu {
        Some(n) if parsed.compiler == "native" => Some(match probe(cc, &with(&n)) {
            Ok((same, Some(canonical))) if same == have => canonical,
            _ => n,
        }),
        other => other,
    };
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

/// The CPU a build.ninja was compiled for: the choice whose compiler name is
/// its first `-march=` / `-mcpu=`, `this-computer` when it carries the
/// native tag, else that compiler name itself. `None` when it names none.
#[must_use]
pub fn infer(ninja: &str, arch: Arch) -> Option<String> {
    let line = ninja
        .lines()
        .find(|l| l.contains("-march=") || l.contains("-mcpu="))?;
    if line.contains("-DRL_NATIVE_CPU=") {
        return Some(THIS_COMPUTER.into());
    }
    let name = line.split_whitespace().find_map(|w| {
        w.strip_prefix("-march=")
            .or_else(|| w.strip_prefix("-mcpu="))
    })?;
    let pick = |c: &Choice| match arch {
        Arch::X86_64 => c.x86_64,
        Arch::Aarch64 => c.aarch64,
    };
    Some(
        CHOICES
            .iter()
            .find(|c| c.key != THIS_COMPUTER && pick(c) == Some(name))
            .map_or_else(|| name.to_string(), |c| c.key.to_string()),
    )
}

/// The file in a project's host build folder that remembers the CPU of its
/// last build.
const STICKY: &str = "cpu";

/// Whether `value` names the default (the computer that builds).
fn is_default(value: &str) -> bool {
    matches!(value.trim(), "" | "native" | THIS_COMPUTER)
}

/// `infer` recovers a choice key even when the build used its compiler name.
/// Compare targets for the note, but keep the spelling the caller requested.
fn same_target(old: &str, requested: &str) -> bool {
    old == requested.trim()
        || Arch::host().is_some_and(|arch| {
            matches!(
                (parse(old, arch), parse(requested, arch)),
                (Ok(a), Ok(b)) if a.compiler == b.compiler
            )
        })
}

/// The CPU a build of the project in `out` uses: `requested` when it was
/// given (`explicit`: on the command line, or set to anything but the
/// default), else the one the project last built for, so a build without
/// `--cpu` keeps the target of the cached objects instead of recompiling
/// every one of them. Returns the CPU and a line to print when it differs
/// from the one remembered. The choice is written back.
///
/// # Errors
///
/// The remembered file cannot be written.
pub fn sticky(
    out: &Path,
    requested: &str,
    explicit: bool,
) -> Result<(String, Option<String>), BoxError> {
    let file = out.join(STICKY);
    let old = std::fs::read_to_string(&file)
        .ok()
        .map(|t| t.trim().to_string())
        .filter(|t| !t.is_empty())
        .or_else(|| {
            let text = std::fs::read_to_string(out.join("build.ninja")).ok()?;
            infer(&text, Arch::host()?)
        });
    let (cpu, note) = match old {
        Some(o) if !explicit && is_default(requested) => (o, None),
        Some(o) if !same_target(&o, requested) => (
            requested.trim().to_string(),
            Some(format!(
                "cpu: {} (was {o}): the compiled objects are rebuilt",
                requested.trim()
            )),
        ),
        _ => (requested.trim().to_string(), None),
    };
    if std::fs::read_to_string(&file)
        .ok()
        .as_deref()
        .map(str::trim)
        != Some(cpu.as_str())
    {
        std::fs::create_dir_all(out)?;
        relift_cache::write_if_changed(&file, format!("{cpu}\n").as_bytes())?;
    }
    Ok((cpu, note))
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
    let baseline = baseline_flag(cpu);
    flags
        .iter()
        .filter(|f| !cpu.contains(f))
        .filter(|f| cpu.is_empty() || !matches!(f.as_str(), "-mcx16" | "-DRL_LIFTED_RCPC=1"))
        .cloned()
        .chain(baseline)
        .chain(release.then(|| "-DRL_CPU_CHECK".to_string()))
        .collect()
}

fn baseline_flag(cpu: &[String]) -> Option<String> {
    let arch = Arch::host()?;
    let target = cpu
        .iter()
        .find(|f| f.starts_with("-mcpu=") || f.starts_with("-march="))?;
    Some(flag(arch, arch.baseline(), target.starts_with("-mcpu=")))
}

pub(crate) fn apply_runtime_cpu(
    compiles: &mut [relift_build::Compile],
    cpu: &[String],
    release: bool,
) {
    for compile in compiles {
        let src = &compile.src;
        if src.extension().is_some_and(|ext| ext == "asm") {
            continue;
        }
        let check = is_check_source(src);
        if check || src.ends_with("core/finish.c") {
            compile.flags = check_flags(&compile.flags, cpu, check && release);
        } else if let Some(target) = cpu.first()
            && !compile.flags.contains(target)
        {
            compile.flags.extend_from_slice(cpu);
        }
    }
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
            relift_build::skip_test("needs clang and zig");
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
        // The CPU this-computer resolves to is the compiler's own name for it: asked for by that name, each
        // compiler names it the same and gives the extensions the host has.
        for cc in [&clang, &zig] {
            let host = resolve(parse("this-computer", arch).unwrap(), arch, cc).unwrap();
            let (have, named) = probe(cc, &[flag(arch, &host.cpu, cc.len() > 1)]).unwrap();
            let (native, _) = probe(cc, &[flag(arch, "native", cc.len() > 1)]).unwrap();
            assert_eq!(named.as_deref(), Some(host.cpu.as_str()), "{cc:?}");
            assert_eq!(isa_gap(&have, &native), Vec::<&String>::new(), "{cc:?}");
        }
        if arch == Arch::X86_64 {
            let v3 = resolve(parse("modern-pc", arch).unwrap(), arch, &zig).unwrap();
            assert_eq!(v3.flags(&zig), ["-mcpu=x86_64_v3"]);
            assert!(v3.has("avx2") && v3.has("fma") && !v3.has("avx512f"));
            let any = resolve(parse("any-pc", arch).unwrap(), arch, &clang).unwrap();
            assert_eq!(any.features, ["cx16"]);
        }
    }

    /// The macros `native` defines that the named CPU does not, less the ones that are not instruction
    /// sets: `-march=native` reads the CPU's CET shadow stack bit (`__SHSTK__`), which no CPU's name
    /// carries and which changes no instruction the lifted code can use.
    fn isa_gap<'a>(have: &'a BTreeSet<String>, native: &'a BTreeSet<String>) -> Vec<&'a String> {
        const NOT_AN_EXTENSION: &[&str] = &["__SHSTK__"];
        native
            .difference(have)
            .filter(|m| !NOT_AN_EXTENSION.contains(&m.as_str()))
            .collect()
    }

    #[test]
    fn the_shadow_stack_bit_is_not_an_extension_the_name_must_carry() {
        let set = |v: &[&str]| v.iter().map(|m| (*m).to_string()).collect::<BTreeSet<_>>();
        let named = set(&["__AVX2__", "__BMI2__"]);
        assert!(isa_gap(&named, &set(&["__AVX2__", "__BMI2__", "__SHSTK__"])).is_empty());
        assert_eq!(
            isa_gap(
                &named,
                &set(&["__AVX2__", "__BMI2__", "__AVX512F__", "__SHSTK__"])
            ),
            [&"__AVX512F__".to_string()]
        );
    }

    fn scratch(tag: &str) -> std::path::PathBuf {
        let d = std::env::temp_dir().join(format!("relift-cpu-{tag}-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(&d).unwrap();
        d
    }

    fn zen4() -> Target {
        Target {
            arch: Arch::X86_64,
            parsed: parse("znver4", Arch::X86_64).unwrap(),
            cpu: "znver4".into(),
            features: Vec::new(),
            unchecked: Vec::new(),
        }
    }

    #[cfg(unix)]
    fn fake_compiler(dir: &Path, body: &str) -> Vec<String> {
        let cc = dir.join("cc");
        let log = dir.join("calls");
        relift_cache::write_if_changed(
            &dir.join("cc.sh"),
            format!(
                "#!/bin/sh\necho \"$*\" >> '{}'\ncase \" $* \" in *\" --version \"*) echo 'fake cc 23.1.1'; exit 0;; esac\n{body}\n",
                log.display()
            )
            .as_bytes(),
        )
        .unwrap();
        // Another test's fork can inherit the script's writer until exec,
        // making a direct exec fail with ETXTBSY. Have a stable launcher read
        // it via sh; passing [sh, script] as cc would select Zig's flags.
        let launcher = Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/fake-cc.sh");
        std::os::unix::fs::symlink(launcher, &cc).unwrap();
        vec![cc.display().to_string()]
    }

    #[cfg(unix)]
    #[test]
    fn resolving_a_cpu_reads_baseline_macros_without_resolving_its_name() {
        let dir = scratch("baseline-macros");
        let cc = fake_compiler(
            &dir,
            r#"case " $* " in
*" -dM "*)
    case " $* " in *" -march=x86-64 "*) echo '#define __SSE2__ 1';;
    *) printf '#define __SSE2__ 1\n#define __AVX2__ 1\n';; esac;;
*" -### "*) echo '"-target-cpu" "znver4"' >&2;;
esac"#,
        );
        let resolved = resolve(parse("znver4", Arch::X86_64).unwrap(), Arch::X86_64, &cc)
            .expect("the target resolves");
        assert_eq!(resolved.cpu, "znver4");
        assert_eq!(resolved.features, ["avx2"]);
        assert!(resolved.unchecked.is_empty());
        let calls = std::fs::read_to_string(dir.join("calls")).unwrap();
        assert_eq!(calls.lines().count(), 3, "{calls}");
        assert!(
            calls
                .lines()
                .any(|line| { line.contains("-march=x86-64") && line.contains("-dM") }),
            "{calls}"
        );
        assert!(
            !calls
                .lines()
                .any(|line| { line.contains("-march=x86-64") && line.contains("-###") }),
            "{calls}"
        );
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[cfg(unix)]
    fn probe_runs(dir: &Path) -> usize {
        std::fs::read_to_string(dir.join("calls"))
            .unwrap_or_default()
            .lines()
            .filter(|l| l.contains(" -c "))
            .count()
    }

    #[cfg(unix)]
    #[test]
    fn a_compiler_that_crashes_on_wide_vectors_gets_256_bit_vectors_once_per_identity() {
        let dir = scratch("probe-crash");
        let cc = fake_compiler(
            &dir,
            "case \" $* \" in *\" -mprefer-vector-width=256 \"*) exit 0;; esac\nkill -SEGV $$",
        );
        let cache = dir.join("cache");
        let (flags, note) = zen4().build_flags(&cc, &cache).unwrap();
        assert_eq!(flags, ["-march=znver4", NARROW_VECTORS]);
        let note = note.expect("the build says why");
        assert!(
            note.contains("fake cc 23.1.1")
                && note.contains("znver4")
                && note.contains(NARROW_VECTORS),
            "{note}"
        );
        assert_eq!(
            probe_runs(&dir),
            2,
            "the probe, then the probe with 256-bit vectors"
        );
        let calls = std::fs::read_to_string(dir.join("calls")).unwrap();
        assert!(calls.contains("-march=znver4 -mcx16"), "{calls}");
        let again = zen4().build_flags(&cc, &cache).unwrap();
        assert_eq!(again.0, flags);
        assert_eq!(
            probe_runs(&dir),
            2,
            "the second build reads the kept answer"
        );
        let other = Target {
            parsed: parse("x86-64-v4", Arch::X86_64).unwrap(),
            cpu: "x86-64-v4".into(),
            ..zen4()
        };
        other.build_flags(&cc, &cache).unwrap();
        assert_eq!(probe_runs(&dir), 4, "other flags probe again");
    }

    #[cfg(unix)]
    #[test]
    fn a_native_build_names_the_cpu_it_resolved_to() {
        let dir = scratch("native-tag");
        let cc = fake_compiler(&dir, "exit 0");
        let native = |cpu: &str, features: &[&str]| Target {
            parsed: parse("native", Arch::X86_64).unwrap(),
            cpu: cpu.into(),
            features: features.iter().map(|s| (*s).to_string()).collect(),
            ..zen4()
        };
        let flags = |t: Target| t.build_flags(&cc, &dir.join("cache")).unwrap().0;
        let zen = flags(native("znver4", &["avx2", "avx512f"]));
        assert_eq!(zen[0], "-march=native");
        assert!(zen[1].starts_with("-DRL_NATIVE_CPU=znver4_"), "{zen:?}");
        assert_ne!(
            zen,
            flags(native("znver4", &["avx2"])),
            "other extensions, other flags"
        );
        assert_ne!(
            zen,
            flags(native("skylake", &["avx2", "avx512f"])),
            "other CPU, other flags"
        );
        assert_eq!(zen, flags(native("znver4", &["avx2", "avx512f"])));
        assert_eq!(flags(zen4()), ["-march=znver4"], "a named CPU gets no tag");
    }

    #[cfg(unix)]
    #[test]
    fn a_compiler_that_compiles_the_probe_or_fails_both_ways_keeps_the_flags() {
        let dir = scratch("probe-fine");
        let cc = fake_compiler(&dir, "exit 0");
        let (flags, note) = zen4().build_flags(&cc, &dir.join("cache")).unwrap();
        assert_eq!(
            (flags.as_slice(), note),
            (["-march=znver4".to_string()].as_slice(), None)
        );
        let dir = scratch("probe-broken");
        let cc = fake_compiler(&dir, "exit 1");
        let (flags, note) = zen4().build_flags(&cc, &dir.join("cache")).unwrap();
        assert_eq!(
            (flags.as_slice(), note),
            (["-march=znver4".to_string()].as_slice(), None)
        );
        zen4().build_flags(&cc, &dir.join("cache")).unwrap();
        assert_eq!(
            probe_runs(&dir),
            4,
            "an answer that says nothing is not kept"
        );
        let arm = Target {
            arch: Arch::Aarch64,
            ..zen4()
        };
        let before = probe_runs(&dir);
        arm.build_flags(&cc, &dir.join("cache")).unwrap();
        assert_eq!(probe_runs(&dir), before, "arm64 builds do not probe");
    }

    #[test]
    fn the_flags_for_zen_4_compile_the_probe_with_this_computers_clang() {
        let Some(clang) = relift_build::find_tool("clang") else {
            relift_build::skip_test("needs clang");
            return;
        };
        if Arch::host() != Some(Arch::X86_64) {
            eprintln!("not run: needs an x86-64 host");
            return;
        }
        let dir = scratch("probe-clang");
        let cc = vec![clang.display().to_string()];
        let (flags, _) = zen4().build_flags(&cc, &dir.join("cache")).unwrap();
        let src = dir.join("probe.c");
        relift_cache::write_if_changed(&src, WIDE_VECTOR_PROBE.as_bytes()).unwrap();
        let out = relift_proc::command(&cc[0])
            .args(&flags)
            .args(["-mcx16", "-std=c11", "-O2", "-c"])
            .arg(&src)
            .arg("-o")
            .arg(dir.join("probe.o"))
            .output()
            .unwrap();
        assert!(
            out.status.success(),
            "{flags:?}: {}",
            String::from_utf8_lossy(&out.stderr)
        );
    }

    #[test]
    fn the_check_compiles_for_the_baseline() {
        let Some(arch) = Arch::host() else { return };
        for zig in [false, true] {
            let target = flag(arch, "native", zig);
            let flags = ["-O2".to_string(), target.clone(), "-mcx16".into()];
            let cpu = [target];
            let baseline = match (arch, zig) {
                (Arch::X86_64, true) => "-mcpu=x86_64",
                (Arch::X86_64, false) => "-march=x86-64",
                (Arch::Aarch64, _) => "-mcpu=generic",
            };
            assert_eq!(
                check_flags(&flags, &cpu, true),
                ["-O2", baseline, "-DRL_CPU_CHECK"]
            );
            assert_eq!(check_flags(&flags, &cpu, false), ["-O2", baseline]);
        }
        assert!(is_check_source(Path::new("/r/runtime/core/cpucheck.c")));
        assert!(!is_check_source(Path::new("/r/runtime/core/crash.c")));
    }

    #[test]
    fn a_build_without_cpu_keeps_the_projects_target() {
        let d = std::env::temp_dir().join(format!("relift-sticky-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        let (c, n) = sticky(&d, "modern-pc", true).unwrap();
        assert_eq!((c.as_str(), n), ("modern-pc", None));
        let (c, n) = sticky(&d, THIS_COMPUTER, false).unwrap();
        assert_eq!(
            (c.as_str(), n),
            ("modern-pc", None),
            "omitted --cpu keeps it"
        );
        let (c, n) = sticky(&d, "any-pc", true).unwrap();
        assert_eq!(c, "any-pc");
        assert!(n.unwrap().contains("was modern-pc"));
        let (c, _) = sticky(&d, THIS_COMPUTER, true).unwrap();
        assert_eq!(c, THIS_COMPUTER, "an explicit default resets it");
        let _ = std::fs::remove_dir_all(&d);
    }

    #[test]
    fn an_inferred_cpu_and_its_compiler_name_do_not_signal_a_rebuild() {
        let d = scratch("sticky-alias");
        let (flag, cpu, changed) = match Arch::host().unwrap() {
            Arch::X86_64 => ("-march=x86-64", "x86-64", "modern-pc"),
            Arch::Aarch64 => ("-mcpu=generic", "generic", "apple-silicon"),
        };
        let ninja = format!("  flags = {flag}\n");
        relift_cache::write_if_changed(&d.join("build.ninja"), ninja.as_bytes()).unwrap();
        assert_eq!(sticky(&d, cpu, true).unwrap(), (cpu.into(), None));
        assert_eq!(std::fs::read_to_string(d.join("cpu")).unwrap().trim(), cpu);
        let (_, note) = sticky(&d, changed, true).unwrap();
        assert_eq!(
            note.unwrap(),
            format!("cpu: {changed} (was {cpu}): the compiled objects are rebuilt")
        );
        let _ = std::fs::remove_dir_all(&d);
    }

    #[test]
    fn a_project_without_a_cpu_file_keeps_the_target_its_build_used() {
        let d = std::env::temp_dir().join(format!("relift-infer-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(&d).unwrap();
        // The build's flag names the target in the host architecture's terms, as sticky reads it.
        let (key, flag) = match Arch::host().unwrap() {
            Arch::X86_64 => ("modern-pc", "-march=x86-64-v3 -mcx16"),
            Arch::Aarch64 => ("apple-silicon", "-mcpu=apple-m1"),
        };
        relift_cache::write_if_changed(
            &d.join("build.ninja"),
            format!("build a.o: cc a.c\n  flags = -std=c11 -Os {flag}\n").as_bytes(),
        )
        .unwrap();
        let (c, n) = sticky(&d, THIS_COMPUTER, false).unwrap();
        assert_eq!((c.as_str(), n), (key, None));
        assert_eq!(std::fs::read_to_string(d.join("cpu")).unwrap().trim(), key);
        assert_eq!(
            infer(
                "x\n  flags = -march=znver4 -DRL_NATIVE_CPU=znver4_ab",
                Arch::X86_64
            )
            .as_deref(),
            Some(THIS_COMPUTER)
        );
        let _ = std::fs::remove_dir_all(&d);
    }
}
