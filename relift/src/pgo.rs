//! Profile-guided optimization of a release build: `relift build
//! --profile-generate` makes a program that counts how often each branch
//! and function of the lifted code and the runtime runs, and `relift build
//! --profile-use FILE` (or the setting `build.profile`) compiles them again
//! with those counts, so the compiler lays out, inlines and unrolls for the
//! paths the game takes. The counts change only where code goes, never
//! what it computes: every other flag stays, so the program's output is the
//! same.
//!
//! The compile commands carry the merged profile by a path named after its
//! content (`profile/<hash>.profdata` in the build folder), so a new profile
//! compiles every file again and the same profile reuses every object.

use std::path::{Path, PathBuf};

use crate::import::BoxError;
use crate::settings::Settings;

/// The folder of the build that holds the profiles: the merged one the
/// compiles read and, by default, the raw ones an instrumented program
/// writes.
pub const PROFILE_DIR: &str = "profile";

pub use relift_build::RAW_NAME;

/// The define of the runtime's compiles in an instrumented build, which
/// makes the runtime name the default raw profile ([`RAW_NAME`]) at start
/// and write it at every exit, also the exits that skip `atexit`.
pub const GENERATE_DEFINE: &str = "-DRL_PROFILE_GENERATE";

/// The first eight bytes of a raw profile (64-bit), as the profile runtime
/// writes them.
const RAW_MAGIC: [u8; 8] = *b"\x81rforpl\xff";

/// The first eight bytes of an indexed profile, as `llvm-profdata merge`
/// writes it.
const INDEXED_MAGIC: [u8; 8] = *b"\xfflprofi\x81";
const ZIG_PROFILE_RUNTIME_SHA256: [u8; 32] = [
    0x0c, 0xd4, 0x60, 0xf7, 0x2d, 0xce, 0x07, 0xce, 0x8a, 0x40, 0xac, 0x3b, 0xec, 0xf4, 0xc0, 0xf9,
    0x60, 0x0f, 0x21, 0x46, 0xe7, 0x25, 0x5d, 0x98, 0x2a, 0x5d, 0xa7, 0xff, 0x84, 0x5a, 0xc5, 0xeb,
];

/// The flags of compiles that count: atomic counters, since guest threads
/// run in parallel, and no value profiling (indirect call targets), which
/// lifted code's dispatch would fill with noise.
const GENERATE: [&str; 4] = [
    "-fprofile-instr-generate",
    "-fprofile-update=atomic",
    "-mllvm",
    "-disable-vp=true",
];

/// What a build does with profiles.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Pgo {
    /// No profile.
    Off,
    /// An instrumented program that writes a raw profile at exit.
    Generate(Option<PathBuf>),
    /// Compiles with the merged profile at this path, named after its
    /// content.
    Use(PathBuf),
}

/// What kind of profile a file is, by its first bytes.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    /// A raw profile an instrumented program wrote.
    Raw,
    /// A merged, indexed profile.
    Indexed,
}

/// The kind of the profile `bytes` starts with.
#[must_use]
pub fn kind(bytes: &[u8]) -> Option<Kind> {
    match bytes.get(..8)? {
        b if b == RAW_MAGIC => Some(Kind::Raw),
        b if b == INDEXED_MAGIC => Some(Kind::Indexed),
        _ => None,
    }
}

/// The profile files `input` names: the file itself, or every `.profraw`
/// and `.profdata` file in the folder, sorted.
///
/// # Errors
///
/// The path cannot be read, or a folder holds no profile.
pub fn inputs(input: &Path) -> Result<Vec<PathBuf>, BoxError> {
    if !input.is_dir() {
        std::fs::metadata(input).map_err(|e| format!("profile {}: {e}", input.display()))?;
        return Ok(vec![input.to_path_buf()]);
    }
    let mut v: Vec<PathBuf> = std::fs::read_dir(input)
        .map_err(|e| format!("profile {}: {e}", input.display()))?
        .filter_map(|e| e.ok().map(|e| e.path()))
        .filter(|p| {
            p.extension()
                .is_some_and(|x| x == "profraw" || x == "profdata")
        })
        .collect();
    v.sort();
    if v.is_empty() {
        return Err(format!(
            "profile {}: the folder holds no .profraw or .profdata file",
            input.display()
        )
        .into());
    }
    Ok(v)
}

/// The name of the merged profile with content `bytes`: the first 16 hex
/// digits of its SHA-256.
#[must_use]
pub fn content_name(bytes: &[u8]) -> String {
    let hex: String = relift_switch_formats::sha256(bytes)[..8]
        .iter()
        .map(|b| format!("{b:02x}"))
        .collect();
    format!("{hex}.profdata")
}

