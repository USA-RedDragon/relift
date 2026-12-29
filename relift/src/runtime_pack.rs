//! The runtime source tree packed into the binary: `relift/build.rs` packs
//! the C runtime and its run-time code engine dependencies with [`pack`].
//! [`unpack`] writes the pack under the cache when the source checkout is
//! absent, preserving their relative paths.
//!
//! The pack is zstd over a list of files, each its path's length (u32 LE),
//! the path (`/`-separated, relative to the pack root), its size (u64 LE)
//! and its bytes. Skip test directories, hidden files and build output
//! during directory walks.

use std::io::{Read, Write};
use std::path::Path;

#[cfg_attr(
    not(test),
    allow(dead_code, reason = "relift/build.rs packs; the binary only unpacks")
)]
/// Whether `name`, a file or folder name under `runtime/`, goes in the pack.
pub(crate) fn kept(name: &str) -> bool {
    !name.starts_with('.') && !matches!(name, "tests" | "devtests" | "build" | "__pycache__")
}

pub(crate) fn notice_named(name: &str) -> bool {
    let lower = name.to_ascii_lowercase();
    [
        "license",
        "licence",
        "notice",
        "copying",
        "copyright",
        "patents",
    ]
    .iter()
    .any(|word| lower.contains(word))
}

pub(crate) fn native_source(path: &Path) -> bool {
    matches!(
        path.extension().and_then(|e| e.to_str()),
        Some("c" | "cpp" | "m" | "h" | "inc" | "def" | "S" | "asm")
    )
}

#[cfg_attr(
    not(test),
    allow(dead_code, reason = "used by the runtime pack writer")
)]
fn runtime_file(path: &Path) -> bool {
    let ext = path.extension().and_then(|e| e.to_str());
    path.file_name()
        .and_then(|n| n.to_str())
        .is_some_and(notice_named)
        || native_source(path)
        || (ext == Some("class") && path.starts_with("cpus/jvm/classes"))
        || matches!(
            ext,
            Some(
                "cc" | "cxx"
                    | "hh"
                    | "hpp"
                    | "hxx"
                    | "s"
                    | "glsl"
                    | "comp"
                    | "frag"
                    | "vert"
                    | "geom"
                    | "hlsl"
                    | "spvasm"
                    | "rs"
                    | "py"
                    | "sh"
                    | "pl"
                    | "js"
                    | "mjs"
                    | "html"
                    | "cmake"
                    | "am"
                    | "in"
                    | "mak"
                    | "rc"
                    | "ver"
                    | "patch"
                    | "toml"
                    | "yml"
                    | "json"
                    | "csv"
                    | "tsv"
                    | "md"
                    | "txt"
                    | "png"
                    | "svg"
                    | "ttf"
                    | "trace"
            )
        )
        || include_str!("../../runtime/source-members.txt")
            .lines()
            .any(|entry| Path::new(entry) == path)
}

#[cfg_attr(
    not(test),
    allow(dead_code, reason = "relift/build.rs packs; the binary only unpacks")
)]
fn walk(root: &Path, rel: &str, out: &mut Vec<(String, Vec<u8>)>) -> std::io::Result<()> {
    let mut entries: Vec<_> = std::fs::read_dir(root.join(rel))?.collect::<Result<_, _>>()?;
    entries.sort_by_key(std::fs::DirEntry::file_name);
    for e in entries {
        let name = e.file_name().to_string_lossy().into_owned();
        if !kept(&name) {
            continue;
        }
        let path = if rel.is_empty() {
            name
        } else {
            format!("{rel}/{name}")
        };
        let ty = e.file_type()?;
        if ty.is_dir() {
            walk(root, &path, out)?;
        } else if ty.is_file()
            && Path::new(&path)
                .strip_prefix("runtime")
                .map_or(true, runtime_file)
        {
            out.push((path.clone(), std::fs::read(root.join(&path))?));
        }
    }
    Ok(())
}

