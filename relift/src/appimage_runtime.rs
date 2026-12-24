//! The AppImage type 2 runtime, pinned.
//!
//! `appimagetool` downloads its runtime from a moving release when it is not
//! given one, on every build. relift gives it the runtime itself: a release
//! of the type 2 runtime named by tag, with the SHA-256 of the file for each
//! architecture, fetched once into `<cache>/sdk/appimage-runtime/<tag>/<arch>`
//! and checked against the hash every time it is used. A build with the file
//! in the cache needs no network.

use std::path::{Path, PathBuf};

use sha2::{Digest, Sha256};

use crate::import::BoxError;

/// The release of the type 2 runtime that relift ships AppImages with.
pub const TAG: &str = "toolchain-appimage-runtime-v0.0.0";
pub(crate) const LEGACY_TAG: &str = "toolchain-appimage-runtime-20251108-r2";

/// The license of the runtime, shipped inside every AppImage.
pub const LICENSE: &str = include_str!("../licenses/type2-runtime-LICENSE");

/// The runtime's project page.
pub const HOME: &str = "https://github.com/AppImage/type2-runtime";

const SHA256: &str = include_str!("../../scripts/toolchain/appimage-runtime/SHA256SUMS");
const RELEASES: &str = "https://github.com/USA-RedDragon/relift/releases/download";

/// The expected SHA-256 of the runtime for `arch`, in hex.
#[must_use]
pub fn expected(arch: &str) -> Option<&'static str> {
    let name = match arch {
        "x86_64" => "runtime-x86_64",
        "aarch64" => "runtime-aarch64",
        _ => return None,
    };
    pin(SHA256, name)
}

fn pin<'a>(sums: &'a str, name: &str) -> Option<&'a str> {
    let mut found = None;
    let mut seen = [false; 2];
    for line in sums.lines() {
        let (digest, asset) = line.split_once("  ")?;
        let index = match asset {
            "runtime-x86_64" => 0,
            "runtime-aarch64" => 1,
            _ => return None,
        };
        if seen[index]
            || digest.len() != 64
            || !digest
                .bytes()
                .all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b))
        {
            return None;
        }
        seen[index] = true;
        if asset == name {
            found = Some(digest);
        }
    }
    if seen == [true, true] { found } else { None }
}

/// Where the runtime for `arch` sits in the cache.
#[must_use]
pub fn path(cache_root: &Path, arch: &str) -> PathBuf {
    path_for(cache_root, TAG, arch)
}

fn path_for(cache_root: &Path, tag: &str, arch: &str) -> PathBuf {
    cache_root
        .join("sdk")
        .join("appimage-runtime")
        .join(tag)
        .join(arch)
}

/// The URL of the runtime for `arch`.
#[must_use]
pub fn url(arch: &str) -> String {
    format!("{RELEASES}/{TAG}/runtime-{arch}")
}

fn hex(bytes: &[u8]) -> String {
    use std::fmt::Write as _;
    bytes.iter().fold(String::new(), |mut s, b| {
        let _ = write!(s, "{b:02x}");
        s
    })
}

/// Whether `file` is a regular file with the SHA-256 `want`.
#[must_use]
pub fn matches(file: &Path, want: &str) -> bool {
    std::fs::read(file).is_ok_and(|b| hex(&Sha256::digest(&b)) == want)
}

/// A name no other build, in this process or another, makes.
pub(crate) fn unique() -> String {
    use std::sync::atomic::{AtomicU64, Ordering};
    static N: AtomicU64 = AtomicU64::new(0);
    let t = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map_or(0, |d| d.as_nanos());
    format!(
        "{}-{t:x}-{}",
        std::process::id(),
        N.fetch_add(1, Ordering::Relaxed)
    )
}