pub(crate) fn profile_tool_available(settings: &Settings) -> Option<bool> {
    if settings.build.profile_generate {
        let cc = crate::build::release_compiler(settings).ok()?;
        return (zig(&cc) && zig_pgo_host()).then(|| zig_runtime(settings, &cc).is_ok());
    }
    let profile = &settings.build.profile;
    if profile.as_os_str().is_empty() {
        return None;
    }
    let files = inputs(profile).ok()?;
    if let [one] = files.as_slice()
        && kind(&read_head(one).ok()?) == Some(Kind::Indexed)
    {
        return None;
    }
    let cc = crate::build::release_compiler(settings).ok()?;
    Some(profdata_tool(settings, &cc).is_some_and(|p| p.is_file()))
}

/// The `llvm-profdata` a build merges with: `toolchain.llvm-profdata`,
/// else the one beside the C compiler (the same LLVM, whose raw format
/// matches), else the one on `PATH`.
fn profdata_tool(settings: &Settings, cc: &[String]) -> Option<PathBuf> {
    let set = &settings.toolchain.llvm_profdata;
    if !set.as_os_str().is_empty() {
        return Some(set.clone());
    }
    if zig(cc) {
        return crate::build::tool(Path::new(""), "llvm-profdata");
    }
    let name = format!("llvm-profdata{}", std::env::consts::EXE_SUFFIX);
    cc.first()
        .map(Path::new)
        .and_then(Path::parent)
        .map(|d| d.join(&name))
        .filter(|p| p.is_file())
        .or_else(|| crate::build::tool(Path::new(""), "llvm-profdata"))
}

/// The text of `llvm-profdata show --all-functions --counts` for the merged
/// profile `path`: every function with its counters.
///
/// # Errors
///
/// No `llvm-profdata`, or it fails on the file.
pub fn show_counts(settings: &Settings, path: &Path) -> Result<String, BoxError> {
    let cc = crate::build::c_compiler(&settings.toolchain).unwrap_or_default();
    let tool = profdata_tool(settings, &cc)
        .ok_or("no llvm-profdata to read the profile's counts with: set toolchain.llvm-profdata")?;
    let out = relift_proc::command(&tool)
        .args(["show", "--all-functions", "--counts"])
        .arg(path)
        .output()
        .map_err(|e| format!("{}: {e}", tool.display()))?;
    if !out.status.success() {
        return Err(format!(
            "{} show {} failed ({}): {}",
            tool.display(),
            path.display(),
            out.status,
            String::from_utf8_lossy(&out.stderr).trim()
        )
        .into());
    }
    Ok(String::from_utf8_lossy(&out.stdout).into_owned())
}

fn zig(cc: &[String]) -> bool {
    cc.get(1).is_some_and(|a| a == "cc")
}

fn zig_pgo_host() -> bool {
    cfg!(all(
        target_os = "linux",
        target_arch = "x86_64",
        target_env = "gnu"
    ))
}

fn zig_runtime(settings: &Settings, cc: &[String]) -> Result<PathBuf, BoxError> {
    if !zig_pgo_host() {
        return Err(
            "Zig profile builds are supported only on Linux x86-64 GNU; set toolchain.clang".into(),
        );
    }
    let profiler = profdata_tool(settings, cc)
        .filter(|p| p.is_file())
        .and_then(|p| std::path::absolute(p).ok());
    if let Some(runtime) = profiler.and_then(|p| {
        let path = p.parent()?.join("libclang_rt.profile.a");
        let meta = path.symlink_metadata().ok()?;
        if !meta.is_file() || meta.len() != 167_082 {
            return None;
        }
        let bytes = std::fs::read(&path).ok()?;
        (relift_switch_formats::sha256(&bytes) == ZIG_PROFILE_RUNTIME_SHA256).then_some(path)
    }) {
        return Ok(runtime);
    }
    Err("no supported Zig profile runtime: install the managed llvm-profdata 21.1.8 component with libclang_rt.profile.a, or set toolchain.clang".into())
}

/// Whether a release build requested LLVM instrumentation or a profile.
#[must_use]
pub fn requested(settings: &Settings) -> bool {
    settings.build.profile_generate || !settings.build.profile.as_os_str().is_empty()
}

