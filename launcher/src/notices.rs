//! Notices read from the installed component, never from an unrelated release.

#[derive(Clone, Debug, serde::Deserialize, serde::Serialize, PartialEq, Eq)]
pub(crate) struct File {
    pub path: String,
    pub text: String,
}

pub(crate) const MISSING: &str = "No license notice is available for this component.";

#[cfg(not(target_arch = "wasm32"))]
#[derive(Default)]
pub(crate) struct Report {
    pub notices: Vec<File>,
    /// A candidate was too large, or a limit prevented a complete scan.
    pub omitted_by_limit: bool,
    pub rejected_pack: bool,
}

const MAX_MANIFEST: usize = 2 * 1024 * 1024;
const MAX_FILE: usize = 2 * 1024 * 1024;
const MAX_TOTAL: usize = 8 * 1024 * 1024;
const MAX_NOTICES: usize = 128;

fn name_matches(name: &str) -> bool {
    let lower = name.to_ascii_lowercase();
    if matches!(
        lower.as_str(),
        "bundled.txt" | "game-font-notices" | "runtime-notices"
    ) {
        return true;
    }
    let stem = match lower.rsplit_once('.') {
        Some((stem, "txt" | "text" | "md" | "markdown" | "rst")) => stem,
        _ => lower.as_str(),
    };
    // Some distributions use a license identifier as the extension.
    let stem = match stem.split_once('.') {
        Some((
            base,
            "apache" | "apache-2.0" | "bsd" | "bsd-2-clause" | "bsd-3-clause" | "gpl" | "gplv2"
            | "gplv3" | "isc" | "lgpl" | "mit" | "mpl" | "zlib",
        )) => base,
        Some(_) => return false,
        None => stem,
    };
    [
        "license",
        "licence",
        "licenses",
        "licences",
        "copying",
        "notice",
        "notices",
        "third-party-notices",
        "third_party_notices",
        "third-party-licenses",
        "third_party_licenses",
        "copyright",
        "ofl",
        "ufl",
    ]
    .iter()
    .any(|prefix| {
        stem.strip_prefix(prefix)
            .is_some_and(|rest| rest.is_empty() || rest.starts_with(['-', '_']))
    }) || ["-license", "_license", "-licence", "_licence"]
        .iter()
        .any(|suffix| stem.ends_with(suffix))
}

fn notice_text(bytes: Vec<u8>) -> Option<String> {
    let text = String::from_utf8(bytes).ok()?;
    (!text.trim().is_empty()
        && !text
            .chars()
            .any(|c| c.is_control() && !matches!(c, '\t' | '\n' | '\r' | '\x0c')))
    .then_some(text)
}

#[derive(Debug)]
enum PackError {
    Invalid(crate::toolchain::Error),
    Limit,
}

impl From<crate::toolchain::Error> for PackError {
    fn from(error: crate::toolchain::Error) -> Self {
        Self::Invalid(error)
    }
}

impl std::fmt::Display for PackError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Self::Invalid(error) => error.fmt(f),
            Self::Limit => f.write_str("Component notices exceed the reader size limit."),
        }
    }
}

/// Shared pack reader: the caller supplies only bounded raw bytes (or `None`
/// for a missing file). Validate all declarations before reading any notice and
/// publish no partial results when a selected file fails authentication.
async fn read_pack<F, Fut>(
    component: &str,
    expected_guest: Option<&str>,
    mut read: F,
) -> Result<Vec<File>, PackError>
where
    F: FnMut(String, usize) -> Fut,
    Fut: std::future::Future<Output = Result<Option<Vec<u8>>, PackError>>,
{
    use crate::toolchain::{self, Entry, Error};

    let Some(bytes) = read("manifest.json".into(), MAX_MANIFEST).await? else {
        return Ok(Vec::new());
    };
    if bytes.len() > MAX_MANIFEST {
        return Err(PackError::Limit);
    }
    let (files, sysroot) = if matches!(component, "llvm" | "wasi-libc") {
        let manifest = toolchain::parse_manifest(&bytes)?;
        (manifest.files, Some(format!("{}/", manifest.sysroot)))
    } else if let ("runtime", Some(expected)) = (component, expected_guest) {
        // A multi-runtime URL can serve a valid pack for the wrong guest.
        // Require both fields here, not on legacy or unrelated manifests.
        #[derive(serde::Deserialize)]
        struct RuntimeManifest {
            guest: String,
            target: String,
            files: Vec<Entry>,
        }
        let mut manifest: RuntimeManifest =
            serde_json::from_slice(&bytes).map_err(|e| Error::BadManifest(e.to_string()))?;
        if manifest.guest != expected || manifest.target != "wasm32-wasip1" {
            return Err(Error::BadManifest(format!(
                "expected a {expected} runtime pack for wasm32-wasip1"
            ))
            .into());
        }
        toolchain::validate_entries(&mut manifest.files)?;
        (manifest.files, None)
    } else {
        #[derive(serde::Deserialize)]
        struct Manifest {
            files: Vec<Entry>,
        }
        let mut manifest: Manifest =
            serde_json::from_slice(&bytes).map_err(|e| Error::BadManifest(e.to_string()))?;
        toolchain::validate_entries(&mut manifest.files)?;
        (manifest.files, None)
    };

    let selected: Vec<_> = files
        .into_iter()
        .filter(|entry| {
            if let Some(sysroot) = &sysroot {
                let libc = entry.path.starts_with(sysroot)
                    || entry.path.to_ascii_lowercase().contains("wasi-libc");
                if libc != (component == "wasi-libc") {
                    return false;
                }
            }
            name_matches(entry.path.rsplit('/').next().expect("validated path"))
        })
        .collect();
    let mut remaining = MAX_TOTAL as u64;
    for entry in &selected {
        if selected.len() > MAX_NOTICES || entry.size > MAX_FILE as u64 || entry.size > remaining {
            return Err(PackError::Limit);
        }
        remaining -= entry.size;
    }
    let mut notices = Vec::new();
    for entry in selected {
        let bytes = read(entry.path.clone(), entry.size as usize)
            .await?
            .ok_or_else(|| Error::Missing(entry.path.clone()))?;
        if bytes.len() as u64 != entry.size || toolchain::hex(&bytes) != entry.sha256 {
            return Err(Error::Mismatch(entry.path).into());
        }
        if let Some(text) = notice_text(bytes) {
            notices.push(File {
                path: entry.path,
                text,
            });
        }
    }
    Ok(notices)
}

