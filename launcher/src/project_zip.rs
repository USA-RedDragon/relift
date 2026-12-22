//! Project archives contain one project, optionally under a GitHub source-archive directory.
use std::{
    collections::BTreeMap,
    io::{Cursor, Read},
};

pub(crate) fn unpack(bytes: &[u8]) -> Result<BTreeMap<String, Vec<u8>>, String> {
    let mut archive = zip::ZipArchive::new(Cursor::new(bytes))
        .map_err(|e| format!("Invalid project ZIP: {e}"))?;
    // zip indexes entries by raw filename, silently coalescing duplicates. Compare
    // its unique count with the original single-disk ZIP directory count.
    let end = bytes
        .len()
        .checked_sub(22 + archive.comment().len())
        .ok_or("Missing ZIP directory")?;
    let footer = &bytes[end..];
    let count = u16::from_le_bytes([footer[10], footer[11]]) as u64;
    let count =
        if count == u16::MAX as u64 && end >= 20 && bytes[end - 20..].starts_with(b"PK\x06\x07") {
            let offset = u64::from_le_bytes(bytes[end - 12..end - 4].try_into().unwrap());
            let record = usize::try_from(offset)
                .ok()
                .and_then(|start| bytes[..end - 20].get(start..))
                .filter(|r| r.len() >= 56 && r.starts_with(b"PK\x06\x06"))
                .ok_or("Invalid ZIP64 directory")?;
            u64::from_le_bytes(record[32..40].try_into().unwrap())
        } else {
            count
        };
    if !footer.starts_with(b"PK\x05\x06") || count != archive.len() as u64 {
        return Err("Duplicate entries in project ZIP".into());
    }
    let names = archive
        .file_names()
        .collect::<Result<Vec<_>, _>>()
        .map_err(|e| format!("Invalid project ZIP entry name: {e}"))?;
    validate_paths(names.iter().map(AsRef::as_ref))?;
    let mut manifests = names.iter().filter_map(|name| {
        name.strip_suffix("relift.toml")
            .filter(|prefix| prefix.is_empty() || prefix.ends_with('/'))
    });
    let prefix = manifests
        .next()
        .ok_or("Project ZIP is missing relift.toml")?
        .to_owned();
    if manifests.next().is_some() || prefix.matches('/').count() > 1 {
        return Err("Expected one relift.toml at the root or in one wrapper folder".into());
    }
    drop(names);
    let mut files = BTreeMap::new();
    let mut left = usize::MAX;
    let mut buffer = [0u8; 65536];
    for i in 0..archive.len() {
        let entry = archive
            .by_index(i)
            .map_err(|e| format!("Invalid project ZIP entry: {e}"))?;
        let name = entry
            .name()
            .map_err(|e| format!("Invalid project ZIP entry name: {e}"))?
            .strip_prefix(&prefix)
            .ok_or("Entry outside project folder")?
            .to_owned();
        let kind = entry.unix_mode().unwrap_or(0) & 0o170000;
        if entry.is_symlink()
            || (kind != 0 && kind != if entry.is_dir() { 0o040000 } else { 0o100000 })
        {
            return Err("Unsupported project ZIP entry".into());
        }
        if entry.is_dir() {
            continue;
        }
        let mut data = Vec::new();
        let size = entry.size();
        let expected = usize::try_from(size).map_err(|_| "Project file too large for this host")?;
        left = left
            .checked_sub(expected)
            .ok_or("Project exceeds host address space")?;
        let mut reader = entry.take(size.saturating_add(1));
        loop {
            let n = reader
                .read(&mut buffer)
                .map_err(|e| format!("Cannot read project ZIP: {e}"))?;
            if n == 0 {
                break;
            }
            if n > expected - data.len() {
                return Err("Incorrect project ZIP entry size".into());
            }
            data.try_reserve(n)
                .map_err(|_| "Not enough memory for project ZIP")?;
            data.extend_from_slice(&buffer[..n]);
        }
        if data.len() as u64 != size {
            return Err("Incorrect project ZIP entry size".into());
        }
        files.insert(name, data);
    }
    Ok(files)
}

pub(crate) fn validate_paths<'a>(names: impl Iterator<Item = &'a str>) -> Result<(), String> {
    let mut paths = BTreeMap::new();
    for name in names {
        let path = name.strip_suffix('/').unwrap_or(name);
        if path.split('/').any(unsafe_component) {
            return Err("Unsafe path in project".into());
        }
        if paths
            .insert(path.to_lowercase(), name.ends_with('/'))
            .is_some()
        {
            return Err("Duplicate project path".into());
        }
    }
    for path in paths.keys() {
        for (i, _) in path.match_indices('/') {
            if paths.get(&path[..i]) == Some(&false) {
                return Err("File used as directory in project".into());
            }
        }
    }
    Ok(())
}

