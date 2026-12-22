//! Build-time notice inventory for the launcher-specific Rust and npm locks.
#[path = "../src/notices/markdown.rs"]
mod markdown;

use base64::{engine::general_purpose::STANDARD, Engine as _};
use flate2::read::GzDecoder;
use serde_json::{json, Value};
use sha2::{Digest, Sha256, Sha512};
use std::{
    collections::{btree_map::Entry, BTreeMap, BTreeSet},
    error::Error,
    fs,
    io::{self, Read},
    path::{Path, PathBuf},
};
use tar::Archive;
use toml::Table;

type Result<T> = std::result::Result<T, Box<dyn Error>>;

const CRATES_IO: &str = "registry+https://github.com/rust-lang/crates.io-index";
const UNCACHED: &str = "Unavailable (locked source archive not cached)";
const NO_NPM_INTEGRITY: &str = "Unavailable (no locked npm SHA-512 integrity)";
const EGUI_REVISION: &str = "6f15dc0e16b26edce1fc2a05212eaf7e749c1d05";
const EGUI_FILES: [(&str, &[u8], &str); 2] = [
    (
        "upstream/LICENSE-APACHE",
        include_bytes!("egui-0.35.0/LICENSE-APACHE"),
        "8173d5c29b4f956d532781d2b86e4e30f83e6b7878dce18c919451d6ba707c90",
    ),
    (
        "upstream/LICENSE-MIT",
        include_bytes!("egui-0.35.0/LICENSE-MIT"),
        "95ca92f5f8ea5231f1580b3a2a799e8260af3114b900e1def5355a7f44bcf60c",
    ),
];
const FONT_FILES: [&str; 4] = [
    "fonts/UFL.txt",
    "fonts/OFL.txt",
    "fonts/Hack-Regular.txt",
    "fonts/emoji-icon-font-mit-license.txt",
];

fn required<'a>(table: &'a Table, key: &str) -> Result<&'a str> {
    table
        .get(key)
        .and_then(toml::Value::as_str)
        .ok_or_else(|| io::Error::other(format!("expected string field {key}")).into())
}

fn sha256(raw: &[u8]) -> String {
    Sha256::digest(raw)
        .iter()
        .map(|byte| format!("{byte:02x}"))
        .collect()
}

fn is_notice(path: &str) -> bool {
    let name = path
        .rsplit('/')
        .next()
        .unwrap_or_default()
        .to_ascii_lowercase();
    let stem = name.split(['-', '_', '.']).next().unwrap_or_default();
    let standard_name = matches!(
        stem,
        "license"
            | "licence"
            | "licenses"
            | "licences"
            | "copying"
            | "notice"
            | "copyright"
            | "authors"
            | "unlicense"
    ) || ["license", "copying", "notice"]
        .iter()
        .any(|prefix| name.starts_with(prefix));
    let licenses_dir = path.rsplit_once('/').is_some_and(|(parent, _)| {
        parent
            .split('/')
            .any(|dir| dir.eq_ignore_ascii_case("LICENSES"))
    });
    if name == "llvm-exception"
        || name == "llvm-exception.txt"
        || name == "copying.lib"
        || (standard_name && name.ends_with("_with_llvm-exception"))
    {
        return true;
    }
    if !standard_name && !licenses_dir {
        return false;
    }
    let Some((_, suffix)) = name.rsplit_once('.') else {
        return true;
    };
    let num = suffix
        .strip_suffix("-or-later")
        .or_else(|| suffix.strip_suffix("-only"))
        .unwrap_or(suffix);
    let numbered = ["apache", "gpl", "lgpl", "agpl", "mpl"]
        .iter()
        .any(|prefix| {
            suffix
                .strip_prefix(prefix)
                .is_some_and(|tail| tail.bytes().all(|c| c.is_ascii_digit()))
        });
    matches!(
        suffix,
        "txt"
            | "md"
            | "markdown"
            | "rst"
            | "html"
            | "htm"
            | "org"
            | "mit"
            | "isc"
            | "zlib"
            | "bsd"
            | "bsd-2-clause"
            | "bsd-3-clause"
    ) || (!num.is_empty() && num.bytes().all(|c| c.is_ascii_digit()))
        || numbered
}