fn file_download_path(url: &str) -> Result<PathBuf, String> {
    let path = url
        .strip_prefix("localhost/")
        .map_or(url.to_owned(), |rest| format!("/{rest}"));
    let raw = path.as_bytes();
    let mut decoded = Vec::with_capacity(raw.len());
    let mut at = 0;
    while at < raw.len() {
        if raw[at] == b'%' {
            let value = raw
                .get(at + 1..at + 3)
                .and_then(|pair| std::str::from_utf8(pair).ok())
                .and_then(|pair| u8::from_str_radix(pair, 16).ok())
                .filter(|value| *value != 0)
                .ok_or("Invalid file URL escape")?;
            decoded.push(value);
            at += 3;
        } else {
            decoded.push(raw[at]);
            at += 1;
        }
    }
    local_path(decoded)
}

#[cfg(unix)]
fn local_path(bytes: Vec<u8>) -> Result<PathBuf, String> {
    use std::os::unix::ffi::OsStringExt;
    absolute_file(PathBuf::from(std::ffi::OsString::from_vec(bytes)))
}

#[cfg(windows)]
fn local_path(bytes: Vec<u8>) -> Result<PathBuf, String> {
    let path = std::str::from_utf8(&bytes).map_err(|e| e.to_string())?;
    let path = if matches!(bytes.as_slice(), [b'/', _, b':', ..]) {
        &path[1..]
    } else {
        path
    };
    if path.starts_with("//") || path.starts_with("\\\\") {
        return Err("Expected a local absolute file URL".into());
    }
    absolute_file(PathBuf::from(path))
}

#[cfg(not(any(unix, windows)))]
fn local_path(bytes: Vec<u8>) -> Result<PathBuf, String> {
    absolute_file(PathBuf::from(
        String::from_utf8(bytes).map_err(|e| e.to_string())?,
    ))
}

fn absolute_file(path: PathBuf) -> Result<PathBuf, String> {
    if !path.is_absolute() || path.as_os_str().as_encoded_bytes().contains(&0) {
        return Err("Expected a local absolute file URL".into());
    }
    Ok(path)
}

pub(crate) fn download(url: &str, to: &Path) -> Result<(), String> {
    download_with_limit(url, to, u64::MAX)
}

pub(crate) fn download_with_limit(url: &str, to: &Path, limit: u64) -> Result<(), String> {
    if let Some(path) = url.strip_prefix("file://") {
        return save_download(
            std::fs::File::open(file_download_path(path)?).map_err(|e| e.to_string())?,
            to,
            limit,
        )
        .map_err(|e| e.to_string());
    }
    http_download(url, to, limit)
}

fn save_download(reader: impl std::io::Read, to: &Path, limit: u64) -> std::io::Result<()> {
    let mut out = relift_cache::StreamWriter::new(to)?;
    let mut reader = reader.take(limit.saturating_add(1));
    relift_cache::copy_stream(&mut reader, &mut out)?;
    if reader.limit() == 0 {
        return Err(std::io::Error::other("Download exceeds its size limit"));
    }
    out.finish().map(|_| ())
}

#[cfg(target_arch = "wasm32")]
fn http_download(_: &str, _: &Path, _: u64) -> Result<(), String> {
    Err(
        "Network downloads are unavailable in the WASI CLI; use a local file URL or the cache."
            .into(),
    )
}

#[cfg(not(target_arch = "wasm32"))]
fn http_download(url: &str, to: &Path, limit: u64) -> Result<(), String> {
    use relift_http::{Error, Options, Route, agent};
    use std::time::Duration;
    let agent = agent(
        url,
        "relift",
        Options {
            route: Route::Environment,
            redirects: 50,
            deadline: Some(Duration::from_secs(300)),
        },
    )
    .map_err(|e| e.to_string())?;
    for attempt in 0.. {
        let (error, retry) = match agent.get(url).call() {
            Ok(response) if response.status().is_success() => {
                match save_download(response.into_body().into_reader(), to, limit) {
                    Ok(()) => return Ok(()),
                    Err(e) => {
                        let retry = matches!(
                            e.kind(),
                            std::io::ErrorKind::TimedOut | std::io::ErrorKind::UnexpectedEof
                        );
                        (e.to_string(), retry)
                    }
                }
            }
            Ok(response) => {
                let code = response.status().as_u16();
                (
                    format!("HTTP {code}"),
                    matches!(code, 408 | 429 | 500 | 502 | 503 | 504 | 522 | 524),
                )
            }
            Err(e) => {
                let retry = matches!(e, Error::Timeout(_));
                (e.to_string(), retry)
            }
        };
        if !retry || attempt == 3 {
            return Err(error);
        }
        std::thread::sleep(Duration::from_secs(1 << attempt));
    }
    unreachable!()
}