#[cfg(target_arch = "wasm32")]
mod web;

#[cfg(not(target_arch = "wasm32"))]
mod verified_open;

#[cfg(not(target_arch = "wasm32"))]
mod disk {
    use super::{name_matches, notice_text, File, Report, MAX_FILE, MAX_NOTICES, MAX_TOTAL};
    use crate::components::{Kind, Present};
    use std::collections::HashMap;
    use std::fs::{self, DirEntry};
    use std::io::Read;
    use std::path::{Component as PathPart, Path, PathBuf};

    // Count rereads of duplicate notices against the work budget, not the display budget.
    const MAX_READ: u64 = 64 * 1024 * 1024;
    const MAX_PACKAGES: usize = 128;
    const MAX_VISITED: usize = 20_000;

    fn real_dir(root: &Path, relative: &Path) -> Option<PathBuf> {
        if !fs::symlink_metadata(root).ok()?.is_dir() {
            return None;
        }
        let mut path = root.to_owned();
        for part in relative.components() {
            let PathPart::Normal(name) = part else {
                return None;
            };
            path.push(name);
            if !fs::symlink_metadata(&path).ok()?.is_dir() {
                return None;
            }
        }
        Some(path)
    }

    fn slash_path(path: &Path) -> Option<String> {
        let mut display = String::new();
        for part in path.components() {
            let PathPart::Normal(name) = part else {
                return None;
            };
            let name = name.to_str()?;
            if name.contains(['\\', ':']) || name.chars().any(char::is_control) {
                return None;
            }
            if !display.is_empty() {
                display.push('/');
            }
            display.push_str(name);
        }
        Some(display)
    }

    fn sorted_entries(dir: &Path, budget: &mut usize) -> Option<Vec<DirEntry>> {
        let Ok(entries) = fs::read_dir(dir) else {
            return Some(Vec::new());
        };
        let entries: Vec<_> = entries.take(*budget + 1).collect();
        if entries.len() > *budget {
            // Never select an arbitrary prefix in filesystem enumeration order.
            *budget = 0;
            return None;
        }
        *budget -= entries.len();
        let mut entries: Vec<_> = entries.into_iter().flatten().collect();
        entries.sort_unstable_by_key(DirEntry::file_name);
        Some(entries)
    }

    struct Scan {
        report: Report,
        read_left: u64,
        total: usize,
        // Same guest, release and package-relative path; indices retain each byte variant.
        variants: HashMap<(String, String, String), Vec<usize>>,
        #[cfg(test)]
        before_open: Option<Box<dyn FnOnce()>>,
    }

    impl Scan {
        fn new() -> Self {
            Self {
                report: Report::default(),
                read_left: MAX_READ,
                total: 0,
                variants: HashMap::new(),
                #[cfg(test)]
                before_open: None,
            }
        }

