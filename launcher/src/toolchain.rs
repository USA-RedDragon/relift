//! The browser build toolchain: clang, wasm-ld and the wasm32-wasip1 sysroot,
//! compiled to wasm and published as one pack on our own GitHub Releases.
//! A pack is a tar of files plus `manifest.json` listing each file's size and
//! sha256. Installing verifies every file against the manifest before anything
//! is published into the cache, and the cache is read back through [`Files`].

use crate::platform::Files;
use serde::Deserialize;
use sha2::{Digest, Sha256};
use std::io::Read;
use std::path::{Path, PathBuf};

/// The pack's single top-level folder, stripped on unpack.
const ROOT: &str = "relift-llvm-wasm/";

/// `manifest.json` as the pack builder writes it.
#[derive(Clone, Debug, Deserialize, PartialEq, Eq)]
pub struct Manifest {
    pub version: String,
    /// The target the pack compiles for, e.g. `wasm32-wasip1`.
    pub target: String,
    pub files: Vec<Entry>,
    /// Which file is which tool.
    pub clang: String,
    pub wasm_ld: String,
    /// A folder of the pack.
    pub sysroot: String,
    /// A folder of the pack (clang's compiler-rt headers and libraries).
    pub resource_dir: String,
}

#[derive(Clone, Debug, Deserialize, PartialEq, Eq)]
pub struct Entry {
    pub path: String,
    pub size: u64,
    pub sha256: String,
}

#[derive(Debug, PartialEq, Eq)]
pub enum Error {
    BadManifest(String),
    Missing(String),
    Mismatch(String),
    Unsafe(String),
    Io(String),
}

impl std::fmt::Display for Error {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Self::BadManifest(e) => write!(f, "The toolchain manifest is unreadable: {e}"),
            Self::Missing(p) => write!(f, "The toolchain pack lacks {p}."),
            Self::Mismatch(p) => write!(f, "{p} does not match the toolchain manifest."),
            Self::Unsafe(p) => write!(f, "The toolchain pack names an unsafe path: {p}."),
            Self::Io(e) => write!(f, "Could not store the toolchain: {e}"),
        }
    }
}

fn safe(path: &str) -> bool {
    // Validate the spelling before Path or a URL has an opportunity to normalize it.
    path.len() <= 4096
        && path.split('/').all(|part| {
            !part.is_empty()
                && part.len() <= 255
                && !part.ends_with('.')
                && part
                    .bytes()
                    .all(|b| b.is_ascii_alphanumeric() || b"_.+-".contains(&b))
        })
}

/// Validate the whole namespace before a consumer selects a subset of entries.
pub(crate) fn validate_entries(files: &mut Vec<Entry>) -> Result<(), Error> {
    let mut paths = std::collections::HashMap::new();
    for entry in files.iter() {
        if !safe(&entry.path) {
            return Err(Error::Unsafe(entry.path.clone()));
        }
        if entry.sha256.len() != 64
            || !entry
                .sha256
                .bytes()
                .all(|b| b.is_ascii_digit() || matches!(b, b'a'..=b'f'))
        {
            return Err(Error::BadManifest(format!(
                "invalid SHA-256 for {}",
                entry.path
            )));
        }
        // Prefixes must agree too: `lib/a` and `Lib/b` address the same
        // directory on some native filesystems, but not over HTTP.
        for (end, dir) in entry
            .path
            .match_indices('/')
            .map(|(i, _)| (i, true))
            .chain(std::iter::once((entry.path.len(), false)))
        {
            let path = &entry.path[..end];
            if let Some((other, other_dir)) = paths.insert(path.to_ascii_lowercase(), (path, dir)) {
                if (path, dir) != (other, other_dir) {
                    return Err(Error::BadManifest(format!(
                        "conflicting paths {other} and {path}"
                    )));
                }
            }
        }
    }
    files.sort_unstable_by(|a, b| a.path.cmp(&b.path));
    for pair in files.windows(2) {
        if pair[0].path == pair[1].path && pair[0] != pair[1] {
            return Err(Error::BadManifest(format!(
                "conflicting entries for {}",
                pair[0].path
            )));
        }
    }
    files.dedup();
    Ok(())
}