pub(crate) fn unsafe_component(part: &str) -> bool {
    let stem = part
        .split('.')
        .next()
        .unwrap_or_default()
        .trim_end()
        .to_ascii_uppercase();
    part.is_empty()
        || part.ends_with(['.', ' '])
        || part.contains([':', '\\', '<', '>', '"', '|', '?', '*'])
        || part.chars().any(char::is_control)
        || matches!(
            stem.as_str(),
            "CON" | "PRN" | "AUX" | "NUL" | "CONIN$" | "CONOUT$"
        )
        || matches!(
            stem.as_bytes(),
            [b'C', b'O', b'M', b'1'..=b'9'] | [b'L', b'P', b'T', b'1'..=b'9']
        )
}
#[cfg(test)]
mod tests {
    use super::*;
    use std::io::Write;
    fn archive(names: &[&str]) -> Vec<u8> {
        let mut writer = zip::ZipWriter::new(Cursor::new(Vec::new()));
        for &name in names {
            let opts = zip::write::SimpleFileOptions::default();
            if name.ends_with('/') {
                writer.add_directory(name, opts).unwrap();
            } else if name == "link" {
                writer.add_symlink(name, "target", opts).unwrap();
            } else {
                writer.start_file(name, opts).unwrap();
                writer.write_all(b"contents").unwrap();
            }
        }
        writer.finish().unwrap().into_inner()
    }
    #[test]
    fn root_and_wrapped() {
        for names in [
            &["relift.toml", "dir/file"][..],
            &["repo-main/", "repo-main/dir/file", "repo-main/relift.toml"],
        ] {
            let files = unpack(&archive(names)).unwrap();
            assert_eq!(files.len(), 2);
            assert_eq!(files["dir/file"], b"contents");
            assert_eq!(files["relift.toml"], b"contents");
        }
    }

    #[test]
    fn rejects_bad_trees() {
        for names in [
            &["../oops", "relift.toml"][..],
            &["relift.toml", "link"],
            &["a/relift.toml", "b/relift.toml"],
            &["a/relift.toml", "other"],
            &["a/b/relift.toml"],
            &["missing"],
            &["relift.toml", "A", "a"],
            &["relift.toml", "a", "a/b"],
            &["relift.toml", "a/b", "a"],
            &["relift.toml", "a//b"],
            &["relift.toml", "C:/file"],
            &["relift.toml", "/file"],
            &["relift.toml", "a\\file"],
            &["relift.toml", "NUL.txt"],
        ] {
            assert!(unpack(&archive(names)).is_err(), "{names:?}");
        }
    }
    #[test]
    fn duplicate_names() {
        let mut bytes = archive(&["relift.toml", "relift.tomx"]);
        while let Some(i) = bytes.windows(11).position(|w| w == b"relift.tomx") {
            bytes[i + 10] = b'l';
        }
        assert!(unpack(&bytes).is_err());
    }

    #[test]
    fn git_source_archive() {
        let repo = tempfile::tempdir().unwrap();
        let git = |args: &[&str]| {
            let result = relift_proc::command("git")
                .current_dir(repo.path())
                .args(args)
                .output()
                .unwrap();
            assert!(
                result.status.success(),
                "{}",
                String::from_utf8_lossy(&result.stderr)
            );
            result.stdout
        };
        git(&["init", "-q"]);
        std::fs::create_dir(repo.path().join("src")).unwrap();
        crate::fixture_file(repo.path().join("relift.toml"), b"# manifest\n").unwrap();
        crate::fixture_file(repo.path().join("src/code.bin"), [42; 4096]).unwrap();
        git(&["add", "-f", "."]);
        let tree = String::from_utf8(git(&["write-tree"])).unwrap();
        let bytes = git(&[
            "archive",
            "--format=zip",
            "--prefix=demo-main/",
            tree.trim(),
        ]);
        let files = unpack(&bytes).unwrap();
        assert_eq!(files["relift.toml"], b"# manifest\n");
        assert_eq!(files["src/code.bin"], [42; 4096]);
    }
    #[test]
    fn deep_project_and_bad_sizes() {
        let path = format!("{}file", "d/".repeat(70));
        assert!(unpack(&archive(&["relift.toml", &path])).is_ok());
        let mut bytes = archive(&["relift.toml"]);
        let i = bytes.windows(4).position(|w| w == b"PK\x01\x02").unwrap();
        bytes[i + 24..i + 28].copy_from_slice(&1u32.to_le_bytes());
        assert!(unpack(&bytes).is_err());
    }
}
