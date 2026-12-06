//! The identity of the code that decides what an analysis or an emit makes
//! of a module: the sources of the analyzer, the lifter, the CPU and guest
//! crates they link, and the relift glue that feeds them.
//!
//! Shared by `build.rs` (which bakes the hash into the binary) and the tests
//! that prove which changes move it. A change to anything else (settings,
//! the shader translator, packaging, the runtime) leaves it alone, so the
//! caches keyed on it survive.

use std::collections::BTreeSet;
use std::fs;
use std::io;
use std::path::{Path, PathBuf};

/// Bump when the meaning of a cache entry changes without a source change.
pub const FORMAT: u32 = 1;

/// The crates whose whole folder is hashed, relative to the workspace root:
/// the transitive closure of `relift-analyze`, `relift-emit`, `relift-guest`
/// and every CPU, guest, analyzer and format crate.
pub const CRATES: &[&str] = &[
    "core/analyze",
    "core/cache",
    "core/emit",
    "core/guest",
    "core/host",
    "core/ir",
    "core/liftcache",
    "core/names",
    "core/objfile",
    "core/proc",
    "core/rtables",
    "cpus/arm32",
    "cpus/arm32/analyze",
    "cpus/arm64",
    "cpus/mips",
    "cpus/rsp",
    "cpus/sm83",
    "cpus/x86",
    "cpus/x86/rt",
    "cpus/x86/templates/32-base-0",
    "cpus/x86/templates/32-base-1",
    "cpus/x86/templates/32-base-2",
    "cpus/x86/templates/32-m0f-0",
    "cpus/x86/templates/32-m0f-1",
    "cpus/x86/templates/32-m0f-2",
    "cpus/x86/templates/32-m0f38-0",
    "cpus/x86/templates/32-m0f3a-0",
    "cpus/x86/templates/32-shared",
    "cpus/x86/templates/32-v0f-0",
    "cpus/x86/templates/32-v0f-1",
    "cpus/x86/templates/32-v0f-2",
    "cpus/x86/templates/32-v0f38-0",
    "cpus/x86/templates/32-v0f38-1",
    "cpus/x86/templates/32-v0f3a-0",
    "cpus/x86/templates/64-base-0",
    "cpus/x86/templates/64-base-1",
    "cpus/x86/templates/64-base-2",
    "cpus/x86/templates/64-base-3",
    "cpus/x86/templates/64-m0f-0",
    "cpus/x86/templates/64-m0f-1",
    "cpus/x86/templates/64-m0f-2",
    "cpus/x86/templates/64-m0f-3",
    "cpus/x86/templates/64-m0f38-0",
    "cpus/x86/templates/64-m0f3a-0",
    "cpus/x86/templates/64-shared",
    "cpus/x86/templates/64-v0f-0",
    "cpus/x86/templates/64-v0f-1",
    "cpus/x86/templates/64-v0f-2",
    "cpus/x86/templates/64-v0f38-0",
    "cpus/x86/templates/64-v0f38-1",
    "cpus/x86/templates/64-v0f3a-0",
    "cpus/z80",
    "guests/gb/analyze",
    "guests/gb/formats",
    "guests/gb/guest",
    "guests/gba/analyze",
    "guests/gba/formats",
    "guests/gba/guest",
    "guests/linux/guest",
    "guests/n64/analyze",
    "guests/n64/formats",
    "guests/n64/guest",
    "guests/nds/analyze",
    "guests/nds/formats",
    "guests/nds/guest",
    "guests/sms/formats",
    "guests/sms/guest",
    "guests/switch/formats",
    "guests/switch/guest",
];

/// Folders of the `relift` crate itself that shape what is lifted.
pub const GLUE: &[&str] = &["relift/src/a64", "relift/src/mods"];

/// Single files of the `relift` crate that shape what is lifted: the cold
/// superset's discovery.
pub const GLUE_FILES: &[&str] = &["relift/src/total.rs"];

fn skip(rel: &str) -> bool {
    rel.split('/')
        .any(|c| matches!(c, "target" | "tests" | "benches" | ".git"))
        || Path::new(rel).extension().is_some_and(|e| e == "md")
}

fn walk(
    root: &Path,
    dir: &Path,
    out: &mut BTreeSet<PathBuf>,
    nested: &BTreeSet<PathBuf>,
) -> io::Result<()> {
    for e in fs::read_dir(dir)? {
        let e = e?;
        let p = e.path();
        let rel = p
            .strip_prefix(root)
            .unwrap_or(&p)
            .to_string_lossy()
            .replace('\\', "/");
        if skip(&rel) {
            continue;
        }
        if e.file_type()?.is_dir() {
            if p.join("Cargo.toml").exists() && !nested.contains(&p) {
                continue;
            }
            walk(root, &p, out, nested)?;
        } else {
            out.insert(p);
        }
    }
    Ok(())
}

/// The files [`hash`] reads under the workspace `root`, sorted.
///
/// # Errors
///
/// A listed folder cannot be read.
pub fn files(root: &Path) -> io::Result<Vec<PathBuf>> {
    let listed: BTreeSet<PathBuf> = CRATES.iter().chain(GLUE).map(|c| root.join(c)).collect();
    let mut out = BTreeSet::new();
    for c in &listed {
        walk(root, c, &mut out, &listed)?;
    }
    out.extend(GLUE_FILES.iter().map(|f| root.join(f)));
    Ok(out.into_iter().collect())
}

/// The SHA-256 of [`FORMAT`] and every file of [`files`], by relative name
/// and content.
///
/// # Errors
///
/// A listed folder or file cannot be read.
pub fn hash(root: &Path) -> io::Result<[u8; 32]> {
    use sha2::{Digest as _, Sha256};
    let mut h = Sha256::new();
    h.update(FORMAT.to_le_bytes());
    for f in files(root)? {
        let rel = f
            .strip_prefix(root)
            .unwrap_or(&f)
            .to_string_lossy()
            .replace('\\', "/");
        h.update((rel.len() as u64).to_le_bytes());
        h.update(rel.as_bytes());
        let b = fs::read(&f)?;
        h.update((b.len() as u64).to_le_bytes());
        h.update(&b);
    }
    Ok(h.finalize().into())
}