#[cfg_attr(
    not(test),
    allow(dead_code, reason = "relift/build.rs packs; the binary only unpacks")
)]
/// The pack of selected sources under `root` and generated files, in path order.
///
/// # Errors
/// When a selected file under `root` cannot be read.
pub(crate) fn pack(
    root: &Path,
    inputs: &[String],
    mut files: Vec<(String, Vec<u8>)>,
) -> std::io::Result<Vec<u8>> {
    for path in inputs {
        let input = root.join(path);
        let kind = std::fs::symlink_metadata(&input)?.file_type();
        if kind.is_dir() {
            walk(root, path, &mut files)?;
        } else if kind.is_file() {
            files.push((path.clone(), std::fs::read(input)?));
        }
    }
    files.sort_unstable_by(|a, b| a.0.cmp(&b.0));
    let mut raw = Vec::new();
    for (path, data) in &files {
        let n = u32::try_from(path.len()).map_err(std::io::Error::other)?;
        raw.extend_from_slice(&n.to_le_bytes());
        raw.extend_from_slice(path.as_bytes());
        raw.extend_from_slice(&(data.len() as u64).to_le_bytes());
        raw.extend_from_slice(data);
    }
    let mut enc = zstd::Encoder::new(Vec::new(), 10)?;
    enc.write_all(&raw)?;
    enc.finish()
}

/// The files of `pack`, as (relative path, bytes).
///
/// # Errors
/// When the pack does not decompress or a record is cut short or names a
/// path outside the folder.
pub(crate) fn files(pack: &[u8]) -> std::io::Result<Vec<(String, Vec<u8>)>> {
    let mut raw = Vec::new();
    zstd::Decoder::new(pack)?.read_to_end(&mut raw)?;
    let bad = || {
        std::io::Error::new(
            std::io::ErrorKind::InvalidData,
            "a runtime pack record is cut short",
        )
    };
    let mut out = Vec::new();
    let mut at = 0usize;
    let take = |at: &mut usize, n: usize| -> std::io::Result<&[u8]> {
        let s = raw
            .get(*at..at.checked_add(n).ok_or_else(bad)?)
            .ok_or_else(bad)?;
        *at += n;
        Ok(s)
    };
    while at < raw.len() {
        let n = u32::from_le_bytes(take(&mut at, 4)?.try_into().map_err(|_| bad())?) as usize;
        let path = String::from_utf8(take(&mut at, n)?.to_vec()).map_err(std::io::Error::other)?;
        if path
            .split('/')
            .any(|c| c.is_empty() || c == "." || c == "..")
        {
            return Err(std::io::Error::new(
                std::io::ErrorKind::InvalidData,
                format!("a runtime pack path leaves its folder: {path}"),
            ));
        }
        let size = u64::from_le_bytes(take(&mut at, 8)?.try_into().map_err(|_| bad())?);
        let data = take(
            &mut at,
            usize::try_from(size).map_err(std::io::Error::other)?,
        )?
        .to_vec();
        out.push((path, data));
    }
    Ok(out)
}