fn package_path(path: &str) -> bool {
    // Archive paths use '/' regardless of the build host. Never extract them.
    path.split('/').all(|part| !matches!(part, "" | "." | ".."))
}

fn read_files(
    raw: &[u8],
    label: &str,
    select: impl Fn(&str) -> bool,
) -> Result<BTreeMap<String, String>> {
    let mut archive = Archive::new(GzDecoder::new(raw));
    let prefix = format!("{label}/");
    let mut files = BTreeMap::new();
    for entry in archive.entries()? {
        let mut entry = entry?;
        if !entry.header().entry_type().is_file() {
            continue;
        }
        let path = entry.path_bytes();
        let Ok(path) = std::str::from_utf8(&path) else {
            continue;
        };
        let Some(path) = path.strip_prefix(&prefix) else {
            continue;
        };
        if !package_path(path) || !select(path) {
            continue;
        }
        let path = path.to_owned();
        let mut text = String::new();
        entry.read_to_string(&mut text)?;
        if files.insert(path.clone(), text).is_some() {
            return Err(io::Error::other(format!("duplicate archive member {path}")).into());
        }
    }
    Ok(files)
}

fn is_egui(name: &str, version: &str) -> bool {
    version == "0.35.0"
        && matches!(
            name,
            "ecolor"
                | "egui"
                | "egui-wgpu"
                | "egui-winit"
                | "emath"
                | "epaint"
                | "epaint_default_fonts"
        )
}

fn egui_files(name: &str, vcs: &Value, files: &mut BTreeMap<String, String>) -> Result<()> {
    if vcs["git"] != json!({"sha1": EGUI_REVISION})
        || vcs["path_in_vcs"] != format!("crates/{name}")
    {
        return Ok(());
    }
    for (path, raw, checksum) in EGUI_FILES {
        if sha256(raw) != checksum {
            return Err(io::Error::other(format!(
                "{path}: egui supplement checksum differs from pinned upstream"
            ))
            .into());
        }
        files.insert(path.to_owned(), std::str::from_utf8(raw)?.to_owned());
    }
    Ok(())
}

fn archived_notice(name: &str, version: &str, label: &str, raw: &[u8]) -> Result<Value> {
    let egui = is_egui(name, version);
    let mut files = read_files(raw, label, |path| {
        path == "Cargo.toml"
            || (egui && path == ".cargo_vcs_info.json")
            || is_notice(path)
            || (name == "epaint_default_fonts" && FONT_FILES.contains(&path))
    })?;
    let manifest: Table = files
        .remove("Cargo.toml")
        .ok_or_else(|| io::Error::other("missing package Cargo.toml"))?
        .parse()?;
    let package = manifest
        .get("package")
        .and_then(toml::Value::as_table)
        .ok_or_else(|| io::Error::other("missing package manifest table"))?;
    if (required(package, "name")?, required(package, "version")?) != (name, version) {
        return Err(io::Error::other("archive manifest identity differs from Cargo.lock").into());
    }
    let license_file = package
        .get("license-file")
        .and_then(toml::Value::as_str)
        .filter(|s| !s.is_empty());
    if let Some(file) = license_file {
        let file = file.strip_prefix("./").unwrap_or(file);
        if !files.contains_key(file) {
            let supplemental = read_files(raw, label, |path| path == file)?;
            if supplemental.is_empty() {
                return Err(io::Error::other(format!(
                    "license-file {file:?} is not a regular package member"
                ))
                .into());
            }
            files.extend(supplemental);
        }
    }
    if let Some(vcs) = files.remove(".cargo_vcs_info.json") {
        egui_files(name, &serde_json::from_str(&vcs)?, &mut files)?;
    }
    let license = package
        .get("license")
        .and_then(toml::Value::as_str)
        .filter(|s| !s.is_empty())
        .unwrap_or(if license_file.is_some() {
            "See upstream license file"
        } else {
            "Not declared by upstream"
        });
    Ok(row(name, version, license, files))
}

fn row(name: &str, version: &str, license: &str, files: BTreeMap<String, String>) -> Value {
    let files: Vec<_> = files
        .into_iter()
        .map(|(path, text)| json!({"path": path, "text": text}))
        .collect();
    json!({"name": name, "version": version, "license": license, "files": files})
}