/// Read-only preflight uses exactly the same pins and fallback order as packaging.
pub(crate) fn cached(cache_root: &Path, arch: &str) -> Option<PathBuf> {
    let want = expected(arch)?;
    [TAG, LEGACY_TAG]
        .into_iter()
        .map(|tag| path_for(cache_root, tag, arch))
        .find(|file| matches(file, want))
}

/// The pinned runtime for `arch`: the cached file when it is there and
/// matches its hash, else fetched, verified and moved into place in one
/// rename, so that builds running at once never see a part.
///
/// # Errors
///
/// The architecture has no pinned runtime, or the file is not in the cache
/// and cannot be fetched or does not match its hash.
pub fn ensure(cache_root: &Path, arch: &str) -> Result<PathBuf, BoxError> {
    let want = expected(arch).ok_or_else(|| {
        format!(
            "no AppImage runtime is pinned for {arch}; package.appimage=never skips the AppImage"
        )
    })?;
    let mirror = std::env::var("RELIFT_MIRROR_BASE").ok();
    resolve(
        cache_root,
        arch,
        want,
        &Origin {
            local: std::env::var_os("RELIFT_APPIMAGE_RUNTIME").map(PathBuf::from),
            cache_only: std::env::var_os("RELIFT_APPIMAGE_CACHE_ONLY").is_some(),
            mirror: mirror.as_deref().or(option_env!("MIRROR_BASE")),
        },
    )
}

/// Where `ensure` may get a runtime that is not in the cache.
struct Origin<'a> {
    local: Option<PathBuf>,
    cache_only: bool,
    mirror: Option<&'a str>,
}

fn resolve(
    cache_root: &Path,
    arch: &str,
    want: &str,
    origin: &Origin<'_>,
) -> Result<PathBuf, BoxError> {
    if let Some(local) = &origin.local {
        return ensure_local(cache_root, arch, local, want);
    }
    if let Some(runtime) = cached(cache_root, arch) {
        return Ok(runtime);
    }
    acquire(&path(cache_root, arch), arch, want, origin)
}

/// The runtime of an explicit local source (`RELIFT_APPIMAGE_RUNTIME`): the
/// file itself, or a folder holding `runtime-<arch>`. It must have the
/// pinned hash, exactly as a download must, and is copied into the cache the
/// way a download is, so later builds find it there.
fn ensure_local(
    cache_root: &Path,
    arch: &str,
    local: &Path,
    want: &str,
) -> Result<PathBuf, BoxError> {
    let file = if local.is_dir() {
        local.join(format!("runtime-{arch}"))
    } else {
        local.to_path_buf()
    };
    if !matches(&file, want) {
        return Err(format!(
            "RELIFT_APPIMAGE_RUNTIME: {} is not the pinned AppImage runtime for {arch} (SHA-256 {want})",
            file.display()
        )
        .into());
    }
    let dest = path(cache_root, arch);
    if matches(&dest, want) {
        return Ok(dest);
    }
    let dir = dest.parent().ok_or("the runtime has no folder")?;
    std::fs::create_dir_all(dir).map_err(|e| format!("{}: {e}", dir.display()))?;
    let part = dir.join(format!(".part-{}", unique()));
    let placed = download(&format!("file://{}", file.display()), &part).and_then(|()| {
        if matches(&part, want) {
            std::fs::rename(&part, &dest).map_err(|e| e.to_string())
        } else {
            Err(format!("{} changed while it was copied", file.display()))
        }
    });
    if let Err(error) = placed {
        let _ = std::fs::remove_file(&part);
        return Err(format!("RELIFT_APPIMAGE_RUNTIME: {error}").into());
    }
    Ok(dest)
}

