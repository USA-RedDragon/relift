//! The macOS shared cache and the files beside it that `--sysroot` names,
//! and the small helpers the import shares with the macOS stage. Each
//! function here moves to `guests/macos/stage` once that exists.

use std::path::{Path, PathBuf};

use relift_macos_formats::dsc::Cache;
use relift_objfile::macho;
use relift_stage::BoxError;

pub(crate) const PROGRAM_FILE: &str = "program";
pub(crate) const DYLD_FILE: &str = "dyld";
pub(crate) const FEATURE_FLAGS_FILE: &str = "featureflags.shm";

/// The shared cache and the files beside it that `--sysroot` names.
pub(crate) struct Sysroot {
    pub(crate) cache_path: PathBuf,
    pub(crate) cache: Cache,
    pub(crate) dyld: Vec<u8>,
    pub(crate) flags: Vec<u8>,
}

/// `s` as a TOML string. Moves to `guests/macos/stage`.
pub(crate) fn quote(s: &str) -> String {
    toml::Value::String(s.into()).to_string()
}

/// `b` as lowercase hex. Moves to `guests/macos/stage`.
pub(crate) fn hex(b: &[u8]) -> String {
    b.iter().map(|x| format!("{x:02x}")).collect()
}

/// The cache's main file from `--sysroot`: the file itself, or the cache
/// inside a folder (the arm64e one, else the x86_64 one). Moves to
/// `guests/macos/stage`.
pub(crate) fn cache_file(root: &Path) -> PathBuf {
    if root.is_dir() {
        let arm = root.join("dyld_shared_cache_arm64e");
        let x86 = root.join("dyld_shared_cache_x86_64");
        if !arm.is_file() && x86.is_file() {
            x86
        } else {
            arm
        }
    } else {
        root.to_path_buf()
    }
}

/// Opens the cache `--sysroot` names, with the Mac's dyld and feature
/// flags found beside it; `path` is the program, named in the errors.
/// Moves to `guests/macos/stage`.
///
/// # Errors
///
/// No cache was named or it does not read, or dyld or the feature flags
/// are missing.
pub(crate) fn open_sysroot(path: &Path, sysroot: Option<&Path>) -> Result<Sysroot, BoxError> {
    let root = sysroot.ok_or_else(|| {
        format!(
            "{}: an iOS app runs on the Mac's own system libraries: pass --sysroot with the dyld shared cache \
             (dyld_shared_cache_arm64e, or the folder holding it, copied from /System/Volumes/Preboot/Cryptexes/OS/System/Library/dyld)",
            path.display()
        )
    })?;
    let cache_path = relift_stage::canonical(cache_file(root))?;
    let cache = Cache::open(&cache_path)?;
    let dyld_path = [
        cache_path.with_file_name(DYLD_FILE),
        root.join(DYLD_FILE),
        root.join("usr/lib/dyld"),
    ]
    .into_iter()
    .find(|p| p.is_file())
    .ok_or_else(|| {
        format!(
            "{}: the Mac's /usr/lib/dyld is needed beside the shared cache (copy it as dyld into {})",
            path.display(),
            root.display()
        )
    })?;
    let dyld = std::fs::read(&dyld_path).map_err(|e| format!("{}: {e}", dyld_path.display()))?;
    let flags_path = [
        cache_path.with_file_name(FEATURE_FLAGS_FILE),
        root.join(FEATURE_FLAGS_FILE),
    ]
    .into_iter()
    .find(|p| p.is_file())
    .ok_or_else(|| {
        format!(
            "{}: the Mac's feature flags (com.apple.featureflags.shm) are needed beside the shared cache: build \
             runtime/tools/macos/shmcap.c on the Mac, run it as `shmcap {FEATURE_FLAGS_FILE}` and copy the file into {}",
            path.display(),
            root.display()
        )
    })?;
    let flags = std::fs::read(&flags_path).map_err(|e| format!("{}: {e}", flags_path.display()))?;
    Ok(Sysroot {
        cache_path,
        cache,
        dyld,
        flags,
    })
}

/// The `relift.toml` import writes: the slice it chose is recorded, so the
/// build lifts that slice. Moves to `guests/macos/stage`, which takes the
/// guest key.
pub(crate) fn project_stub(
    guest: &str,
    slice: &str,
    title: &str,
    out: &str,
    exec: &str,
    sha: &str,
) -> String {
    format!(
        "# The project file, written by relift import.\n\n[game]\nguest = \"{guest}\"\nslice = {}\ntitle = {}\nimport_dir = {}\nprogram = {}\nprogram_sha256 = \"{sha}\"\n",
        quote(slice),
        quote(title),
        quote(out),
        quote(exec),
    )
}

/// The end of the highest segment of `m`. Moves to `guests/macos/stage`.
pub(crate) fn high_end(m: &macho::MachO) -> Result<u64, String> {
    m.segment_commands.iter().try_fold(0, |high, s| {
        s.vmaddr
            .checked_add(s.vmsize)
            .map(|end| high.max(end))
            .ok_or_else(|| format!("Mach-O segment {} address range overflows", s.name))
    })
}

/// The bias that places `m` at the first megabyte boundary at or above
/// `high`. Moves to `guests/macos/stage`.
pub(crate) fn place_above(high: u64, m: &macho::MachO) -> Result<(u64, u64), String> {
    let base = high
        .div_ceil(0x10_0000)
        .checked_mul(0x10_0000)
        .ok_or("Mach-O load address alignment overflows")?;
    let bias = base
        .checked_sub(m.header_address())
        .ok_or("Mach-O preferred base exceeds the planned load address")?;
    let end = high_end(m)?
        .checked_add(bias)
        .ok_or("Mach-O relocated address range overflows")?;
    Ok((bias, end))
}