        fn read(&mut self, root: &Path, path: &Path) -> Option<Vec<u8>> {
            let name = path.file_name()?;
            let candidate = real_dir(root, path.parent()?)?.join(name);
            if !fs::symlink_metadata(&candidate).ok()?.is_file() {
                return None;
            }
            #[cfg(test)]
            if let Some(before_open) = self.before_open.take() {
                before_open();
            }
            // Path metadata is only a discovery hint; protection and size
            // checks apply to the actual handle we read from.
            let file = super::verified_open::regular_file(root, path)?;
            let size = file.metadata().ok()?.len();
            if size == 0 {
                return None;
            }
            let limit = (MAX_FILE as u64).min(self.read_left);
            if size > limit {
                self.report.omitted_by_limit = true;
                return None;
            }
            let mut bytes = Vec::new();
            let result = file.take(limit + 1).read_to_end(&mut bytes);
            self.read_left = self.read_left.saturating_sub(bytes.len() as u64);
            if bytes.len() as u64 > limit {
                self.report.omitted_by_limit = true;
                return None;
            }
            result.ok()?;
            Some(bytes)
        }

        fn add(&mut self, prefix: &str, path: String, bytes: Vec<u8>, scope: Option<(&str, &str)>) {
            let Some(text) = notice_text(bytes) else {
                return;
            };
            self.add_text(prefix, path, text, scope);
        }

        fn add_text(
            &mut self,
            prefix: &str,
            path: String,
            text: String,
            scope: Option<(&str, &str)>,
        ) {
            let key =
                scope.map(|(guest, version)| (guest.to_owned(), version.to_owned(), path.clone()));
            if key
                .as_ref()
                .and_then(|key| self.variants.get(key))
                .is_some_and(|indices| indices.iter().any(|&i| self.report.notices[i].text == text))
            {
                return;
            }
            if self.report.notices.len() >= MAX_NOTICES || text.len() > MAX_TOTAL - self.total {
                self.report.omitted_by_limit = true;
                return;
            }
            if let Some(key) = key {
                self.variants
                    .entry(key)
                    .or_default()
                    .push(self.report.notices.len());
            }
            self.total += text.len();
            let path = if prefix.is_empty() {
                path
            } else {
                format!("{prefix}/{path}")
            };
            self.report.notices.push(File { path, text });
        }

        fn directory(&mut self, root: &Path, prefix: &str, scope: Option<(&str, &str)>) {
            let mut pending = vec![PathBuf::new()];
            let mut budget = MAX_VISITED;
            while let Some(relative) = pending.pop() {
                let Some(dir) = real_dir(root, &relative) else {
                    continue;
                };
                let Some(entries) = sorted_entries(&dir, &mut budget) else {
                    self.report.omitted_by_limit = true;
                    break;
                };
                let mut subdirs = Vec::new();
                for entry in entries {
                    let Ok(ty) = entry.file_type() else { continue };
                    let name = entry.file_name();
                    let Some(name) = name.to_str() else { continue };
                    let path = relative.join(name);
                    if ty.is_dir() && !name.starts_with('.') {
                        subdirs.push(path);
                    } else if ty.is_file() && name_matches(name) {
                        let Some(display) = slash_path(&path) else {
                            continue;
                        };
                        if let Some(bytes) = self.read(root, &path) {
                            self.add(prefix, display, bytes, scope);
                        }
                    }
                }
                pending.extend(subdirs.into_iter().rev());
            }
        }

        fn toolchain(&mut self, root: &Path, prefix: &str, component: &str) {
            use super::PackError;
            use crate::toolchain::Error;

            let result = pollster::block_on(super::read_pack(component, None, |path, limit| {
                let read = || -> Result<Option<Vec<u8>>, PackError> {
                    use std::io::ErrorKind;
                    let Some(file) = super::verified_open::regular_file(root, Path::new(&path))
                    else {
                        // A missing manifest means no pack; a manifest which is
                        // present but could not be opened must not be trusted.
                        if path == "manifest.json"
                            && fs::symlink_metadata(root.join(&path))
                                .is_err_and(|e| e.kind() == ErrorKind::NotFound)
                        {
                            return Ok(None);
                        }
                        return Err(Error::Missing(path).into());
                    };
                    let allowed = (limit as u64).min(self.read_left);
                    let mut bytes = Vec::new();
                    file.take(allowed + 1)
                        .read_to_end(&mut bytes)
                        .map_err(|e| Error::Io(e.to_string()))?;
                    self.read_left = self.read_left.saturating_sub(bytes.len() as u64);
                    if bytes.len() as u64 > allowed {
                        return Err(PackError::Limit);
                    }
                    Ok(Some(bytes))
                };
                std::future::ready(read())
            }));
            match result {
                Ok(files) => {
                    for file in files {
                        self.add_text(prefix, file.path, file.text, None);
                    }
                }
                Err(PackError::Limit) => self.report.omitted_by_limit = true,
                Err(PackError::Invalid(_)) => self.report.rejected_pack = true,
            }
        }

        fn finish(mut self) -> Report {
            self.report
                .notices
                .sort_unstable_by(|a, b| a.path.cmp(&b.path));
            self.report
        }
    }

    #[cfg(all(test, unix))]
    mod tests {
        use super::*;
        use std::os::unix::fs::symlink;

