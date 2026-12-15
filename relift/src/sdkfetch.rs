//! External SDK archives a project declares by URL and SHA-256.
//!
//! A project that lifts a library it may not redistribute names where the
//! vendor publishes it, in `relift.toml`:
//!
//! ```toml
//! [[sdk]]
//! name = "vendor-sdk"
//! url = "https://example.com/sdk-1.2.3.zip"
//! sha256 = "<64 hex digits>"
//! strip = 1          # leading path components to drop when extracting (default 0)
//! ```
//!
//! Before lifting, relift downloads each archive that is not in the cache yet,
//! checks it against the hash (a file that does not match is never unpacked),
//! unpacks it with the system `tar` (`.tar`, `.tar.gz`, `.tar.xz`, `.tar.zst`,
//! `.tgz`) or `unzip` (`.zip`), and keeps the tree in
//! `<cache>/sdk/external/<sha256>/` with a `.complete` marker, so a second
//! build needs no network and a half-made tree is never used. A file that is
//! not an archive (`.dll`, `.so`, `.exe`, anything else) is stored as it is,
//! under its own name. No vendor bits ever enter a repository: only the URL
//! and the hash do.
//!
//! An entry that would land outside the folder (an absolute path, a `..`
//! component, a link that points out) fails the whole unpack.

use std::path::{Component, Path, PathBuf};

use sha2::{Digest, Sha256};

use crate::appimage_runtime::{download, unique};
use crate::import::BoxError;

/// One `[[sdk]]` entry of a project file.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Sdk {
    /// The name the project refers to it by (letters, digits, `-` and `_`).
    pub name: String,
    /// Where to fetch it (`https://`, or `file://` for a mirror on disk).
    pub url: String,
    /// The SHA-256 of the file at `url`, lowercase hex.
    pub sha256: String,
    /// Leading path components to drop from every archive entry.
    pub strip: u32,
}

/// The folder where the unpacked SDK with hash `sha256` lives.
#[must_use]
pub fn folder(cache_root: &Path, sha256: &str) -> PathBuf {
    cache_root.join("sdk").join("external").join(sha256)
}

fn hex(bytes: &[u8]) -> String {
    use std::fmt::Write;
    bytes.iter().fold(String::new(), |mut s, b| {
        let _ = write!(s, "{b:02x}");
        s
    })
}