fn acquire(dest: &Path, arch: &str, want: &str, origin: &Origin<'_>) -> Result<PathBuf, BoxError> {
    if origin.cache_only {
        return Err(format!(
            "AppImage runtime not cached. Download {} to {} (SHA-256 {want}), point RELIFT_APPIMAGE_RUNTIME at a copy, or select Executable only.",
            url(arch), dest.display()
        ).into());
    }
    fetch_once(dest, &sources(arch, origin.mirror), want)
}

fn sources(arch: &str, mirror: Option<&str>) -> Vec<String> {
    let mut urls = Vec::new();
    let mirror = mirror.filter(|base| {
        base.strip_prefix("https://").is_some_and(|tail| {
            !tail.split('/').next().unwrap_or_default().is_empty()
                && !tail.contains(char::is_whitespace)
        })
    });
    for tag in [TAG, LEGACY_TAG] {
        urls.push(format!("{RELEASES}/{tag}/runtime-{arch}"));
        if let Some(base) = mirror {
            urls.push(format!(
                "{}/{tag}/runtime-{arch}",
                base.trim_end_matches('/')
            ));
        }
    }
    urls
}

fn fetch_once(dest: &Path, urls: &[String], want: &str) -> Result<PathBuf, BoxError> {
    if matches(dest, want) {
        return Ok(dest.to_path_buf());
    }
    let dir = dest.parent().ok_or("the runtime has no folder")?;
    std::fs::create_dir_all(dir).map_err(|e| format!("{}: {e}", dir.display()))?;
    let part = dir.join(format!(".part-{}", unique()));
    let mut errors = Vec::new();
    for url in urls {
        let checked = download(url, &part).and_then(|()| {
            if matches(&part, want) {
                std::fs::rename(&part, dest).map_err(|e| e.to_string())
            } else {
                Err(format!("the file does not have the pinned SHA-256 {want}"))
            }
        });
        match checked {
            Ok(()) => return Ok(dest.to_path_buf()),
            Err(error) => errors.push(format!("{url}: {error}")),
        }
        let _ = std::fs::remove_file(&part);
    }
    Err(format!(
        "the AppImage runtime {TAG} is not in the cache and could not be fetched:\n{}\n\
         Download it on a machine with network access and put it at {} (SHA-256 {want}), point RELIFT_APPIMAGE_RUNTIME at a copy of it, or set package.appimage=never",
        errors.join("\n"),
        dest.display()
    ).into())
}

#[cfg(test)]
mod tests {
    use super::*;

    fn scratch(name: &str) -> PathBuf {
        let d = Path::new(env!("CARGO_MANIFEST_DIR"))
            .join("../target/tmp")
            .join(format!("appimage-runtime-{name}"));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(&d).unwrap();
        d
    }

    #[test]
    fn loopback_download_works_without_curl() {
        use std::io::{BufRead, BufReader, Write};
        use std::net::TcpListener;

        if let Ok(url) = std::env::var("RELIFT_TEST_RUNTIME_DOWNLOAD_URL") {
            let dest = scratch("no-curl").join("runtime");
            download(&url, &dest).unwrap();
            assert_eq!(std::fs::read(dest).unwrap(), b"abc");
            return;
        }
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let url = format!("http://{}/runtime", listener.local_addr().unwrap());
        let server = std::thread::spawn(move || {
            let mut socket = listener.accept().unwrap().0;
            let lines: Vec<_> = BufReader::new(&socket)
                .lines()
                .map(Result::unwrap)
                .take_while(|s| !s.is_empty())
                .collect();
            assert_eq!(lines[0], "GET /runtime HTTP/1.1");
            socket
                .write_all(b"HTTP/1.1 200 OK\r\nContent-Length: 3\r\nConnection: close\r\n\r\nabc")
                .unwrap();
        });
        let output = relift_proc::command(std::env::current_exe().unwrap())
            .args([
                "--exact",
                "appimage_runtime::tests::loopback_download_works_without_curl",
                "--nocapture",
            ])
            .env("PATH", "")
            .env("RELIFT_TEST_RUNTIME_DOWNLOAD_URL", url)
            .env("NO_PROXY", "127.0.0.1")
            .env("no_proxy", "127.0.0.1")
            .output()
            .unwrap();
        assert!(
            output.status.success(),
            "{}",
            String::from_utf8_lossy(&output.stderr)
        );
        server.join().unwrap();
    }