/// Reads and checks `manifest.json` before its entries are used to open files.
pub fn parse_manifest(bytes: &[u8]) -> Result<Manifest, Error> {
    let mut manifest: Manifest =
        serde_json::from_slice(bytes).map_err(|e| Error::BadManifest(e.to_string()))?;
    if !safe(&manifest.version) || manifest.version.contains('/') {
        return Err(Error::Unsafe(manifest.version));
    }
    validate_entries(&mut manifest.files)?;
    for tool in [&manifest.clang, &manifest.wasm_ld] {
        if !manifest.files.iter().any(|f| &f.path == tool) {
            return Err(Error::Missing(tool.clone()));
        }
    }
    for folder in [&manifest.sysroot, &manifest.resource_dir] {
        let inside = format!("{folder}/");
        if !safe(folder) || !manifest.files.iter().any(|f| f.path.starts_with(&inside)) {
            return Err(Error::Missing(folder.clone()));
        }
    }
    Ok(manifest)
}

fn unpack(tar_bytes: &[u8]) -> Result<Vec<(String, Vec<u8>)>, Error> {
    let mut out = Vec::new();
    let mut archive = tar::Archive::new(tar_bytes);
    for entry in archive.entries().map_err(|e| Error::Io(e.to_string()))? {
        let mut entry = entry.map_err(|e| Error::Io(e.to_string()))?;
        if !entry.header().entry_type().is_file() {
            continue;
        }
        let full = entry
            .path()
            .map_err(|e| Error::Io(e.to_string()))?
            .to_string_lossy()
            .into_owned();
        let name = full
            .strip_prefix(ROOT)
            .map_or(full.as_str(), |rest| rest)
            .to_owned();
        let mut bytes = Vec::new();
        entry
            .read_to_end(&mut bytes)
            .map_err(|e| Error::Io(e.to_string()))?;
        out.push((name, bytes));
    }
    Ok(out)
}

pub(crate) fn hex(bytes: &[u8]) -> String {
    Sha256::digest(bytes)
        .iter()
        .map(|b| format!("{b:02x}"))
        .collect()
}

/// Where a verified pack lives in the cache.
pub fn cache_dir(version: &str) -> PathBuf {
    Path::new("toolchain").join(version)
}

/// Verifies `pack` (an uncompressed tar) and publishes it under
/// `toolchain/<version>/`. Nothing is written unless every file verifies.
pub fn install(files: &dyn Files, pack: &[u8]) -> Result<Manifest, Error> {
    let entries = unpack(pack)?;
    let find = |name: &str| entries.iter().find(|(n, _)| n == name).map(|(_, b)| b);
    let manifest =
        parse_manifest(find("manifest.json").ok_or(Error::Missing("manifest.json".into()))?)?;
    for entry in &manifest.files {
        let bytes = find(&entry.path).ok_or_else(|| Error::Missing(entry.path.clone()))?;
        if bytes.len() as u64 != entry.size || hex(bytes) != entry.sha256 {
            return Err(Error::Mismatch(entry.path.clone()));
        }
    }
    let dir = cache_dir(&manifest.version);
    for entry in &manifest.files {
        let bytes = find(&entry.path).expect("checked above");
        files
            .write(&dir.join(&entry.path), bytes)
            .map_err(|e| Error::Io(e.to_string()))?;
    }
    files
        .write(
            &dir.join("manifest.json"),
            find("manifest.json").expect("checked above"),
        )
        .map_err(|e| Error::Io(e.to_string()))?;
    Ok(manifest)
}

/// [`install`] for the published form: a zstd-compressed tar.
pub fn install_zst(files: &dyn Files, packed: &[u8]) -> Result<Manifest, Error> {
    let tar = zstd::decode_all(packed).map_err(|e| Error::Io(e.to_string()))?;
    install(files, &tar)
}

/// The installed pack for `version`, re-verified against its manifest on read.
pub fn installed(files: &dyn Files, version: &str) -> Result<Manifest, Error> {
    let dir = cache_dir(version);
    let manifest = parse_manifest(
        &files
            .read(&dir.join("manifest.json"))
            .map_err(|_| Error::Missing("manifest.json".into()))?,
    )?;
    for entry in &manifest.files {
        let bytes = files
            .read(&dir.join(&entry.path))
            .map_err(|_| Error::Missing(entry.path.clone()))?;
        if bytes.len() as u64 != entry.size || hex(&bytes) != entry.sha256 {
            return Err(Error::Mismatch(entry.path.clone()));
        }
    }
    Ok(manifest)
}

#[cfg(test)]
mod tests;