/// The `[[sdk]]` entries of the project file text `text`.
///
/// # Errors
///
/// The text is not TOML, or an entry lacks a key, repeats a name, has a name
/// with other characters than letters, digits, `-` and `_`, a hash that is
/// not 64 hex digits, or a URL that is neither `https://`, `http://` nor
/// `file://`.
pub fn parse(text: &str) -> Result<Vec<Sdk>, BoxError> {
    let table: toml::Table = text.parse()?;
    let Some(list) = table.get("sdk") else {
        return Ok(Vec::new());
    };
    let list = list
        .as_array()
        .ok_or("sdk must be an array of tables: write [[sdk]]")?;
    let mut out: Vec<Sdk> = Vec::new();
    for (i, item) in list.iter().enumerate() {
        let t = item.as_table().ok_or("sdk entries are tables")?;
        let text_of = |key: &str| -> Result<String, BoxError> {
            t.get(key)
                .and_then(toml::Value::as_str)
                .map(str::to_owned)
                .ok_or_else(|| {
                    format!("sdk #{}: the key {key} is missing or not a string", i + 1).into()
                })
        };
        let name = text_of("name")?;
        let url = text_of("url")?;
        let sha256 = text_of("sha256")?.to_lowercase();
        if name.is_empty()
            || !name
                .bytes()
                .all(|b| b.is_ascii_alphanumeric() || b == b'-' || b == b'_')
        {
            return Err(format!("sdk {name:?}: a name is letters, digits, - and _").into());
        }
        if out.iter().any(|s| s.name == name) {
            return Err(format!("sdk {name}: the name is used twice").into());
        }
        if sha256.len() != 64 || !sha256.bytes().all(|b| b.is_ascii_hexdigit()) {
            return Err(format!("sdk {name}: sha256 is 64 hex digits").into());
        }
        if !["https://", "http://", "file://"]
            .iter()
            .any(|p| url.starts_with(p))
        {
            return Err(format!("sdk {name}: the url is https://, http:// or file://").into());
        }
        let strip = match t.get("strip") {
            None => 0,
            Some(v) => v
                .as_integer()
                .and_then(|n| u32::try_from(n).ok())
                .filter(|n| *n <= 16)
                .ok_or_else(|| format!("sdk {name}: strip is a count from 0 to 16"))?,
        };
        out.push(Sdk {
            name,
            url,
            sha256,
            strip,
        });
    }
    Ok(out)
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
enum Kind {
    Tar,
    Zip,
    File,
}

fn kind_of(url: &str) -> Kind {
    let path = url.split(['?', '#']).next().unwrap_or(url).to_lowercase();
    if [".tar", ".tar.gz", ".tgz", ".tar.xz", ".tar.zst", ".tar.bz2"]
        .iter()
        .any(|e| path.ends_with(e))
    {
        Kind::Tar
    } else if path.ends_with(".zip") {
        Kind::Zip
    } else {
        Kind::File
    }
}

fn file_name_of(url: &str) -> String {
    let path = url.split(['?', '#']).next().unwrap_or(url);
    let name = path.rsplit('/').next().unwrap_or("");
    if name.is_empty() || name == "." || name == ".." {
        "sdk.bin".into()
    } else {
        name.to_owned()
    }
}

/// Whether the archive entry name `name` stays inside the folder after
/// dropping `strip` leading components.
fn entry_ok(name: &str) -> bool {
    let p = Path::new(name);
    !p.is_absolute()
        && !name.starts_with('/')
        && !name.contains('\\')
        && p.components()
            .all(|c| matches!(c, Component::Normal(_) | Component::CurDir))
}

fn list(kind: Kind, archive: &Path) -> Result<Vec<String>, String> {
    let out = match kind {
        Kind::Tar => relift_proc::command("tar").arg("-tf").arg(archive).output(),
        _ => relift_proc::command("unzip")
            .arg("-Z1")
            .arg(archive)
            .output(),
    }
    .map_err(|e| format!("{}: {e}", if kind == Kind::Tar { "tar" } else { "unzip" }))?;
    if !out.status.success() {
        return Err(String::from_utf8_lossy(&out.stderr).trim().to_owned());
    }
    Ok(String::from_utf8_lossy(&out.stdout)
        .lines()
        .map(str::to_owned)
        .collect())
}

/// Every link under `root` must resolve inside it.
fn links_stay_inside(root: &Path) -> Result<(), String> {
    let root = root
        .canonicalize()
        .map_err(|e| format!("{}: {e}", root.display()))?;
    let mut stack = vec![root.clone()];
    while let Some(dir) = stack.pop() {
        for e in std::fs::read_dir(&dir).map_err(|e| format!("{}: {e}", dir.display()))? {
            let e = e.map_err(|e| e.to_string())?;
            let ft = e.file_type().map_err(|e| e.to_string())?;
            if ft.is_symlink() {
                let target = e.path().canonicalize().map_err(|_| {
                    format!(
                        "{}: a link that points nowhere inside the archive",
                        e.path().display()
                    )
                })?;
                if !target.starts_with(&root) {
                    return Err(format!(
                        "{}: a link that points out of the folder",
                        e.path().display()
                    ));
                }
            } else if ft.is_dir() {
                stack.push(e.path());
            }
        }
    }
    Ok(())
}

fn unpack(kind: Kind, archive: &Path, into: &Path, strip: u32) -> Result<(), String> {
    let names = list(kind, archive)?;
    if let Some(bad) = names.iter().find(|n| !entry_ok(n)) {
        return Err(format!(
            "the archive has an entry that leaves the folder: {bad:?}"
        ));
    }
    std::fs::create_dir_all(into).map_err(|e| format!("{}: {e}", into.display()))?;
    let out = match kind {
        Kind::Tar => relift_proc::command("tar")
            .arg("-xf")
            .arg(archive)
            .arg("-C")
            .arg(into)
            .arg(format!("--strip-components={strip}"))
            .output(),
        _ => relift_proc::command("unzip")
            .arg("-q")
            .arg("-o")
            .arg(archive)
            .arg("-d")
            .arg(into)
            .output(),
    }
    .map_err(|e| e.to_string())?;
    if !out.status.success() {
        return Err(String::from_utf8_lossy(&out.stderr).trim().to_owned());
    }
    if kind == Kind::Zip && strip > 0 {
        strip_folders(into, strip)?;
    }
    links_stay_inside(into)
}

/// Moves the contents of `strip` single-level folders up, as tar's
/// `--strip-components` does, for an unzipped tree.
fn strip_folders(dir: &Path, strip: u32) -> Result<(), String> {
    for _ in 0..strip {
        let mut first = std::fs::read_dir(dir).map_err(|e| e.to_string())?;
        let one = match (first.next(), first.next()) {
            (Some(Ok(e)), None) if e.path().is_dir() => e.path(),
            _ => return Err("strip: the archive has more than one top-level entry".into()),
        };
        let held = dir.join(format!(".strip-{}", unique()));
        std::fs::rename(&one, &held).map_err(|e| e.to_string())?;
        for e in std::fs::read_dir(&held).map_err(|e| e.to_string())? {
            let e = e.map_err(|e| e.to_string())?;
            std::fs::rename(e.path(), dir.join(e.file_name())).map_err(|e| e.to_string())?;
        }
        std::fs::remove_dir(&held).map_err(|e| e.to_string())?;
    }
    Ok(())
}

/// The unpacked tree of `sdk`: the cached one when complete, else fetched,
/// verified, unpacked and moved into place in one rename, so builds running at
/// once never see a part. `fetch` gets the URL and a path to write.
///
/// # Errors
///
/// The download fails or does not have the pinned hash, or the archive cannot
/// be unpacked or holds an entry that leaves the folder.
pub fn ensure_with(
    cache_root: &Path,
    sdk: &Sdk,
    fetch: &dyn Fn(&str, &Path) -> Result<(), String>,
) -> Result<PathBuf, BoxError> {
    let dest = folder(cache_root, &sdk.sha256);
    if dest.join(".complete").is_file() {
        return Ok(dest);
    }
    let parent = dest.parent().ok_or("the sdk cache has no folder")?;
    std::fs::create_dir_all(parent).map_err(|e| format!("{}: {e}", parent.display()))?;
    let part = parent.join(format!(".part-{}", unique()));
    let file = part.join(".download");
    let result = (|| -> Result<(), String> {
        std::fs::create_dir_all(&part).map_err(|e| format!("{}: {e}", part.display()))?;
        fetch(&sdk.url, &file)?;
        let got = hex(&Sha256::digest(
            std::fs::read(&file).map_err(|e| format!("{}: {e}", file.display()))?,
        ));
        if got != sdk.sha256 {
            return Err(format!(
                "the download has SHA-256 {got}, not the pinned {}; it was not used",
                sdk.sha256
            ));
        }
        let tree = part.join("tree");
        match kind_of(&sdk.url) {
            Kind::File => {
                std::fs::create_dir_all(&tree).map_err(|e| e.to_string())?;
                let bytes = std::fs::read(&file).map_err(|e| e.to_string())?;
                relift_cache::write_if_changed(&tree.join(file_name_of(&sdk.url)), &bytes)
                    .map_err(|e| e.to_string())?;
            }
            k => unpack(k, &file, &tree, sdk.strip)?,
        }
        relift_cache::write_if_changed(&tree.join(".complete"), sdk.sha256.as_bytes())
            .map_err(|e| e.to_string())?;
        match std::fs::rename(&tree, &dest) {
            Ok(()) => Ok(()),
            Err(_) if dest.join(".complete").is_file() => Ok(()),
            Err(e) => {
                let _ = std::fs::remove_dir_all(&dest);
                std::fs::rename(&tree, &dest).map_err(|_| format!("{}: {e}", dest.display()))
            }
        }
    })();
    let _ = std::fs::remove_dir_all(&part);
    result.map_err(|e| {
        format!(
            "sdk {} ({}): {e}\nDownload it on a machine with network access, unpack it into {} and create the file .complete there, or fix the url and sha256 in relift.toml",
            sdk.name,
            sdk.url,
            dest.display()
        )
    })?;
    Ok(dest)
}

/// [`ensure_with`], downloading with `curl`.
///
/// # Errors
///
/// As [`ensure_with`].
pub fn ensure(cache_root: &Path, sdk: &Sdk) -> Result<PathBuf, BoxError> {
    ensure_with(cache_root, sdk, &download)
}

/// Every SDK the project file `file` declares, ensured: its name and folder.
/// A project without the file or without `[[sdk]]` has none.
///
/// # Errors
///
/// The file cannot be read or parsed, or an SDK cannot be ensured.
pub fn ensure_project(file: &Path, cache_root: &Path) -> Result<Vec<(String, PathBuf)>, BoxError> {
    let text = match std::fs::read_to_string(file) {
        Ok(t) => t,
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => return Ok(Vec::new()),
        Err(e) => return Err(format!("{}: {e}", file.display()).into()),
    };
    parse(&text)
        .map_err(|e| format!("{}: {e}", file.display()))?
        .iter()
        .map(|s| Ok((s.name.clone(), ensure(cache_root, s)?)))
        .collect()
}

/// `text` with every `${sdk:<name>}` replaced by that SDK's folder, so a
/// project can point a path at the unpacked tree.
///
/// # Errors
///
/// A name in `text` is not among `sdks`.
pub fn substitute(text: &str, sdks: &[(String, PathBuf)]) -> Result<String, BoxError> {
    let mut out = String::new();
    let mut rest = text;
    while let Some(at) = rest.find("${sdk:") {
        out.push_str(&rest[..at]);
        let tail = &rest[at + 6..];
        let end = tail
            .find('}')
            .ok_or("a ${sdk: reference has no closing }")?;
        let name = &tail[..end];
        let (_, dir) = sdks
            .iter()
            .find(|(n, _)| n == name)
            .ok_or_else(|| format!("no [[sdk]] named {name} in the project file"))?;
        out.push_str(&dir.to_string_lossy());
        rest = &tail[end + 1..];
    }
    out.push_str(rest);
    Ok(out)
}

#[cfg(test)]
mod tests {
    use std::cell::Cell;

    use super::*;

    fn scratch(name: &str) -> PathBuf {
        let d = Path::new(env!("CARGO_MANIFEST_DIR"))
            .join("../target/tmp")
            .join(format!("sdkfetch-{name}"));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(&d).unwrap();
        d
    }

    fn put(path: &Path, bytes: &[u8]) {
        relift_cache::write_if_changed(path, bytes).unwrap();
    }

    fn sha_of(bytes: &[u8]) -> String {
        hex(&Sha256::digest(bytes))
    }

    /// A `tar` archive (made by the system tar) of `files`, as bytes.
    fn tar_of(dir: &Path, files: &[(&str, &str)]) -> Vec<u8> {
        let src = dir.join("src");
        for (name, body) in files {
            let p = src.join(name);
            std::fs::create_dir_all(p.parent().unwrap()).unwrap();
            put(&p, body.as_bytes());
        }
        let out = dir.join("a.tar");
        let st = relift_proc::command("tar")
            .arg("-cf")
            .arg(&out)
            .arg("-C")
            .arg(&src)
            .args(files.iter().map(|(n, _)| n))
            .status()
            .unwrap();
        assert!(st.success());
        std::fs::read(out).unwrap()
    }

    fn sdk(name: &str, url: &str, bytes: &[u8], strip: u32) -> Sdk {
        Sdk {
            name: name.into(),
            url: url.into(),
            sha256: sha_of(bytes),
            strip,
        }
    }

    fn serving<'a>(
        bytes: &'a [u8],
        calls: &'a Cell<u32>,
    ) -> impl Fn(&str, &Path) -> Result<(), String> + 'a {
        move |_, to| {
            calls.set(calls.get() + 1);
            relift_cache::write_if_changed(to, bytes)
                .map(|_| ())
                .map_err(|e| e.to_string())
        }
    }

    const H: &str = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

    #[test]
    fn a_project_without_sdk_entries_has_none() {
        assert!(parse("[game]\nguest = \"windows\"\n").unwrap().is_empty());
    }

    #[test]
    fn sdk_entries_are_read_with_their_keys() {
        let t = format!(
            "[[sdk]]\nname = \"a-b_1\"\nurl = \"https://x.test/f.zip\"\nsha256 = \"{}\"\nstrip = 1\n\n[[sdk]]\nname = \"c\"\nurl = \"file:///m/c.dll\"\nsha256 = \"{H}\"\n",
            H.to_uppercase()
        );
        let v = parse(&t).unwrap();
        assert_eq!(v.len(), 2);
        assert_eq!(
            (v[0].name.as_str(), v[0].strip, v[0].sha256.as_str()),
            ("a-b_1", 1, H)
        );
        assert_eq!((v[1].strip, v[1].url.as_str()), (0, "file:///m/c.dll"));
    }

    #[test]
    fn bad_sdk_entries_are_refused_with_the_reason() {
        let one = |extra: &str| {
            format!("[[sdk]]\nname = \"n\"\nurl = \"https://x.test/f\"\nsha256 = \"{H}\"\n{extra}")
        };
        assert!(parse(&one("")).is_ok());
        for (text, why) in [
            (one("strip = 40\n"), "strip"),
            (one("strip = -1\n"), "strip"),
            (format!("{}{}", one(""), one("")), "twice"),
            (one("").replace("name = \"n\"", "name = \"a/b\""), "name"),
            (one("").replace("https://", "ftp://"), "url"),
            (one("").replace(H, "abc"), "64 hex"),
            ("[[sdk]]\nname = \"n\"\n".to_string(), "missing"),
            ("sdk = 3\n".to_string(), "[[sdk]]"),
        ] {
            let e = parse(&text).unwrap_err().to_string();
            assert!(e.contains(why), "{text:?}: {e}");
        }
    }

    #[test]
    fn a_tar_is_fetched_verified_unpacked_and_kept() {
        let d = scratch("tar");
        let bytes = tar_of(&d, &[("lib/a.txt", "alpha"), ("b.txt", "beta")]);
        let s = sdk("v", "https://x.test/v-1.tar", &bytes, 0);
        let calls = Cell::new(0);
        let cache = d.join("cache");
        let dir = ensure_with(&cache, &s, &serving(&bytes, &calls)).unwrap();
        assert_eq!(dir, folder(&cache, &s.sha256));
        assert_eq!(
            std::fs::read_to_string(dir.join("lib/a.txt")).unwrap(),
            "alpha"
        );
        assert_eq!(std::fs::read_to_string(dir.join("b.txt")).unwrap(), "beta");
        assert!(dir.join(".complete").is_file());
        assert_eq!(calls.get(), 1);
        let again = ensure_with(&cache, &s, &serving(&bytes, &calls)).unwrap();
        assert_eq!(
            (again, calls.get()),
            (dir, 1),
            "a second build needs no download"
        );
        let leftovers: Vec<_> = std::fs::read_dir(cache.join("sdk/external"))
            .unwrap()
            .collect();
        assert_eq!(leftovers.len(), 1, "no part folder is left");
    }

    #[test]
    fn strip_drops_leading_components() {
        let d = scratch("strip");
        let bytes = tar_of(&d, &[("top/x/f.txt", "f")]);
        let s = sdk("v", "https://x.test/v.tar", &bytes, 2);
        let dir = ensure_with(&d.join("c"), &s, &serving(&bytes, &Cell::new(0))).unwrap();
        assert_eq!(std::fs::read_to_string(dir.join("f.txt")).unwrap(), "f");
    }

    #[test]
    fn a_download_with_another_hash_is_never_unpacked_or_kept() {
        let d = scratch("badhash");
        let bytes = tar_of(&d, &[("f", "1")]);
        let mut s = sdk("v", "https://x.test/v.tar", &bytes, 0);
        s.sha256 = H.into();
        let cache = d.join("c");
        let e = ensure_with(&cache, &s, &serving(&bytes, &Cell::new(0)))
            .unwrap_err()
            .to_string();
        assert!(
            e.contains("not the pinned") && e.contains(&sha_of(&bytes)),
            "{e}"
        );
        assert!(!folder(&cache, H).exists());
        assert_eq!(
            std::fs::read_dir(cache.join("sdk/external"))
                .unwrap()
                .count(),
            0
        );
    }

    #[test]
    fn a_failed_download_names_the_sdk_and_the_cache_folder() {
        let d = scratch("nofetch");
        let s = Sdk {
            name: "v".into(),
            url: "https://x.test/v.zip".into(),
            sha256: H.into(),
            strip: 0,
        };
        let fail = |_: &str, _: &Path| Err::<(), _>("connection refused".to_string());
        let e = ensure_with(&d.join("c"), &s, &fail)
            .unwrap_err()
            .to_string();
        assert!(
            e.contains("sdk v")
                && e.contains("connection refused")
                && e.contains(&format!("sdk/external/{H}")),
            "{e}"
        );
    }

    #[test]
    fn a_single_file_is_stored_under_its_own_name() {
        let d = scratch("file");
        let bytes = b"MZ not really";
        let s = sdk("dll", "https://x.test/dl/vendor.dll?token=1", bytes, 0);
        let dir = ensure_with(&d.join("c"), &s, &serving(bytes, &Cell::new(0))).unwrap();
        assert_eq!(std::fs::read(dir.join("vendor.dll")).unwrap(), bytes);
    }

    #[test]
    fn an_archive_entry_that_leaves_the_folder_fails_the_unpack() {
        let d = scratch("escape");
        std::fs::create_dir_all(d.join("in/sub")).unwrap();
        put(&d.join("in/evil"), b"x");
        let tar = d.join("evil.tar");
        // Both bsdtar and GNU tar preserve the parent component with -P.
        let st = relift_proc::command("tar")
            .arg("-Pcf")
            .arg(&tar)
            .arg("-C")
            .arg(d.join("in/sub"))
            .arg("../evil")
            .status()
            .unwrap();
        assert!(st.success());
        let bytes = std::fs::read(&tar).unwrap();
        let s = sdk("v", "https://x.test/v.tar", &bytes, 0);
        let cache = d.join("c");
        let e = ensure_with(&cache, &s, &serving(&bytes, &Cell::new(0)))
            .unwrap_err()
            .to_string();
        assert!(e.contains("leaves the folder"), "{e}");
        assert!(!d.join("evil").exists() && !cache.join("sdk/evil").exists());
        assert!(!folder(&cache, &s.sha256).exists());
    }

    #[test]
    fn a_link_that_points_out_of_the_tree_fails_the_unpack() {
        let d = scratch("link");
        std::fs::create_dir_all(d.join("in")).unwrap();
        std::os::unix::fs::symlink("/etc", d.join("in/out")).unwrap();
        let tar = d.join("l.tar");
        let st = relift_proc::command("tar")
            .arg("-cf")
            .arg(&tar)
            .arg("-C")
            .arg(d.join("in"))
            .arg("out")
            .status()
            .unwrap();
        assert!(st.success());
        let bytes = std::fs::read(&tar).unwrap();
        let s = sdk("v", "https://x.test/v.tar", &bytes, 0);
        let e = ensure_with(&d.join("c"), &s, &serving(&bytes, &Cell::new(0)))
            .unwrap_err()
            .to_string();
        assert!(e.contains("points out"), "{e}");
    }

    #[test]
    fn an_incomplete_tree_is_not_used() {
        let d = scratch("incomplete");
        let bytes = tar_of(&d, &[("f", "1")]);
        let s = sdk("v", "https://x.test/v.tar", &bytes, 0);
        let cache = d.join("c");
        std::fs::create_dir_all(folder(&cache, &s.sha256)).unwrap();
        put(&folder(&cache, &s.sha256).join("stale"), b"x");
        let calls = Cell::new(0);
        let dir = ensure_with(&cache, &s, &serving(&bytes, &calls)).unwrap();
        assert_eq!(calls.get(), 1);
        assert!(dir.join("f").is_file() && !dir.join("stale").exists());
    }

    #[test]
    fn a_file_url_is_fetched_by_the_real_downloader() {
        let d = scratch("curl");
        let bytes = tar_of(&d, &[("f", "via curl")]);
        let mirror = d.join("m.tar");
        put(&mirror, &bytes);
        let s = sdk("v", &format!("file://{}", mirror.display()), &bytes, 0);
        let dir = ensure(&d.join("c"), &s).unwrap();
        assert_eq!(std::fs::read_to_string(dir.join("f")).unwrap(), "via curl");
    }

    #[test]
    fn ensure_project_reads_the_file_and_substitute_names_the_folders() {
        let d = scratch("project");
        let bytes = tar_of(&d, &[("f", "1")]);
        let mirror = d.join("m.tar");
        put(&mirror, &bytes);
        let file = d.join("relift.toml");
        put(
            &file,
            format!(
                "[[sdk]]\nname = \"v\"\nurl = \"file://{}\"\nsha256 = \"{}\"\n",
                mirror.display(),
                sha_of(&bytes)
            )
            .as_bytes(),
        );
        let got = ensure_project(&file, &d.join("c")).unwrap();
        assert_eq!(got.len(), 1);
        let text = substitute("a=${sdk:v}/f b=${sdk:v}", &got).unwrap();
        assert_eq!(text, format!("a={0}/f b={0}", got[0].1.display()));
        assert!(substitute("${sdk:nope}", &got).is_err());
        assert!(substitute("${sdk:v", &got).is_err());
        assert_eq!(substitute("plain", &got).unwrap(), "plain");
        assert!(
            ensure_project(&d.join("missing.toml"), &d.join("c"))
                .unwrap()
                .is_empty()
        );
    }
}