fn cache_roots(cache: &Path) -> io::Result<Vec<PathBuf>> {
    let entries = match cache.read_dir() {
        Ok(entries) => entries,
        Err(err) if err.kind() == io::ErrorKind::NotFound => return Ok(Vec::new()),
        Err(err) => return Err(err),
    };
    let mut roots = entries
        .map(|entry| entry.map(|entry| entry.path()))
        .collect::<io::Result<Vec<_>>>()?;
    roots.retain(|path| path.is_dir());
    roots.sort();
    Ok(roots)
}

fn npm_notice(name: &str, version: &str, raw: &[u8]) -> Result<Value> {
    let mut files = read_files(raw, "package", |path| {
        let basename = path.rsplit('/').next().unwrap_or(path).to_ascii_lowercase();
        path == "package.json"
            || is_notice(path)
            || ["third-party-", "third_party_", "third-party "]
                .iter()
                .any(|prefix| basename.strip_prefix(prefix).is_some_and(is_notice))
    })?;
    let manifest: Value = serde_json::from_str(
        &files
            .remove("package.json")
            .ok_or_else(|| io::Error::other("missing package/package.json"))?,
    )?;
    if (manifest["name"].as_str(), manifest["version"].as_str()) != (Some(name), Some(version)) {
        return Err(
            io::Error::other("archive manifest identity differs from package-lock.json").into(),
        );
    }
    let license = manifest["license"]
        .as_str()
        .filter(|s| !s.trim().is_empty())
        .unwrap_or("Not declared by upstream");
    if let Some(path) = license.strip_prefix("SEE LICENSE IN ") {
        let path = path.strip_prefix("./").unwrap_or(path);
        if !files.contains_key(path) {
            let supplemental = read_files(raw, "package", |member| member == path)?;
            if supplemental.is_empty() {
                return Err(io::Error::other(format!(
                    "npm license file {path:?} is not a regular package member"
                ))
                .into());
            }
            files.extend(supplemental);
        }
    }
    Ok(row(name, version, license, files))
}

fn npm_integrities(integrity: Option<&str>) -> Result<Vec<[u8; 64]>> {
    let mut digests = Vec::new();
    for token in integrity.unwrap_or_default().split_ascii_whitespace() {
        let Some(encoded) = token.strip_prefix("sha512-") else {
            continue;
        };
        let base64 = encoded.split('?').next().unwrap_or_default();
        let digest: [u8; 64] = STANDARD
            .decode(base64)
            .ok()
            .and_then(|bytes| bytes.try_into().ok())
            .ok_or_else(|| io::Error::other("invalid locked npm SHA-512 integrity"))?;
        digests.push(digest);
    }
    digests.sort_unstable();
    digests.dedup();
    Ok(digests)
}

fn cached_npm_notice(
    name: &str,
    version: &str,
    digests: &[[u8; 64]],
    content: Option<&Path>,
    watch: &mut impl FnMut(&Path),
) -> Result<Value> {
    if digests.is_empty() {
        return Ok(row(name, version, NO_NPM_INTEGRITY, BTreeMap::new()));
    }
    if let Some(content) = content {
        for digest in digests {
            let hex: String = digest.iter().map(|byte| format!("{byte:02x}")).collect();
            let path = content.join(&hex[..2]).join(&hex[2..4]).join(&hex[4..]);
            // Watch even an absent entry so a later cache fill regenerates the notice.
            watch(&path);
            let raw = match fs::read(&path) {
                Ok(raw) => raw,
                Err(err) if err.kind() == io::ErrorKind::NotFound => continue,
                Err(err) => return Err(err.into()),
            };
            let actual: [u8; 64] = Sha512::digest(&raw).into();
            if &actual != digest {
                return Err(
                    io::Error::other("archive integrity differs from package-lock.json").into(),
                );
            }
            return npm_notice(name, version, &raw);
        }
    }
    Ok(row(name, version, UNCACHED, BTreeMap::new()))
}

