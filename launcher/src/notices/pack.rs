//! Validate the installed LLVM pack namespace before opening any notice.
use serde::Deserialize;
use sha2::{Digest, Sha256};
use std::collections::HashMap;

#[derive(Deserialize)]
pub(super) struct Manifest {
    pub version: String,
    pub sysroot: String,
    pub files: Vec<Entry>,
}

#[derive(Deserialize, PartialEq, Eq)]
pub(super) struct Entry {
    pub path: String,
    pub size: u64,
    pub sha256: String,
}

pub(super) fn digest(bytes: &[u8]) -> String {
    Sha256::digest(bytes)
        .iter()
        .map(|b| format!("{b:02x}"))
        .collect()
}

fn safe(path: &str) -> bool {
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

pub(super) fn parse_manifest(bytes: &[u8], version: &str) -> Option<Manifest> {
    let mut manifest: Manifest = serde_json::from_slice(bytes).ok()?;
    if !safe(&manifest.version) || manifest.version != version || !safe(&manifest.sysroot) {
        return None;
    }
    let mut paths = HashMap::new();
    for entry in &manifest.files {
        if !safe(&entry.path)
            || entry.sha256.len() != 64
            || !entry
                .sha256
                .bytes()
                .all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b))
        {
            return None;
        }
        for (end, dir) in entry
            .path
            .match_indices('/')
            .map(|(i, _)| (i, true))
            .chain(std::iter::once((entry.path.len(), false)))
        {
            let path = &entry.path[..end];
            if paths
                .insert(path.to_ascii_lowercase(), (path, dir))
                .is_some_and(|old| old != (path, dir))
            {
                return None;
            }
        }
    }
    manifest.files.sort_unstable_by(|a, b| a.path.cmp(&b.path));
    if manifest
        .files
        .windows(2)
        .any(|pair| pair[0].path == pair[1].path && pair[0] != pair[1])
    {
        return None;
    }
    manifest.files.dedup();
    Some(manifest)
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;

    fn entry(path: &str) -> serde_json::Value {
        json!({ "path": path, "size": 10, "sha256": digest(b"test bytes") })
    }

    fn run(files: &[serde_json::Value]) -> Option<Manifest> {
        let version = "22.1.8-r1";
        parse_manifest(
            &serde_json::to_vec(&json!({"version": version, "sysroot": "sysroot", "files": files}))
                .unwrap(),
            version,
        )
    }

    #[test]
    fn checks_even_entries_that_are_not_notices() {
        let license = entry("LICENSE");
        assert!(run(&[license.clone(), entry("lib/../clang.wasm")]).is_none());
        assert!(run(&[
            license.clone(),
            entry("lib/tool.wasm"),
            entry("Lib/other.wasm")
        ])
        .is_none());
        assert!(run(&[license.clone(), entry("lib"), entry("lib/tool.wasm")]).is_none());
        let mut conflict = license.clone();
        conflict["size"] = json!(11);
        assert!(run(&[license.clone(), conflict]).is_none());
        assert_eq!(run(&[license.clone(), license]).unwrap().files.len(), 1);
    }
}