        #[test]
        fn rejects_notice_swapped_for_symlink_after_check() {
            let root = tempfile::tempdir().unwrap();
            let outside = tempfile::NamedTempFile::new().unwrap();
            crate::fixture_file(outside.path(), "Not for the notice reader\n").unwrap();
            let path = root.path().join("NOTICE");
            crate::fixture_file(&path, "Original notice\n").unwrap();
            let target = outside.path().to_owned();
            let mut scan = Scan::new();
            scan.before_open = Some(Box::new(move || {
                fs::remove_file(&path).unwrap();
                symlink(target, path).unwrap();
            }));
            assert!(scan.read(root.path(), Path::new("NOTICE")).is_none());
            assert!(
                scan.before_open.is_none(),
                "must run the swap after the check"
            );
        }
    }

    #[cfg(test)]
    pub(super) fn read_directory(root: &Path) -> Vec<File> {
        let mut scan = Scan::new();
        scan.directory(root, "", None);
        scan.finish().notices
    }

    pub(super) fn installed(component: &str, root: &Path, installed: &[Present]) -> Report {
        let mut scan = Scan::new();
        match component {
            "cli" | "runtime" => {
                let kind = if component == "cli" {
                    Kind::Cli
                } else {
                    Kind::Runtime
                };
                let mut items: Vec<_> = installed.iter().filter(|item| item.kind == kind).collect();
                items.sort_unstable_by(|a, b| {
                    a.id.cmp(&b.id).then_with(|| a.version.cmp(&b.version))
                });
                scan.report.omitted_by_limit = items.len() > MAX_PACKAGES;
                for item in items.into_iter().take(MAX_PACKAGES) {
                    let relative = Path::new(&item.id).join(&item.version);
                    let scope = if kind == Kind::Runtime {
                        // Component IDs use the same single-segment guest as release asset names.
                        item.id
                            .strip_prefix("runtime-")
                            .and_then(|id| id.split_once('-'))
                            .map(|(guest, _host)| (guest, item.version.as_str()))
                    } else {
                        None
                    };
                    if let (Some(dir), Some(prefix)) =
                        (real_dir(root, &relative), slash_path(&relative))
                    {
                        scan.directory(&dir, &prefix, scope);
                    }
                }
            }
            "llvm" | "wasi-libc" => {
                let directory = Path::new("toolchain");
                if let Some(dir) = real_dir(root, directory) {
                    match sorted_entries(&dir, &mut { MAX_VISITED }) {
                        None => scan.report.omitted_by_limit = true,
                        Some(entries) => {
                            let versions: Vec<_> = entries
                                .into_iter()
                                .filter(|entry| entry.file_type().is_ok_and(|ty| ty.is_dir()))
                                .collect();
                            scan.report.omitted_by_limit = versions.len() > MAX_PACKAGES;
                            for entry in versions.into_iter().take(MAX_PACKAGES) {
                                let relative = directory.join(entry.file_name());
                                if let (Some(dir), Some(prefix)) =
                                    (real_dir(root, &relative), slash_path(&relative))
                                {
                                    scan.toolchain(&dir, &prefix, component);
                                }
                            }
                        }
                    }
                }
            }
            "appimagetool" | "openorbis" => {
                if let Some(dir) = real_dir(root, Path::new(component)) {
                    scan.directory(&dir, component, None);
                }
            }
            _ => {}
        }
        scan.finish()
    }
}

#[cfg(not(target_arch = "wasm32"))]
pub(crate) fn installed_report(component: &str, manager: &crate::manager::Manager) -> Report {
    let Some(root) = manager
        .component_root()
        .and_then(|root| root.canonicalize().ok())
    else {
        return Report::default();
    };
    disk::installed(component, &root, &manager.installed().0)
}

#[cfg(all(test, not(target_arch = "wasm32")))]
pub(crate) fn installed(component: &str, manager: &crate::manager::Manager) -> Vec<File> {
    installed_report(component, manager).notices
}

#[cfg(all(test, not(target_arch = "wasm32")))]
mod tests {
    use super::{disk::read_directory, File};