fn validate_npm_manifest(web: &Path, root: &Value, watch: &mut impl FnMut(&Path)) -> Result<()> {
    let path = web.join("package.json");
    watch(&path);
    let manifest: Value = serde_json::from_slice(
        &fs::read(&path).map_err(|err| io::Error::other(format!("web/package.json: {err}")))?,
    )?;
    if !manifest.is_object() || !root.is_object() {
        return Err(
            io::Error::other("expected package.json and lock packages[\"\"] objects").into(),
        );
    }
    for key in ["name", "version", "workspaces"] {
        if manifest.get(key) != root.get(key) {
            return Err(io::Error::other(format!(
                "package.json {key} differs from package-lock.json packages[\"\"]"
            ))
            .into());
        }
    }
    fn dependencies<'a>(pkg: &'a Value, key: &str) -> Result<BTreeMap<&'a str, &'a str>> {
        let Some(map) = pkg.get(key) else {
            return Ok(BTreeMap::new());
        };
        map.as_object()
            .ok_or_else(|| io::Error::other(format!("expected package.json/lock {key} object")))?
            .iter()
            .map(|(name, range)| {
                range
                    .as_str()
                    .map(|range| (name.as_str(), range))
                    .ok_or_else(|| {
                        io::Error::other(format!("expected package.json/lock {key}.{name} string"))
                            .into()
                    })
            })
            .collect()
    }
    for key in [
        "dependencies",
        "devDependencies",
        "optionalDependencies",
        "peerDependencies",
    ] {
        let mut manifest_deps = dependencies(&manifest, key)?;
        let mut locked_deps = dependencies(root, key)?;
        if key == "dependencies" {
            // npm normalizes duplicate names in favor of optionalDependencies.
            for name in dependencies(&manifest, "optionalDependencies")?.keys() {
                manifest_deps.remove(name);
                locked_deps.remove(name);
            }
        }
        if manifest_deps != locked_deps {
            return Err(io::Error::other(format!(
                "package.json {key} differs from package-lock.json packages[\"\"]"
            ))
            .into());
        }
    }
    Ok(())
}

type LockedNpmPackages = BTreeMap<(String, String), Vec<[u8; 64]>>;

fn npm_packages(web: &Path, watch: &mut impl FnMut(&Path)) -> Result<LockedNpmPackages> {
    for name in [
        "npm-shrinkwrap.json",
        "yarn.lock",
        "pnpm-lock.yaml",
        "bun.lock",
        "bun.lockb",
    ] {
        if web.join(name).try_exists()? {
            return Err(io::Error::other(format!(
                "web/{name}: unsupported web dependency lockfile"
            ))
            .into());
        }
    }
    let lock_path = web.join("package-lock.json");
    let raw = match fs::read(&lock_path) {
        Ok(raw) => raw,
        Err(err) if err.kind() == io::ErrorKind::NotFound => {
            if web.join("package.json").try_exists()? {
                return Err(io::Error::other(
                    "web/package.json requires a package-lock.json for notices",
                )
                .into());
            }
            return Ok(BTreeMap::new());
        }
        Err(err) => return Err(err.into()),
    };
    watch(&lock_path);
    let lock: Value = serde_json::from_slice(&raw)?;
    if !matches!(lock["lockfileVersion"].as_u64(), Some(2 | 3)) {
        return Err(io::Error::other("lockfileVersion must be 2 or 3").into());
    }
    let packages = lock["packages"]
        .as_object()
        .ok_or_else(|| io::Error::other("missing packages object"))?;
    validate_npm_manifest(web, &lock["packages"][""], watch)?;
    let mut locked = BTreeMap::new();
    for (path, pkg) in packages {
        // The root and workspace source paths are not installed dependencies.
        let Some(installed_name) = path
            .rsplit_once("/node_modules/")
            .map(|(_, name)| name)
            .or_else(|| path.strip_prefix("node_modules/"))
        else {
            continue;
        };
        if pkg["dev"].as_bool() == Some(true) {
            continue;
        }
        // `devOptional` is also reachable through a production optional edge.
        if pkg["link"].as_bool() == Some(true) {
            return Err(io::Error::other(format!(
                "{path}: review unsupported linked npm dependency"
            ))
            .into());
        }
        let name = pkg["name"].as_str().unwrap_or(installed_name); // npm aliases
        let version = pkg["version"]
            .as_str()
            .filter(|s| !s.is_empty())
            .ok_or_else(|| io::Error::other(format!("{path}: missing locked package version")))?;
        let digests = npm_integrities(pkg["integrity"].as_str())
            .map_err(|err| io::Error::other(format!("{path}: {err}")))?;
        match locked.entry((name.to_owned(), version.to_owned())) {
            Entry::Vacant(entry) => {
                entry.insert(digests);
            }
            Entry::Occupied(entry) if entry.get() != &digests => {
                return Err(io::Error::other(format!(
                    "{path}: conflicting locked integrity for {name}@{version}"
                ))
                .into());
            }
            _ => {}
        }
    }
    Ok(locked)
}