/// Reject unsupported requests before SDK lookup, import or compiler work.
///
/// # Errors
/// Profile settings conflict, the guest/target is unsupported, or the host
/// compiler is not clang.
pub fn preflight(settings: &Settings, targets: &[String], dev: bool) -> Result<(), BoxError> {
    if !requested(settings) && settings.build.hot.as_os_str().is_empty() {
        return Ok(());
    }
    if targets == ["wasm32-wasip1"] {
        return Err("profile builds are not available for wasm32-wasip1".into());
    }
    let guest = crate::guests::of_project()?;
    if !guest.a64_tuning {
        return Err(format!(
            "profile builds are for Switch projects, not {} projects",
            guest.label
        )
        .into());
    }
    if !requested(settings) {
        return Ok(());
    }
    if dev || (settings.build.profile_generate && !settings.build.profile.as_os_str().is_empty()) {
        return Err(
            "profile builds need a release build using generation or a profile, not both".into(),
        );
    }
    if targets.len() > 1 {
        return Err("profile builds take one host target".into());
    }
    let cross = targets
        .first()
        .map(|t| crate::cross::target(t))
        .transpose()?
        .flatten();
    if settings.build.profile_generate && cross.is_some() {
        return Err("--profile-generate needs a native host build".into());
    }
    if cross.is_none() {
        let cc = crate::build::release_compiler(settings)?;
        if zig(&cc) {
            if !zig_pgo_host() {
                return Err("Zig profile builds are supported only on Linux x86-64 GNU; set toolchain.clang".into());
            }
            if settings.build.profile_generate {
                zig_runtime(settings, &cc)?;
            }
        }
        let output = relift_proc::command(&cc[0])
            .args(&cc[1..])
            .arg("--version")
            .output()?;
        if !output.status.success()
            || !String::from_utf8_lossy(&output.stdout).contains("clang version")
        {
            return Err("profile builds need a clang compiler".into());
        }
        if zig(&cc) {
            let version = relift_proc::command(&cc[0]).arg("version").output()?;
            if !version.status.success()
                || version.stdout.trim_ascii() != b"0.17.1"
                || !output.stdout.starts_with(b"clang version 22.1.8\n")
            {
                return Err("Zig profile builds require Zig 0.17.1 (Clang 22.1.8); set toolchain.zig or toolchain.clang".into());
            }
        }
    }
    Ok(())
}

impl Pgo {
    /// The profile mode of a release build with `settings`, whose build
    /// folder is `out` and C compiler `cc`. A profile to use that is raw,
    /// or a folder of raw profiles, is merged with `llvm-profdata` first.
    /// The merged profile is copied to [`PROFILE_DIR`]`/<hash>.profdata`
    /// in `out`.
    ///
    /// # Errors
    ///
    /// The profile cannot be read or is not a profile, the runtime is
    /// unavailable, or the merge fails.
    pub fn prepare(settings: &Settings, out: &Path, cc: &[String]) -> Result<Pgo, BoxError> {
        let b = &settings.build;
        if !b.profile_generate && b.profile.as_os_str().is_empty() {
            return Ok(Pgo::Off);
        }
        if b.profile_generate {
            return Ok(Pgo::Generate(
                zig(cc).then(|| zig_runtime(settings, cc)).transpose()?,
            ));
        }
        let files = inputs(&b.profile)?;
        let dir = out.join(PROFILE_DIR);
        std::fs::create_dir_all(&dir)?;
        let merged = if let [one] = files.as_slice()
            && kind(&read_head(one)?) == Some(Kind::Indexed)
        {
            std::fs::read(one)?
        } else {
            for f in &files {
                if kind(&read_head(f)?).is_none() {
                    return Err(format!(
                        "profile {}: not a raw (.profraw) or merged (.profdata) profile",
                        f.display()
                    )
                    .into());
                }
            }
            let tool = profdata_tool(settings, cc).ok_or(
                "no llvm-profdata to merge the raw profile with: set toolchain.llvm-profdata, or merge it \
                 yourself (llvm-profdata merge -o FILE.profdata FILE.profraw) and give the .profdata",
            )?;
            let tmp = dir.join(format!(
                "merging-{}.profdata",
                crate::appimage_runtime::unique()
            ));
            let st = relift_proc::command(&tool)
                .arg("merge")
                .arg("-o")
                .arg(&tmp)
                .args(&files)
                .output()
                .map_err(|e| format!("{}: {e}", tool.display()))?;
            if !st.status.success() {
                return Err(format!(
                    "{} merge failed ({}): {}",
                    tool.display(),
                    st.status,
                    String::from_utf8_lossy(&st.stderr).trim()
                )
                .into());
            }
            let bytes = std::fs::read(&tmp)?;
            std::fs::remove_file(&tmp)?;
            bytes
        };
        let path = dir.join(content_name(&merged));
        relift_cache::write_if_changed(&path, &merged)?;
        Ok(Pgo::Use(path))
    }