    #[test]
    fn every_pinned_hash_is_a_sha256() {
        assert!(expected("x86_64").is_some() && expected("aarch64").is_some());
        assert!(expected("riscv64").is_none());
        let one = format!("{ABC}  runtime-x86_64\n");
        assert!(pin(&one, "runtime-x86_64").is_none());
        assert!(pin(&format!("{one}{one}{SHA256}"), "runtime-x86_64").is_none());
    }

    #[test]
    fn the_runtime_lives_under_the_sdk_by_tag_and_arch() {
        let p = path(Path::new("/c"), "x86_64");
        assert_eq!(
            p,
            Path::new("/c/sdk/appimage-runtime")
                .join(TAG)
                .join("x86_64")
        );
        assert!(url("aarch64").ends_with(&format!("/{TAG}/runtime-aarch64")));
        assert_eq!(TAG, "toolchain-appimage-runtime-v0.0.0");
        assert_eq!(
            sources("x86_64", Some("https://mirror.example/")),
            [
                url("x86_64"),
                format!("https://mirror.example/{TAG}/runtime-x86_64"),
                format!("{RELEASES}/toolchain-appimage-runtime-20251108-r2/runtime-x86_64"),
                "https://mirror.example/toolchain-appimage-runtime-20251108-r2/runtime-x86_64"
                    .into(),
            ]
        );
        assert_eq!(
            sources("x86_64", Some("file:///tmp")),
            [
                url("x86_64"),
                format!("{RELEASES}/toolchain-appimage-runtime-20251108-r2/runtime-x86_64")
            ]
        );
    }

    #[test]
    fn a_file_matches_only_its_own_hash() {
        let d = scratch("matches");
        let f = d.join("f");
        relift_cache::write_if_changed(&f, b"abc").unwrap();
        assert!(matches(&f, ABC));
        assert!(!matches(&f, &"0".repeat(64)));
        assert!(!matches(&d.join("missing"), ABC));
    }

    const ABC: &str = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";

    #[test]
    fn a_cached_runtime_needs_no_network() {
        let d = scratch("cached");
        let dest = d.join("a/b/rt");
        std::fs::create_dir_all(dest.parent().unwrap()).unwrap();
        relift_cache::write_if_changed(&dest, b"abc").unwrap();
        let got = fetch_once(&dest, &["http://127.0.0.1:9/unreachable".into()], ABC).unwrap();
        assert_eq!(got, dest);
    }

    #[test]
    fn a_fetched_runtime_is_checked_then_placed_whole() {
        let d = scratch("fetch");
        let src = d.join("src");
        relift_cache::write_if_changed(&src, b"abc").unwrap();
        let url = format!("file://{}", src.display());
        let bad = d.join("bad");
        relift_cache::write_if_changed(&bad, b"bad").unwrap();
        let mirror = format!("file://{}", bad.display());
        let dest = d.join("sdk/rt");
        assert!(fetch_once(&dest, std::slice::from_ref(&mirror), ABC).is_err());
        assert!(!dest.exists());
        assert_eq!(
            std::fs::read_dir(dest.parent().unwrap()).unwrap().count(),
            0
        );
        fetch_once(&dest, &[mirror, url], ABC).unwrap();
        assert_eq!(std::fs::read(&dest).unwrap(), b"abc");
        assert_eq!(
            std::fs::read_dir(dest.parent().unwrap()).unwrap().count(),
            1
        );
    }

    #[test]
    fn no_network_and_no_cache_says_where_to_put_the_file() {
        let d = scratch("offline");
        let dest = d.join("sdk/rt");
        let e = fetch_once(&dest, &["http://127.0.0.1:9/x".into()], ABC)
            .unwrap_err()
            .to_string();
        assert!(e.contains("not in the cache") && e.contains("package.appimage=never"));
        assert!(e.contains(&dest.display().to_string()) && e.contains(ABC));
    }