/// The docgen page is authoritative when present. Before that page lands,
/// generate the private-branch reader inventory from verified archives.
pub fn generate(
    launcher: &Path,
    cargo_home: &Path,
    npm_cache: Option<&Path>,
    mut watch: impl FnMut(&Path),
) -> Result<Vec<u8>> {
    let docs = launcher.join("../docs/project/third-party-licenses.md");
    match fs::read_to_string(&docs) {
        Ok(page) => {
            watch(&docs);
            from_document(&page, launcher, &mut watch)
                .map_err(|error| io::Error::other(format!("{}: {error}", docs.display())).into())
        }
        Err(error) if error.kind() == io::ErrorKind::NotFound => {
            if let Some(dir) = docs.parent().filter(|dir| dir.is_dir()) {
                watch(dir); // Re-run if the consolidated page is introduced.
            }
            generate_from_archives(launcher, cargo_home, npm_cache, watch)
        }
        Err(error) => Err(error.into()),
    }
}

fn from_document(page: &str, launcher: &Path, watch: &mut impl FnMut(&Path)) -> Result<Vec<u8>> {
    use markdown::Ecosystem;
    let (notices, inventories) = markdown::split_document(page).map_err(io::Error::other)?;
    let lock = fs::read(launcher.join("Cargo.lock"))?;
    let inventory = markdown::read_launcher_inventory(inventories, Ecosystem::Cargo)
        .map_err(io::Error::other)?
        .ok_or_else(|| io::Error::other("missing launcher Cargo section; run docgen update"))?;
    validate_lock_digest("Cargo.lock", inventory.lock_sha256, &lock)?;
    validate_cargo_inventory(&inventory, &lock)?;
    let mut rows = table_rows(inventory, "cargo");
    let web = launcher.join("web");
    let npm = npm_packages(&web, watch)?;
    let npm_inventory =
        markdown::read_launcher_inventory(inventories, Ecosystem::Npm).map_err(io::Error::other)?;
    if let Some(inventory) = npm_inventory {
        let lock = fs::read(web.join("package-lock.json"))?;
        validate_lock_digest("web/package-lock.json", inventory.lock_sha256, &lock)?;
        let actual: BTreeSet<_> = inventory
            .packages
            .iter()
            .map(|p| (p.name, p.version))
            .collect();
        let expected: BTreeSet<_> = npm
            .keys()
            .map(|(name, version)| (name.as_str(), version.as_str()))
            .collect();
        if actual != expected {
            return Err(io::Error::other("launcher npm inventory drift: rows do not match web/package-lock.json; run docgen update").into());
        }
        rows.extend(table_rows(inventory, "npm"));
    } else if !npm.is_empty() {
        return Err(io::Error::other(
            "missing launcher npm inventory for web/package-lock.json; run docgen update",
        )
        .into());
    }
    for notice in notices {
        if notice
            .artifacts
            .split(',')
            .any(|artifact| artifact.trim() == "launcher")
        {
            let mut row = row(
                notice.name,
                notice.version,
                notice.spdx,
                BTreeMap::from([(notice.id.to_owned(), notice.text.to_owned())]),
            );
            row["bundled"] = json!(true);
            if notice.source.starts_with("https://")
                && !notice.source.chars().any(char::is_whitespace)
            {
                row["source"] = json!(notice.source);
            }
            rows.push(row);
        }
    }
    sorted_json(rows)
}