/// Writes the files of `pack` under `dst` (made fresh beside it, then
/// renamed into place, so a half-written folder is never used) unless
/// `dst` already holds them, which its `.complete` file says.
///
/// # Errors
/// When the pack is damaged or the folder cannot be written.
pub(crate) fn unpack(pack: &[u8], dst: &Path) -> std::io::Result<()> {
    if dst.join(".complete").is_file() {
        return Ok(());
    }
    let parent = dst
        .parent()
        .ok_or_else(|| std::io::Error::other("the runtime folder has no parent"))?;
    std::fs::create_dir_all(parent)?;
    let tmp = parent.join(format!(
        ".{}.{}",
        dst.file_name()
            .map(|n| n.to_string_lossy().into_owned())
            .unwrap_or_default(),
        relift_cache::process_id()
    ));
    let _ = std::fs::remove_dir_all(&tmp);
    for (path, data) in files(pack)? {
        let p = tmp.join(&path);
        if let Some(d) = p.parent() {
            std::fs::create_dir_all(d)?;
        }
        relift_cache::write_if_changed(&p, &data)?;
    }
    relift_cache::write_if_changed(&tmp.join(".complete"), b"")?;
    match std::fs::rename(&tmp, dst) {
        Ok(()) => Ok(()),
        // Another relift unpacked the same pack first.
        Err(_) if dst.join(".complete").is_file() => {
            let _ = std::fs::remove_dir_all(&tmp);
            Ok(())
        }
        Err(e) => Err(e),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn scratch(tag: &str) -> std::path::PathBuf {
        let d =
            std::env::temp_dir().join(format!("relift-runtime-pack-{tag}-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(&d).unwrap();
        d
    }

    #[test]
    fn a_pack_unpacks_to_the_same_files_without_tests_or_hidden_ones() {
        let d = scratch("roundtrip");
        let src = d.join("src");
        for (p, s) in [
            ("core/a.c", "int a;"),
            ("core/include/relift/a.h", "#pragma once"),
            ("guests/windows/callbacks.txt", "x"),
            ("core/tests/t.c", "skip"),
            ("build/host/a.o", "skip"),
            ("tools/__pycache__/a.pyc", "skip"),
            (".hidden", "skip"),
        ] {
            let f = src.join(p);
            std::fs::create_dir_all(f.parent().unwrap()).unwrap();
            relift_cache::write_if_changed(&f, s.as_bytes()).unwrap();
        }
        let pack = pack(&src, &[String::new()], Vec::new()).unwrap();
        let dst = d.join("out").join("rt");
        unpack(&pack, &dst).unwrap();
        assert_eq!(
            std::fs::read_to_string(dst.join("core/a.c")).unwrap(),
            "int a;"
        );
        assert_eq!(
            std::fs::read_to_string(dst.join("core/include/relift/a.h")).unwrap(),
            "#pragma once"
        );
        assert!(dst.join("guests/windows/callbacks.txt").is_file());
        assert!(!dst.join("core/tests").exists());
        assert!(!dst.join("build").exists());
        assert!(!dst.join("tools/__pycache__").exists());
        assert!(!dst.join(".hidden").exists());
        // A second unpack keeps the complete folder as it is.
        relift_cache::write_if_changed(&dst.join("core/a.c"), b"changed").unwrap();
        unpack(&pack, &dst).unwrap();
        assert_eq!(
            std::fs::read_to_string(dst.join("core/a.c")).unwrap(),
            "changed"
        );
        std::fs::remove_dir_all(&d).unwrap();
    }

    #[test]
    fn runtime_pack_keeps_declared_inputs_and_omits_unrelated_files() {
        let d = scratch("membership");
        let rt = d.join("runtime");
        std::fs::create_dir_all(rt.join("core")).unwrap();
        for name in [
            "core/tables.inc",
            "core/bridge.m",
            "core/private.key",
            "core/stray.o",
            "Makefile",
        ] {
            relift_cache::write_if_changed(&rt.join(name), name.as_bytes()).unwrap();
        }
        let packed = pack(&d, &["runtime".into()], Vec::new()).unwrap();
        let names: Vec<_> = files(&packed)
            .unwrap()
            .into_iter()
            .map(|(p, _)| p)
            .collect();
        assert_eq!(
            names,
            [
                "runtime/Makefile",
                "runtime/core/bridge.m",
                "runtime/core/tables.inc"
            ]
        );
        std::fs::remove_dir_all(d).unwrap();
    }

    #[cfg(unix)]
    #[test]
    fn runtime_staging_ignores_links_and_keeps_dotted_include_directories() {
        let d = scratch("stage-membership");
        let rt = d.join("runtime");
        std::fs::create_dir_all(rt.join("core/include/v1.0")).unwrap();
        relift_cache::write_if_changed(&rt.join("core/include/v1.0/table.inc"), b"table").unwrap();
        relift_cache::write_if_changed(&d.join("outside.h"), b"outside").unwrap();
        std::os::unix::fs::symlink(d.join("outside.h"), rt.join("core/link.h")).unwrap();
        let staged = d.join("staged");
        crate::build::mirror_runtime(&rt, &staged, &["core"]).unwrap();
        assert!(!staged.join("core/link.h").exists());
        assert_eq!(
            std::fs::read(staged.join("core/include/v1.0/table.inc")).unwrap(),
            b"table"
        );
        std::fs::remove_dir_all(d).unwrap();
    }

    fn tree_files(root: &Path, rel: &str, out: &mut Vec<String>) {
        let mut entries: Vec<_> = std::fs::read_dir(root.join(rel))
            .unwrap()
            .collect::<Result<_, _>>()
            .unwrap();
        entries.sort_by_key(std::fs::DirEntry::file_name);
        for e in entries {
            let name = e.file_name().to_string_lossy().into_owned();
            if !kept(&name) {
                continue;
            }
            let path = format!("{rel}/{name}");
            let ty = e.file_type().unwrap();
            if ty.is_dir() {
                tree_files(root, &path, out);
            } else if ty.is_file() {
                out.push(path);
            }
        }
    }

    fn dropped_notices(root: &Path, manifest: &str) -> Vec<String> {
        let mut referenced = std::collections::BTreeSet::new();
        let spec: serde_json::Value = serde_json::from_str(manifest).unwrap();
        for component in spec["components"].as_array().unwrap() {
            let own = component["notice"].as_str();
            let also = component["also"]
                .as_array()
                .into_iter()
                .flatten()
                .filter_map(|v| v.as_str());
            for path in own.into_iter().chain(also) {
                if path.starts_with("runtime/") {
                    referenced.insert(path.to_string());
                }
            }
        }
        let mut all = Vec::new();
        tree_files(root, "runtime", &mut all);
        let mut dropped = Vec::new();
        for path in all {
            let rel = path.strip_prefix("runtime/").unwrap();
            let file = rel.rsplit('/').next().unwrap();
            let third_party_readme = rel.starts_with("third_party/") && file.starts_with("README");
            let required = notice_named(file) || third_party_readme || referenced.contains(&path);
            if required && !runtime_file(Path::new(rel)) {
                dropped.push(path);
            }
        }
        for path in &referenced {
            if !root.join(path).is_file() {
                dropped.push(format!("{path} (named by runtime-notices.json, absent)"));
            }
        }
        dropped
    }

    fn repo_root() -> std::path::PathBuf {
        Path::new(env!("CARGO_MANIFEST_DIR"))
            .parent()
            .unwrap()
            .to_path_buf()
    }

    #[test]
    fn every_license_and_notice_file_is_kept_by_the_runtime_pack() {
        let root = repo_root();
        let manifest =
            std::fs::read_to_string(root.join("relift/licenses/runtime-notices.json")).unwrap();
        let dropped = dropped_notices(&root, &manifest);
        assert!(dropped.is_empty(), "the pack drops notices: {dropped:?}");
    }

    #[test]
    fn a_notice_named_file_is_packed_without_a_member_entry() {
        for name in [
            "NOTICE",
            "NOTICE-mame",
            "LICENSE",
            "COPYING",
            "LICENSE-extra",
        ] {
            assert!(
                runtime_file(Path::new(&format!("guests/new/{name}"))),
                "{name}"
            );
        }
        assert!(!runtime_file(Path::new("guests/new/ATTRIBUTION")));
    }

    #[test]
    fn the_notice_check_flags_an_unpacked_and_a_missing_entry() {
        let d = scratch("notice-check");
        std::fs::create_dir_all(d.join("runtime/guests/new")).unwrap();
        relift_cache::write_if_changed(&d.join("runtime/guests/new/ATTRIBUTION"), b"a").unwrap();
        let manifest = r#"{"components": [
            {"name": "a", "notice": "runtime/guests/new/ATTRIBUTION"},
            {"name": "b", "notice": "runtime/guests/ghost/NOTICE"}]}"#;
        let dropped = dropped_notices(&d, manifest);
        assert!(
            dropped
                .iter()
                .any(|p| p == "runtime/guests/new/ATTRIBUTION")
        );
        assert!(
            dropped
                .iter()
                .any(|p| p.starts_with("runtime/guests/ghost/NOTICE ("))
        );
        std::fs::remove_dir_all(d).unwrap();
    }

    #[test]
    fn every_source_member_names_a_tracked_runtime_file() {
        let root = repo_root();
        let listed = std::fs::read_to_string(root.join("runtime/source-members.txt")).unwrap();
        assert!(listed.lines().count() > 0, "source-members.txt is empty");
        for entry in listed.lines() {
            assert!(
                root.join("runtime").join(entry).is_file(),
                "source-members.txt names a missing file: {entry}"
            );
        }
    }

    #[test]
    fn the_embedded_pack_holds_every_notice_file() {
        let root = repo_root();
        let manifest =
            std::fs::read_to_string(root.join("relift/licenses/runtime-notices.json")).unwrap();
        let packed: std::collections::BTreeSet<String> = files(crate::build::RUNTIME_PACK)
            .unwrap()
            .into_iter()
            .map(|(p, _)| p)
            .collect();
        let spec: serde_json::Value = serde_json::from_str(&manifest).unwrap();
        for component in spec["components"].as_array().unwrap() {
            let own = component["notice"].as_str();
            let also = component["also"]
                .as_array()
                .into_iter()
                .flatten()
                .filter_map(|v| v.as_str());
            for path in own.into_iter().chain(also) {
                if path.starts_with("runtime/") {
                    assert!(packed.contains(path), "{path} is missing from the pack");
                }
            }
        }
    }

    #[test]
    fn a_path_that_leaves_the_folder_is_refused() {
        let mut raw = Vec::new();
        let p = b"../x";
        raw.extend_from_slice(&(p.len() as u32).to_le_bytes());
        raw.extend_from_slice(p);
        raw.extend_from_slice(&1u64.to_le_bytes());
        raw.push(0);
        let pack = zstd::encode_all(&raw[..], 1).unwrap();
        assert!(files(&pack).is_err());
    }

    #[test]
    fn the_embedded_pack_holds_java_bootstrap_classes() {
        let packed = files(crate::build::RUNTIME_PACK).unwrap();
        for (path, bytes) in [
            (
                "runtime/cpus/jvm/classes/java/lang/Object.class",
                include_bytes!("../../runtime/cpus/jvm/classes/java/lang/Object.class").as_slice(),
            ),
            (
                "runtime/cpus/jvm/classes/javax/microedition/midlet/Launcher.class",
                include_bytes!(
                    "../../runtime/cpus/jvm/classes/javax/microedition/midlet/Launcher.class"
                )
                .as_slice(),
            ),
        ] {
            assert!(
                packed.iter().any(|(p, data)| p == path && data == bytes),
                "{path}"
            );
        }
    }

    #[test]
    fn the_embedded_pack_holds_the_runtime_every_build_reads() {
        let files = files(crate::build::RUNTIME_PACK).unwrap();
        for need in [
            "cpus/rtcode/src/profile.rs",
            "core/cache/Cargo.toml",
            "core/cache/src/lib.rs",
        ] {
            assert!(files.iter().any(|(p, _)| p == need), "missing {need}");
        }
        let names: std::collections::BTreeSet<&str> = files
            .iter()
            .filter_map(|(p, _)| p.strip_prefix("runtime/"))
            .collect();
        for need in [
            "core/include/relift/abi_core.h",
            "guests/windows/callbacks.txt",
            "Makefile",
        ] {
            assert!(names.contains(need), "{need} is missing from the pack");
        }
        assert!(!names.iter().any(|n| n.split('/').any(|c| c == "tests")));
    }

    #[test]
    fn the_embedded_pack_holds_every_source_the_wasi_build_compiles() {
        use relift_wasm::wasi::{UVWASI, platform_bridge, uv};
        let files = files(crate::build::RUNTIME_PACK).unwrap();
        let names: std::collections::BTreeSet<&str> = files
            .iter()
            .filter_map(|(p, _)| p.strip_prefix("runtime/"))
            .collect();
        let mut need = vec![
            "third_party/libuv/include/uv.h".to_string(),
            "third_party/uvwasi/include/uvwasi.h".to_string(),
        ];
        for os in ["linux", "macos", "android", "windows"] {
            need.extend(platform_bridge(os).map(str::to_string));
            for f in uv(os).unwrap() {
                need.push(format!("third_party/libuv/src/{f}.c"));
            }
        }
        for f in UVWASI {
            need.push(format!("third_party/uvwasi/src/{f}.c"));
        }
        for n in &need {
            assert!(names.contains(n.as_str()), "{n} is missing from the pack");
        }
        // Nothing else of libuv's is shipped: a source the build does not
        // link is code the release guard would have to vouch for.
        let listed: std::collections::BTreeSet<String> = need
            .into_iter()
            .chain(["third_party/libuv/src/unix/relift-no-fsevents.c".to_string()])
            .chain(["linux", "macos"].into_iter().flat_map(|os| {
                uv(os)
                    .unwrap()
                    .into_iter()
                    .map(|f| format!("third_party/libuv/src/{f}.c"))
            }))
            .collect();
        for n in &names {
            if n.starts_with("third_party/libuv/src/") && n.ends_with(".c") {
                assert!(
                    listed.contains(*n),
                    "{n} is shipped but no WASI build links it"
                );
            }
        }
    }
}