    #[cfg(unix)]
    #[test]
    fn review_notice_pack_corpus() {
        use serde_json::Value;
        use std::fs;
        use std::os::unix::fs::symlink;

        let corpus: Value =
            serde_json::from_str(include_str!("../tests/fixtures/notice-packs.json")).unwrap();
        let mut outcomes = Vec::new();
        for case in corpus["cases"].as_array().unwrap() {
            let root = tempfile::tempdir().unwrap();
            let pack = root.path().join("toolchain/1.0.0");
            fs::create_dir_all(&pack).unwrap();
            for dir in case["symlink_dirs"].as_array().unwrap() {
                let dir = dir.as_str().unwrap();
                let target = root.path().join(dir);
                fs::create_dir_all(&target).unwrap();
                symlink(target, pack.join(dir)).unwrap();
            }
            for file in corpus["files"]
                .as_array()
                .unwrap()
                .iter()
                .chain(case["extra_files"].as_array().unwrap())
            {
                let path = pack.join(file["path"].as_str().unwrap());
                fs::create_dir_all(path.parent().unwrap()).unwrap();
                crate::fixture_file(path, file["text"].as_str().unwrap()).unwrap();
            }
            let mut manifest = corpus["manifest"].clone();
            manifest["files"]
                .as_array_mut()
                .unwrap()
                .extend(case["append"].as_array().unwrap().iter().cloned());
            crate::fixture_file(
                pack.join("manifest.json"),
                serde_json::to_vec(&manifest).unwrap(),
            )
            .unwrap();
            let name = case["name"].as_str().unwrap();
            let report = super::installed_report("llvm", &fixture_manager(root.path()));
            let mut notices = report.notices;
            for notice in &mut notices {
                notice.path = notice.path.strip_prefix("toolchain/1.0.0/").unwrap().into();
            }
            if report.rejected_pack {
                assert!(
                    notices.is_empty(),
                    "{name}: partial results from rejected pack"
                );
            }
            let actual = (!report.rejected_pack).then_some(notices);
            println!("{name}: {actual:?}");
            outcomes.push((name, actual));
        }
        let expected: Vec<File> = serde_json::from_value(corpus["files"].clone()).unwrap();
        let want: Vec<_> = corpus["cases"]
            .as_array()
            .unwrap()
            .iter()
            .map(|case| {
                (
                    case["name"].as_str().unwrap(),
                    case["expected"]
                        .as_bool()
                        .unwrap()
                        .then(|| expected.clone()),
                )
            })
            .collect();
        assert_eq!(outcomes, want);
    }

    #[test]
    fn selected_runtime_requires_matching_identity_before_any_notice_read() {
        use super::{read_pack, PackError};
        use crate::toolchain::{hex, Error};
        use serde_json::json;

        let read = |component: &str, expected: Option<&str>, mut manifest: serde_json::Value| {
            let text = b"License";
            manifest["files"] =
                json!([{"path": "LICENSE", "size": text.len(), "sha256": hex(text)}]);
            let mut paths = Vec::new();
            let result = pollster::block_on(read_pack(component, expected, |path, _| {
                let bytes = match path.as_str() {
                    "manifest.json" => manifest.to_string().into_bytes(),
                    "LICENSE" => text.to_vec(),
                    _ => panic!("unexpected read: {path}"),
                };
                paths.push(path);
                std::future::ready(Ok(Some(bytes)))
            }));
            (result, paths)
        };
        for manifest in [
            json!({"guest":"gb", "target":"wasm32-wasip1"}),
            json!({"guest":"nds", "target":"wasm32-unknown-unknown"}),
            json!({"guest":"nds"}),
            json!({"target":"wasm32-wasip1"}),
        ] {
            let (result, paths) = read("runtime", Some("nds"), manifest);
            assert_eq!(paths, ["manifest.json"]);
            assert!(matches!(
                result,
                Err(PackError::Invalid(Error::BadManifest(_)))
            ));
        }
        for (component, expected, manifest) in [
            (
                "runtime",
                Some("nds"),
                json!({"guest":"nds", "target":"wasm32-wasip1"}),
            ),
            (
                "runtime",
                Some("library"),
                json!({"guest":"library", "target":"wasm32-wasip1"}),
            ),
            ("runtime", None, json!({})),
            ("cli", Some("nds"), json!({})),
        ] {
            let (result, paths) = read(component, expected, manifest);
            assert_eq!(paths, ["manifest.json", "LICENSE"]);
            assert_eq!(result.unwrap()[0].text, "License");
        }
    }

    #[test]
    fn browser_runtime_pack_returns_both_aggregate_notices() {
        let expected = [
            ("licenses/GAME-FONT-NOTICES", "Game font notices.\n"),
            ("licenses/relift-LICENSE", "Relift license.\n"),
            ("licenses/runtime-NOTICES", "Runtime notices.\n"),
        ];
        let files = [
            expected[2],
            ("licenses/runtime-NOTICES-old", "Obsolete notices.\n"),
            expected[0],
            ("licenses/GAME-FONT-NOTICES.c", "Unrelated source.\n"),
            expected[1],
        ];
        let entries: Vec<_> = files
            .iter()
            .map(|(path, text)| {
                serde_json::json!({
                    "path": path,
                    "size": text.len(),
                    "sha256": crate::toolchain::hex(text.as_bytes()),
                })
            })
            .collect();
        let manifest = serde_json::to_vec(&serde_json::json!({"files": entries})).unwrap();
        let mut requests = Vec::new();
        let notices = pollster::block_on(super::read_pack("runtime", None, |path, _| {
            let bytes = if path == "manifest.json" {
                Some(manifest.clone())
            } else {
                files
                    .iter()
                    .find(|(name, _)| *name == path)
                    .map(|(_, text)| text.as_bytes().to_vec())
            };
            requests.push(path);
            std::future::ready(Ok(bytes))
        }))
        .unwrap();
        assert_eq!(
            notices
                .iter()
                .map(|file| (file.path.as_str(), file.text.as_str()))
                .collect::<Vec<_>>(),
            expected,
        );
        assert_eq!(
            requests,
            ["manifest.json", expected[0].0, expected[1].0, expected[2].0],
        );
    }

