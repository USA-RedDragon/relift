use std::collections::BTreeSet;
use std::fs::File;
use std::io::{self, Read as _};
use std::path::{Path, PathBuf};

use relift_stage::BoxError;
use serde::{Deserialize, Serialize};
use sha2::{Digest as _, Sha256};

const VERSION: u32 = 1;
pub(super) const MANIFEST: &str = "completed-c";

#[derive(Serialize, Deserialize)]
struct Entry {
    name: String,
    bytes: u64,
    hash: [u8; 32],
}

#[derive(Serialize, Deserialize)]
struct Manifest {
    version: u32,
    key: String,
    files: Vec<Entry>,
}

pub(super) struct Unit {
    pub files: Vec<PathBuf>,
    pub reused: bool,
    pub warning: Option<BoxError>,
}

fn valid_name(name: &str) -> bool {
    let Some((stem, ext)) = name.rsplit_once('.') else {
        return false;
    };
    matches!(ext, "c" | "h")
        && !stem.is_empty()
        && stem.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'_')
}

fn hash_matches(path: &Path, entry: &Entry) -> bool {
    let verify = || -> io::Result<bool> {
        let m = path.symlink_metadata()?;
        if !m.is_file() || m.len() != entry.bytes {
            return Ok(false);
        }
        let mut source = File::open(path)?.take(entry.bytes.saturating_add(1));
        let mut hash = Sha256::new();
        let mut buffer = [0; 64 * 1024];
        loop {
            let n = source.read(&mut buffer)?;
            if n == 0 {
                break;
            }
            hash.update(&buffer[..n]);
        }
        Ok(hash.finalize()[..] == entry.hash)
    };
    verify().unwrap_or(false)
}

fn read(unit: &Path, key: &str) -> Option<Vec<PathBuf>> {
    let path = unit.join(MANIFEST);
    if !path.symlink_metadata().ok()?.is_file() {
        return None;
    }
    let bytes = std::fs::read(path).ok()?;
    let (digest, body) = bytes.split_at_checked(32)?;
    if Sha256::digest(body)[..] != *digest {
        return None;
    }
    let manifest: Manifest = serde_json::from_slice(body).ok()?;
    if manifest.version != VERSION || manifest.key != key {
        return None;
    }
    let mut seen = BTreeSet::new();
    let mut sources = Vec::new();
    for entry in &manifest.files {
        if !valid_name(&entry.name) || !seen.insert(entry.name.to_ascii_lowercase()) {
            return None;
        }
        let path = unit.join(&entry.name);
        if !hash_matches(&path, entry) {
            return None;
        }
        if entry.name.ends_with(".c") {
            sources.push(path);
        }
    }
    (seen.contains("unit.c") && seen.contains(relift_emit::PRELUDE_NAME)).then_some(sources)
}

fn publish(unit: &Path, key: String, files: Vec<Entry>) -> Result<(), BoxError> {
    let body = serde_json::to_vec(&Manifest {
        version: VERSION,
        key,
        files,
    })?;
    let mut bytes = Sha256::digest(&body).to_vec();
    bytes.extend_from_slice(&body);
    write_source(&unit.join(MANIFEST), &bytes)?;
    Ok(())
}

fn write_source(path: &Path, bytes: &[u8]) -> io::Result<()> {
    match path.symlink_metadata() {
        Ok(m) if m.is_symlink() => std::fs::remove_file(path)?,
        Ok(m) if !m.is_file() => return Err(io::Error::other("not a regular output file")),
        Ok(_) => {}
        Err(e) if e.kind() == io::ErrorKind::NotFound => {}
        Err(e) => return Err(e),
    }
    relift_cache::write_if_changed(path, bytes).map(drop)
}

pub(super) fn complete(
    unit: &Path,
    key: Option<String>,
    emit: impl FnOnce(&mut dyn FnMut(relift_emit::File)),
    mut report: impl FnMut(usize),
) -> Result<Unit, BoxError> {
    if let Some(files) = key.as_deref().and_then(|key| read(unit, key)) {
        return Ok(Unit {
            files,
            reused: true,
            warning: None,
        });
    }
    let mut status = Ok(());
    let mut files = Vec::new();
    let mut entries = Vec::new();
    emit(&mut |f| {
        if status.is_err() {
            return;
        }
        let path = unit.join(&f.name);
        let bytes = f.text.as_bytes();
        status = write_source(&path, bytes);
        if status.is_err() {
            return;
        }
        if f.name.ends_with(".c") {
            files.push(path);
            report(files.len());
        }
        if key.is_some() {
            entries.push(Entry {
                name: f.name,
                bytes: bytes.len() as u64,
                hash: Sha256::digest(bytes).into(),
            });
        }
    });
    status?;
    let warning = key.and_then(|key| publish(unit, key, entries).err());
    Ok(Unit {
        files,
        reused: false,
        warning,
    })
}