fn validate_cargo_inventory(inventory: &markdown::Inventory<'_>, lock: &[u8]) -> Result<()> {
    let targets = inventory.cargo_targets.as_ref().ok_or_else(|| {
        io::Error::other("missing launcher Cargo identity frame; run docgen update")
    })?;
    let expected: BTreeSet<_> = targets
        .values()
        .flatten()
        .map(|(name, version)| (name.as_str(), version.as_str()))
        .collect();
    let lock: Table = std::str::from_utf8(lock)?.parse()?;
    let all_locked: BTreeSet<_> = cargo_packages(&lock)?
        .map(|pkg| {
            let pkg = pkg?;
            Ok((required(pkg, "name")?, required(pkg, "version")?))
        })
        .collect::<Result<_>>()?;
    if !expected.is_subset(&all_locked) {
        return Err(io::Error::other(
            "launcher Cargo inventory drift: identity frame contains crates not in Cargo.lock; run docgen update",
        ).into());
    }
    let actual_rows = inventory.packages.iter().map(|pkg| (pkg.name, pkg.version));
    let actual: BTreeSet<_> = actual_rows.clone().collect();
    if expected != actual {
        return Err(io::Error::other(format!(
            "launcher Cargo inventory drift: rows do not match the locked launcher targets \
             (first missing: {:?}; first unexpected: {:?}); run docgen update",
            expected.difference(&actual).next(),
            actual.difference(&expected).next()
        ))
        .into());
    }
    if expected.iter().copied().ne(actual_rows) {
        return Err(io::Error::other(
            "launcher Cargo inventory drift: row order does not match the identity frame; run docgen update",
        ).into());
    }
    let mut actual_targets = BTreeMap::<_, Vec<_>>::new();
    for pkg in &inventory.packages {
        for target in pkg.targets.split(", ") {
            actual_targets
                .entry(target)
                .or_default()
                .push((pkg.name, pkg.version));
        }
    }
    if targets.len() != actual_targets.len()
        || targets.iter().any(|(target, crates)| {
            actual_targets.get(target.as_str()).is_none_or(|actual| {
                crates
                    .iter()
                    .map(|(name, version)| (name.as_str(), version.as_str()))
                    .ne(actual.iter().copied())
            })
        })
    {
        return Err(io::Error::other(
            "launcher Cargo inventory drift: row targets do not match the identity frame; run docgen update",
        ).into());
    }
    Ok(())
}

fn validate_lock_digest(path: &str, expected: &str, lock: &[u8]) -> Result<()> {
    if sha256(lock) != expected {
        return Err(io::Error::other(format!("notice inventory drift: {path} SHA-256 does not match the docgen page; run docgen update")).into());
    }
    Ok(())
}

fn table_rows(inventory: markdown::Inventory<'_>, ecosystem: &str) -> Vec<Value> {
    inventory
        .packages
        .into_iter()
        .map(|package| {
            let files = package
                .files
                .into_iter()
                .map(|(path, text)| (path, text.to_owned()))
                .collect();
            let mut row = row(package.name, package.version, &package.spdx, files);
            row["ecosystem"] = json!(ecosystem);
            row
        })
        .collect()
}

fn cargo_packages(lock: &Table) -> Result<impl Iterator<Item = Result<&Table>>> {
    let packages = lock
        .get("package")
        .and_then(toml::Value::as_array)
        .ok_or_else(|| io::Error::other("Cargo.lock has no package array"))?;
    Ok(packages.iter().filter_map(|pkg| match pkg.as_table() {
        Some(pkg) if pkg.contains_key("source") => Some(Ok(pkg)),
        Some(_) => None, // First-party path crates.
        None => Some(Err(io::Error::other("invalid Cargo.lock package").into())),
    }))
}