    #[test]
    fn a_failed_notice_read_does_not_publish_the_rest_of_the_pack() {
        let corpus: serde_json::Value =
            serde_json::from_str(include_str!("../tests/fixtures/notice-packs.json")).unwrap();
        let root = tempfile::tempdir().unwrap();
        let pack = root.path().join("toolchain/1.0.0");
        std::fs::create_dir_all(pack.join("docs")).unwrap();
        let file = &corpus["files"][0];
        let text = file["text"].as_str().unwrap();
        crate::fixture_file(pack.join(file["path"].as_str().unwrap()), text).unwrap();
        let mut manifest = corpus["manifest"].clone();
        let mut other = manifest["files"]
            .as_array()
            .unwrap()
            .last()
            .unwrap()
            .clone();
        other["path"] = serde_json::json!("docs/NOTICE");
        manifest["files"].as_array_mut().unwrap().push(other);
        crate::fixture_file(pack.join("manifest.json"), manifest.to_string()).unwrap();
        let manager = fixture_manager(root.path());
        for (label, candidate) in [
            ("missing", None),
            ("wrong length", Some("short".into())),
            ("wrong hash", Some("X".repeat(text.len()))),
        ] {
            if let Some(candidate) = candidate {
                crate::fixture_file(pack.join("docs/NOTICE"), candidate).unwrap();
            }
            assert!(super::installed("llvm", &manager).is_empty(), "{label}");
        }
    }

    #[test]
    fn launcher_notice_explicitly_preserves_the_cores_mit_license() {
        let notice = include_str!("../NOTICE");
        let prose = notice.split_whitespace().collect::<Vec<_>>().join(" ");
        assert!(prose.contains("The relift core remains under the MIT License"));
        assert!(prose.contains("separately from the GPL-licensed launcher"));
    }

    #[test]
    fn an_installed_runtime_adds_the_notices_it_ships() {
        let runtime = tempfile::tempdir().unwrap();
        assert!(read_directory(runtime.path()).is_empty());
        let dest = runtime.path().join("runtime/guests/example");
        std::fs::create_dir_all(&dest).unwrap();
        crate::fixture_file(dest.join("NOTICE"), "An example notice.\n").unwrap();
        crate::fixture_file(dest.join("not-a-license.c"), "Unrelated source.\n").unwrap();
        assert_eq!(
            read_directory(runtime.path()),
            [File {
                path: "runtime/guests/example/NOTICE".into(),
                text: "An example notice.\n".into(),
            }]
        );
    }

    #[test]
    fn discovery_ignores_source_and_binary_files_with_notice_names() {
        let root = tempfile::tempdir().unwrap();
        let include = root.path().join("include");
        std::fs::create_dir(&include).unwrap();
        for name in [
            "notice.h",
            "license.c",
            "LICENSE-LLVM.TXT",
            "LICENSE.MIT",
            "LICENSE-APACHE",
        ] {
            crate::fixture_file(include.join(name), "Notice text.\n").unwrap();
        }
        crate::fixture_file(include.join("NOTICE.txt"), b"\0binary\0").unwrap();
        let files = read_directory(root.path());
        let paths: Vec<_> = files.iter().map(|file| file.path.as_str()).collect();
        assert_eq!(
            paths,
            [
                "include/LICENSE-APACHE",
                "include/LICENSE-LLVM.TXT",
                "include/LICENSE.MIT"
            ]
        );
    }

    fn fixture_manager(root: &std::path::Path) -> crate::manager::Manager {
        crate::manager::Manager::new(
            Some(root.to_owned()),
            None,
            std::sync::Arc::new(crate::downloads::FileTransport),
        )
    }