    /// The flags every compile of the build adds.
    #[must_use]
    pub fn compile_flags(&self) -> Vec<String> {
        match self {
            Pgo::Off => Vec::new(),
            Pgo::Generate(_) => GENERATE.map(String::from).into(),
            Pgo::Use(p) => vec![format!("-fprofile-instr-use={}", p.display())],
        }
    }

    /// The flags of the runtime's and the program's compiles: those of
    /// [`Pgo::compile_flags`] and, in an instrumented build, the define
    /// that makes the runtime write the profile at exit.
    #[must_use]
    pub fn runtime_flags(&self) -> Vec<String> {
        let mut v = self.compile_flags();
        if self.is_generate() {
            v.push(GENERATE_DEFINE.into());
        }
        v
    }

    /// The flags the link adds: the profile runtime of an instrumented
    /// build.
    #[must_use]
    pub fn link_flags(&self) -> Vec<String> {
        match self {
            Pgo::Generate(Some(runtime)) => vec![
                "-Wl,-u,__llvm_profile_runtime".into(),
                runtime.display().to_string(),
            ],
            Pgo::Generate(None) => vec!["-fprofile-instr-generate".into()],
            _ => Vec::new(),
        }
    }

    pub(crate) fn link_input(&self) -> Option<&PathBuf> {
        match self {
            Pgo::Generate(runtime) => runtime.as_ref(),
            _ => None,
        }
    }

    pub(crate) fn is_generate(&self) -> bool {
        matches!(self, Pgo::Generate(_))
    }

    /// The object folder tag of the build's `tag` objects: an instrumented
    /// build keeps its own, so the plain or optimized objects stay for the
    /// next build.
    #[must_use]
    pub fn obj_tag(&self, tag: &str) -> String {
        match self {
            Pgo::Generate(_) => format!("{tag}-profile"),
            _ => tag.to_string(),
        }
    }

    /// The note of the build's compile row.
    #[must_use]
    pub fn note(&self) -> Option<String> {
        match self {
            Pgo::Off => None,
            Pgo::Generate(_) => Some("instrumented for a profile".into()),
            Pgo::Use(p) => Some(format!(
                "profile {}",
                p.file_name()
                    .map_or_else(String::new, |n| n.to_string_lossy().into_owned())
            )),
        }
    }
}

fn read_head(p: &Path) -> Result<Vec<u8>, BoxError> {
    use std::io::Read as _;
    let mut f = std::fs::File::open(p).map_err(|e| format!("profile {}: {e}", p.display()))?;
    let mut b = [0u8; 8];
    let n = f.read(&mut b)?;
    Ok(b[..n].to_vec())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_kinds_are_told_apart_by_their_first_bytes() {
        assert_eq!(kind(b"\x81rforpl\xff\x0a\0\0\0"), Some(Kind::Raw));
        assert_eq!(kind(b"\xfflprofi\x81\x0c\0\0\0"), Some(Kind::Indexed));
        assert_eq!(kind(b"not a profile"), None);
        assert_eq!(kind(b"\x81rf"), None);
    }

    #[test]
    fn the_merged_name_follows_the_content() {
        let a = content_name(b"profile one");
        assert_eq!(a, content_name(b"profile one"));
        assert_ne!(a, content_name(b"profile two"));
        assert!(a.ends_with(".profdata") && a.len() == 16 + 9, "{a}");
    }

    #[test]
    fn generate_counts_atomically_without_value_profiling() {
        let g = Pgo::Generate(None);
        let f = g.compile_flags();
        for want in [
            "-fprofile-instr-generate",
            "-fprofile-update=atomic",
            "-disable-vp=true",
        ] {
            assert!(f.iter().any(|x| x == want), "{f:?}");
        }
        assert!(
            g.runtime_flags()
                .iter()
                .any(|x| x == "-DRL_PROFILE_GENERATE")
        );
        assert_eq!(g.link_flags(), ["-fprofile-instr-generate"]);
        assert_eq!(g.obj_tag("lifted"), "lifted-profile");
    }

    #[test]
    fn use_names_the_profile_without_silencing_warnings() {
        let u = Pgo::Use(PathBuf::from("/c/profile/0123456789abcdef.profdata"));
        assert_eq!(
            u.compile_flags(),
            ["-fprofile-instr-use=/c/profile/0123456789abcdef.profdata"]
        );
        assert!(
            !u.runtime_flags()
                .iter()
                .any(|x| x == "-DRL_PROFILE_GENERATE")
        );
        assert!(u.link_flags().is_empty());
        assert_eq!(u.obj_tag("lifted"), "lifted");
        assert!(Pgo::Off.compile_flags().is_empty());
    }
}