/// Not a linked SBOM: this is the launcher lock inventory. Only verified
/// archives can supply notice text; missing sources stay explicit.
pub(super) fn generate_from_archives(
    launcher: &Path,
    cargo_home: &Path,
    npm_cache: Option<&Path>,
    mut watch: impl FnMut(&Path),
) -> Result<Vec<u8>> {
    let npm = npm_packages(&launcher.join("web"), &mut watch)
        .map_err(|err| io::Error::other(format!("web/package-lock.json: {err}")))?;
    let lock: Table = fs::read_to_string(launcher.join("Cargo.lock"))?.parse()?;
    let cache = cargo_home.join("registry/cache");
    let roots = cache_roots(&cache)?;
    let mut missing = false;
    let mut rows = Vec::new();
    let mut cargo_ids = BTreeSet::new();
    for pkg in cargo_packages(&lock)? {
        let pkg = pkg?;
        let source = &pkg["source"];
        let name = required(pkg, "name")?;
        let version = required(pkg, "version")?;
        let label = format!("{name}-{version}");
        if !cargo_ids.insert((name, version)) {
            return Err(io::Error::other(format!("Cargo.lock: duplicate package {label}")).into());
        }
        if source.as_str() != Some(CRATES_IO) {
            return Err(io::Error::other(format!(
                "{label}: review unsupported locked source {source}"
            ))
            .into());
        }
        let checksum = required(pkg, "checksum")?;
        let mut saw_archive = false;
        let mut verified = None;
        for root in &roots {
            let path = root.join(format!("{label}.crate"));
            if !path.is_file() {
                continue;
            }
            saw_archive = true;
            let raw = fs::read(&path)?;
            if sha256(&raw) == checksum {
                watch(&path);
                verified = Some(
                    archived_notice(name, version, &label, &raw)
                        .map_err(|err| io::Error::other(format!("{label}: {err}")))?,
                );
                break;
            }
        }
        let mut row = match verified {
            Some(row) => row,
            None if saw_archive => {
                return Err(io::Error::other(format!(
                    "{label}: archive checksum differs from Cargo.lock"
                ))
                .into())
            }
            None => {
                missing = true;
                row(name, version, UNCACHED, BTreeMap::new())
            }
        };
        row["ecosystem"] = json!("cargo");
        rows.push(row);
    }
    if missing {
        watch(&cache); // A later Cargo fetch can fill in missing platform sources.
    }
    let content = npm_cache.map(|cache| cache.join("_cacache/content-v2/sha512"));
    for ((name, version), digests) in &npm {
        let mut row = cached_npm_notice(name, version, digests, content.as_deref(), &mut watch)
            .map_err(|err| io::Error::other(format!("{name}@{version}: {err}")))?;
        row["ecosystem"] = json!("npm");
        rows.push(row);
    }
    let bytes = sorted_json(rows)?;
    validate_inventory(
        &bytes,
        cargo_ids
            .into_iter()
            .map(|(name, version)| ("cargo", name, version))
            .chain(
                npm.keys()
                    .map(|(name, version)| ("npm", name.as_str(), version.as_str())),
            ),
    )?;
    Ok(bytes)
}

fn sorted_json(mut rows: Vec<Value>) -> Result<Vec<u8>> {
    rows.sort_by_cached_key(|row| {
        let name = row["name"].as_str().unwrap_or_default();
        (
            name.to_ascii_lowercase(),
            name.to_owned(),
            row["version"].as_str().unwrap_or_default().to_owned(),
        )
    });
    let mut bytes = serde_json::to_vec(&rows)?;
    bytes.push(b'\n');
    Ok(bytes)
}

pub(super) fn validate_inventory<'a>(
    bytes: &[u8],
    ids: impl IntoIterator<Item = (&'a str, &'a str, &'a str)>,
) -> Result<()> {
    let rows: Vec<Value> = serde_json::from_slice(bytes)?;
    let mut expected: Vec<_> = ids.into_iter().collect();
    let mut actual = Vec::with_capacity(rows.len());
    for row in &rows {
        let (Some(ecosystem), Some(name), Some(version)) = (
            row["ecosystem"].as_str(),
            row["name"].as_str(),
            row["version"].as_str(),
        ) else {
            return Err(io::Error::other("malformed generated notice inventory identity").into());
        };
        actual.push((ecosystem, name, version));
    }
    expected.sort_unstable();
    actual.sort_unstable();
    if expected != actual {
        let first_diff = expected
            .iter()
            .zip(&actual)
            .position(|(left, right)| left != right)
            .unwrap_or(expected.len().min(actual.len()));
        return Err(io::Error::other(format!(
            "generated notice inventory does not match Cargo.lock and package-lock.json: expected {:?}, found {:?}",
            expected.get(first_diff), actual.get(first_diff),
        )).into());
    }
    Ok(())
}