    fn runtime(root: &std::path::Path, id: &str, version: &str) -> std::path::PathBuf {
        let dest = root.join(id).join(version);
        std::fs::create_dir_all(dest.join("runtime/core")).unwrap();
        crate::fixture_file(dest.join("runtime/core/core.h"), "// runtime core\n").unwrap();
        crate::fixture_file(
            dest.join("component.json"),
            format!(r#"{{"size":1,"kind":"runtime","title":"{id}"}}"#),
        )
        .unwrap();
        dest
    }

    #[test]
    fn installed_runtime_finds_only_the_shipped_aggregate_notice_names() {
        let root = tempfile::tempdir().unwrap();
        let dest = runtime(root.path(), "runtime-gb-linux-x64", "1.0.0");
        for name in [
            "GAME-FONT-NOTICES",
            "runtime-NOTICES",
            "other-NOTICES",
            "runtime-NOTICES-old",
            "GAME-FONT-NOTICES.c",
        ] {
            crate::fixture_file(dest.join(name), name).unwrap();
        }
        let files = super::installed("runtime", &fixture_manager(root.path()));
        let texts: Vec<_> = files.iter().map(|file| file.text.as_str()).collect();
        assert_eq!(texts, ["GAME-FONT-NOTICES", "runtime-NOTICES"]);
    }

    #[cfg(unix)]
    #[test]
    fn installed_notices_accept_a_linked_components_root() {
        use std::fs;
        use std::os::unix::fs::symlink;

        let fixture = tempfile::tempdir().unwrap();
        let home = fixture.path().join("real-home");
        let components = home.join("components");
        let package = runtime(&components, "runtime-gb-linux-x64", "1.0.0");
        let text = "Installed notice.\n";
        crate::fixture_file(package.join("LICENSE"), text).unwrap();

        let outside = fixture.path().join("outside");
        fs::create_dir(&outside).unwrap();
        let other_notice = outside.join("LICENSE");
        crate::fixture_file(&other_notice, "Outside notice.\n").unwrap();
        symlink(&other_notice, package.join("NOTICE")).unwrap();
        symlink(&outside, package.join("licenses")).unwrap();
        let linked_home = fixture.path().join("home");
        symlink(&home, &linked_home).unwrap();
        let linked_components = fixture.path().join("linked-components");
        symlink(&components, &linked_components).unwrap();

        for root in [linked_home.join("components"), linked_components] {
            let manager = fixture_manager(&root);
            assert_eq!(manager.installed().0.len(), 1);
            assert_eq!(
                super::installed("runtime", &manager),
                [File {
                    path: "runtime-gb-linux-x64/1.0.0/LICENSE".into(),
                    text: text.into(),
                }],
                "{root:?}"
            );
        }
    }

    #[test]
    fn runtime_host_copies_do_not_displace_other_shipped_notices() {
        let root = tempfile::tempdir().unwrap();
        for host in [
            "linux-x64",
            "linux-arm64",
            "macos-arm64",
            "windows-x64",
            "windows-arm64",
            "ios-sim-arm64",
        ] {
            let dest = runtime(root.path(), &format!("runtime-gb-{host}"), "1.0.0");
            for n in 0..37 {
                crate::fixture_file(
                    dest.join(format!("LICENSE-{n:02}")),
                    format!("Notice {n}\n"),
                )
                .unwrap();
            }
            if host == "windows-x64" {
                crate::fixture_file(dest.join("LICENSE-00"), "Notice 0\r\n").unwrap();
            }
        }
        let other_guest = runtime(root.path(), "runtime-nds-linux-x64", "1.0.0");
        crate::fixture_file(other_guest.join("LICENSE"), "Nintendo DS notice\n").unwrap();
        let other_version = runtime(root.path(), "runtime-gb-ios-sim-arm64", "2.0.0");
        crate::fixture_file(other_version.join("LICENSE-00"), "Game Boy 2.0 notice\n").unwrap();
        let files = super::installed("runtime", &fixture_manager(root.path()));
        assert_eq!(files.len(), 40);
        assert!(files.iter().any(
            |f| f.path == "runtime-gb-ios-sim-arm64/1.0.0/LICENSE-00" && f.text == "Notice 0\n"
        ));
        assert!(files.iter().any(
            |f| f.path == "runtime-gb-windows-x64/1.0.0/LICENSE-00" && f.text == "Notice 0\r\n"
        ));
        assert!(files
            .iter()
            .any(|f| f.path == "runtime-gb-ios-sim-arm64/2.0.0/LICENSE-00"));
        assert!(files
            .iter()
            .any(|f| f.path == "runtime-nds-linux-x64/1.0.0/LICENSE"));
    }

    #[test]
    fn warns_only_when_a_unique_notice_exceeds_the_count_limit() {
        let root = tempfile::tempdir().unwrap();
        let first = runtime(root.path(), "runtime-gb-linux-x64", "1.0.0");
        let second = runtime(root.path(), "runtime-gb-macos-arm64", "1.0.0");
        for n in 0..128 {
            for dest in [&first, &second] {
                crate::fixture_file(dest.join(format!("LICENSE-{n:03}")), "Notice.\n").unwrap();
            }
        }
        let manager = fixture_manager(root.path());
        let report = super::installed_report("runtime", &manager);
        assert_eq!(report.notices.len(), 128);
        assert!(!report.omitted_by_limit);
        crate::fixture_file(second.join("LICENSE-128"), "A different notice.\n").unwrap();
        let report = super::installed_report("runtime", &manager);
        assert_eq!(report.notices.len(), 128);
        assert!(report.omitted_by_limit);
    }

    #[test]
    fn oversized_notice_sets_warning_without_hiding_a_small_notice() {
        let root = tempfile::tempdir().unwrap();
        let dest = runtime(root.path(), "runtime-gb-linux-x64", "1.0.0");
        crate::fixture_file(dest.join("LICENSE-BIG"), vec![0; 2 * 1024 * 1024 + 1]).unwrap();
        crate::fixture_file(dest.join("NOTICE"), "An intact notice.\n").unwrap();
        let report = super::installed_report("runtime", &fixture_manager(root.path()));
        assert_eq!(report.notices.len(), 1);
        assert_eq!(report.notices[0].text, "An intact notice.\n");
        assert!(report.omitted_by_limit);
    }

    #[cfg(unix)]
    #[test]
    fn component_id_symlink_is_not_used_as_a_notice_root() {
        let installed = tempfile::tempdir().unwrap();
        let outside = tempfile::tempdir().unwrap();
        let id = "runtime-gb-linux-x64";
        let dest = runtime(outside.path(), id, "1.0.0");
        crate::fixture_file(dest.join("LICENSE"), "Outside component data\n").unwrap();
        std::os::unix::fs::symlink(outside.path().join(id), installed.path().join(id)).unwrap();
        let manager = fixture_manager(installed.path());
        assert_eq!(
            manager.installed().0.len(),
            1,
            "ensure the scanner sees the component record"
        );
        assert!(super::installed("runtime", &manager).is_empty());
    }

    #[test]
    #[ignore = "requires the real 22.1.8-r1 pack files at RELIFT_LICENSE_COMPONENTS"]
    fn toolchain_conflicting_manifest_hides_real_llvm_notice() {
        let source =
            std::path::PathBuf::from(std::env::var_os("RELIFT_LICENSE_COMPONENTS").unwrap())
                .join("toolchain/22.1.8-r1");
        let root = tempfile::tempdir().unwrap();
        let dest = root.path().join("toolchain/22.1.8-r1");
        std::fs::create_dir_all(&dest).unwrap();
        let manifest_path = dest.join("manifest.json");
        crate::fixture_file(
            &manifest_path,
            std::fs::read(source.join("manifest.json")).unwrap(),
        )
        .unwrap();
        crate::fixture_file(
            dest.join("LICENSE-LLVM.TXT"),
            std::fs::read(source.join("LICENSE-LLVM.TXT")).unwrap(),
        )
        .unwrap();
        let manager = fixture_manager(root.path());
        assert_eq!(super::installed("llvm", &manager).len(), 1);

        let mut manifest: serde_json::Value =
            serde_json::from_slice(&std::fs::read(&manifest_path).unwrap()).unwrap();
        let entries = manifest["files"].as_array_mut().unwrap();
        let mut duplicate = entries
            .iter()
            .find(|entry| entry["path"] == "LICENSE-LLVM.TXT")
            .unwrap()
            .clone();
        duplicate["sha256"] = serde_json::json!("0".repeat(64));
        entries.push(duplicate);
        crate::fixture_file(manifest_path, manifest.to_string()).unwrap();
        assert!(
            super::installed("llvm", &manager).is_empty(),
            "conflicting manifest must not display even a matching notice"
        );
    }

    #[cfg(unix)]
    #[test]
    fn toolchain_parent_symlink_is_not_used_as_a_notice_root() {
        let installed = tempfile::tempdir().unwrap();
        let outside = tempfile::tempdir().unwrap();
        let dest = outside.path().join("toolchain/1.0.0");
        std::fs::create_dir_all(&dest).unwrap();
        let text = "Outside toolchain data\n";
        crate::fixture_file(dest.join("LICENSE-LLVM.TXT"), text).unwrap();
        let entries: Vec<_> = ["bin/clang", "bin/wasm-ld", "sysroot/include/example.h", "resource/example.h", "LICENSE-LLVM.TXT"]
            .iter().map(|path| serde_json::json!({"path":path, "size":text.len(), "sha256":crate::toolchain::hex(text.as_bytes())})).collect();
        let manifest = serde_json::json!({"version":"1.0.0", "target":"wasm32-wasip1", "clang":"bin/clang", "wasm_ld":"bin/wasm-ld", "sysroot":"sysroot", "resource_dir":"resource", "files":entries});
        crate::fixture_file(dest.join("manifest.json"), manifest.to_string()).unwrap();
        assert_eq!(
            super::installed("llvm", &fixture_manager(outside.path())).len(),
            1
        );
        std::os::unix::fs::symlink(
            outside.path().join("toolchain"),
            installed.path().join("toolchain"),
        )
        .unwrap();
        assert!(super::installed("llvm", &fixture_manager(installed.path())).is_empty());
    }

    #[cfg(unix)]
    #[test]
    fn notice_discovery_does_not_read_symlinks() {
        let runtime = tempfile::tempdir().unwrap();
        let outside = tempfile::NamedTempFile::new().unwrap();
        crate::fixture_file(outside.path(), "Do not display data outside the component").unwrap();
        std::os::unix::fs::symlink(outside.path(), runtime.path().join("LICENSE")).unwrap();
        assert!(read_directory(runtime.path()).is_empty());
    }
}