    fn origin(local: Option<PathBuf>) -> Origin<'static> {
        Origin {
            local,
            cache_only: false,
            mirror: Some("https://127.0.0.1:9"),
        }
    }

    fn pinned_runtime(dir: &Path) -> PathBuf {
        let file = dir.join("runtime-x86_64");
        relift_cache::write_if_changed(&file, b"abc").unwrap();
        file
    }

    #[test]
    fn a_local_runtime_with_the_wrong_hash_is_rejected() {
        let d = scratch("local-bad");
        let bad = d.join("runtime-x86_64");
        relift_cache::write_if_changed(&bad, b"not the runtime").unwrap();
        let cache = d.join("cache");
        let e = ensure_local(&cache, "x86_64", &bad, ABC)
            .unwrap_err()
            .to_string();
        assert!(
            e.contains("RELIFT_APPIMAGE_RUNTIME") && e.contains(ABC),
            "{e}"
        );
        assert!(!path(&cache, "x86_64").exists());
        let e = resolve(&cache, "x86_64", ABC, &origin(Some(bad)))
            .unwrap_err()
            .to_string();
        assert!(e.contains("RELIFT_APPIMAGE_RUNTIME"), "{e}");
        assert!(!path(&cache, "x86_64").exists());
    }

    #[test]
    fn a_local_runtime_with_the_right_hash_is_cached_without_network() {
        let d = scratch("local-good");
        let file = pinned_runtime(&d);
        let cache = d.join("cache");
        let got = ensure_local(&cache, "x86_64", &file, ABC).unwrap();
        assert_eq!(got, path(&cache, "x86_64"));
        assert_eq!(std::fs::read(&got).unwrap(), b"abc");
        let folder = got.parent().unwrap();
        assert_eq!(std::fs::read_dir(folder).unwrap().count(), 1);
        let again = ensure_local(&cache, "x86_64", &d, ABC).unwrap();
        assert_eq!(again, got);
    }

    #[test]
    fn a_local_folder_supplies_the_runtime_of_each_architecture() {
        let d = scratch("local-dir");
        pinned_runtime(&d);
        let cache = d.join("cache");
        let got = ensure_local(&cache, "x86_64", &d, ABC).unwrap();
        assert_eq!(std::fs::read(got).unwrap(), b"abc");
        let e = ensure_local(&cache, "aarch64", &d, ABC)
            .unwrap_err()
            .to_string();
        assert!(e.contains("runtime-aarch64"), "{e}");
    }

    #[test]
    fn a_local_runtime_is_used_while_every_download_would_fail() {
        let d = scratch("local-resolve");
        let file = pinned_runtime(&d);
        let cache = d.join("cache");
        let got = resolve(&cache, "x86_64", ABC, &origin(Some(file))).unwrap();
        assert_eq!(got, path(&cache, "x86_64"));
        assert_eq!(std::fs::read(&got).unwrap(), b"abc");
        let e = resolve(&cache, "x86_64", ABC, &origin(None)).map(|p| p == got);
        assert!(e.unwrap(), "the cached copy serves later builds");
    }

    #[test]
    fn a_local_runtime_needs_no_mirror_and_works_under_cache_only() {
        let d = scratch("local-offline");
        let file = pinned_runtime(&d);
        let cache = d.join("cache");
        let dest = path(&cache, "x86_64");
        let origin = Origin {
            local: Some(file),
            cache_only: true,
            mirror: Some("https://127.0.0.1:9"),
        };
        let none = acquire(&dest, "x86_64", ABC, &origin)
            .unwrap_err()
            .to_string();
        assert!(none.contains("RELIFT_APPIMAGE_RUNTIME"), "{none}");
        assert!(!dest.exists());
        let local = origin.local.as_deref().unwrap();
        assert_eq!(ensure_local(&cache, "x86_64", local, ABC).unwrap(), dest);
        assert_eq!(std::fs::read(&dest).unwrap(), b"abc");
    }

    #[test]
    fn an_architecture_without_a_runtime_is_said_plainly() {
        let e = ensure(&scratch("noarch"), "riscv64")
            .unwrap_err()
            .to_string();
        assert!(e.contains("riscv64") && e.contains("package.appimage=never"));
    }
}
