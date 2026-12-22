//! The optional, pinned AppImage packager; distinct from the generated image's runtime stub.

use std::collections::BTreeMap;
use std::ffi::OsStr;
use std::path::{Path, PathBuf};
use std::sync::LazyLock;

use serde::Deserialize;

use crate::appimage_runtime::{download_with_limit, matches, unique};
use crate::import::BoxError;

const LIMIT: u64 = 64 * 1024 * 1024;

#[derive(Deserialize)]
struct Table {
    appimagetool: Tool,
}

#[derive(Deserialize)]
struct Tool {
    version: String,
    hosts: BTreeMap<String, Pin>,
}

#[derive(Deserialize)]
struct Pin {
    url: String,
    sha256: String,
}

static TOOL: LazyLock<Tool> = LazyLock::new(|| {
    serde_json::from_str::<Table>(include_str!("../../scripts/ci/native-tool-pins.json"))
        .expect("valid build tool pins")
        .appimagetool
});

fn host(arch: &str) -> Option<&'static str> {
    match arch {
        "x86_64" => Some("linux-x64"),
        "aarch64" => Some("linux-arm64"),
        _ => None,
    }
}

fn asset(host: &str) -> String {
    format!("appimagetool-{host}.AppImage")
}

fn destination(cache: &Path, version: &str, host: &str) -> PathBuf {
    cache
        .join("sdk/appimagetool")
        .join(version)
        .join(asset(host))
}

fn checked(file: &Path, want: &str) -> bool {
    file.symlink_metadata()
        .is_ok_and(|m| m.is_file() && m.len() <= LIMIT)
        && matches(file, want)
}

#[cfg(unix)]
fn executable(file: &Path) -> bool {
    use std::os::unix::fs::PermissionsExt;
    file.metadata()
        .is_ok_and(|m| m.permissions().mode() & 0o111 != 0)
}

#[cfg(not(unix))]
fn executable(_: &Path) -> bool {
    false
}

fn cached(file: &Path, want: &str) -> bool {
    checked(file, want) && executable(file)
}

pub(crate) fn find(setting: &Path, cache: &Path) -> Option<PathBuf> {
    crate::build::tool(setting, "appimagetool").or_else(|| {
        let host = host(std::env::consts::ARCH)?;
        let pin = TOOL.hosts.get(host)?;
        let file = destination(cache, &TOOL.version, host);
        cached(&file, &pin.sha256).then_some(file)
    })
}

fn allowed(opt_in: Option<&OsStr>, cache_only: bool) -> bool {
    opt_in == Some(OsStr::new("1")) && !cache_only
}

pub(crate) fn download_allowed() -> bool {
    allowed(
        std::env::var_os("RELIFT_APPIMAGETOOL_DOWNLOAD").as_deref(),
        std::env::var_os("RELIFT_APPIMAGE_CACHE_ONLY").is_some(),
    )
}

fn sources(pin: &Pin, host: &str, version: &str, mirror: Option<&str>) -> Vec<String> {
    let mut urls = Vec::new();
    if let Some(base) = mirror.filter(|base| {
        base.strip_prefix("https://").is_some_and(|tail| {
            !tail.split('/').next().unwrap_or_default().is_empty()
                && !tail.contains(char::is_whitespace)
        })
    }) {
        urls.push(format!(
            "{}/toolchain-appimagetool-v{version}/{}",
            base.trim_end_matches('/'),
            asset(host)
        ));
    }
    urls.push(pin.url.clone());
    urls
}

pub(crate) fn fetch(cache: &Path) -> Result<PathBuf, BoxError> {
    let host = host(std::env::consts::ARCH)
        .ok_or("No pinned appimagetool download for this architecture")?;
    let pin = TOOL
        .hosts
        .get(host)
        .ok_or("No appimagetool pin for this host")?;
    let mirror = std::env::var("RELIFT_MIRROR_BASE").ok();
    let mirror = mirror.as_deref().or(option_env!("MIRROR_BASE"));
    let urls = sources(pin, host, &TOOL.version, mirror);
    let dest = destination(cache, &TOOL.version, host);
    fetch_from(&dest, &urls, &pin.sha256)
}

fn fetch_from(dest: &Path, urls: &[String], want: &str) -> Result<PathBuf, BoxError> {
    if cached(dest, want) {
        return Ok(dest.to_path_buf());
    }
    let dir = dest
        .parent()
        .ok_or("The appimagetool cache has no folder")?;
    std::fs::create_dir_all(dir)?;
    let part = dir.join(format!(".part-{}", unique()));
    let mut errors = Vec::new();
    for url in urls {
        let result = download_with_limit(url, &part, LIMIT).and_then(|()| {
            if !checked(&part, want) {
                return Err(format!("does not match the pinned SHA-256 {want}"));
            }
            crate::appimage::set_mode(&part, 0o755).map_err(|e| e.to_string())?;
            std::fs::rename(&part, dest).map_err(|e| e.to_string())
        });
        match result {
            Ok(()) => return Ok(dest.to_path_buf()),
            Err(error) => errors.push(format!("{url}: {error}")),
        }
        let _ = std::fs::remove_file(&part);
    }
    Err(format!(
        "Could not fetch pinned appimagetool:\n{}",
        errors.join("\n")
    )
    .into())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn download_requires_affirmative_consent_and_cache_only_takes_precedence() {
        assert!(!allowed(None, false));
        assert!(!allowed(Some(OsStr::new("0")), false));
        assert!(!allowed(Some(OsStr::new("1")), true));
        assert!(allowed(Some(OsStr::new("1")), false));
    }

    #[test]
    fn mirror_keeps_the_same_pinned_version_and_host_as_upstream() {
        assert_eq!(TOOL.hosts.len(), 2);
        for arch in ["x86_64", "aarch64"] {
            let host = host(arch).unwrap();
            let version = &TOOL.version;
            let pin = &TOOL.hosts[host];
            let urls = sources(
                pin,
                host,
                version,
                Some("https://mirror.example/downloads/"),
            );
            assert_eq!(
                urls[0],
                format!(
                    "https://mirror.example/downloads/toolchain-appimagetool-v{version}/{}",
                    asset(host)
                )
            );
            assert_eq!(
                urls[1],
                format!(
                    "https://github.com/AppImage/appimagetool/releases/download/{version}/appimagetool-{arch}.AppImage"
                )
            );
            assert_eq!(pin.sha256.len(), 64);
        }
        assert!(host("riscv64").is_none());
    }

    #[cfg(target_os = "linux")]
    #[test]
    fn corrupt_cache_and_mirror_are_rejected_then_good_bytes_work_offline() {
        let dir = std::env::temp_dir().join(unique());
        std::fs::create_dir(&dir).unwrap();
        let dest = destination(&dir, "test", "linux-x64");
        let mirror = dir.join("mirror");
        let upstream = dir.join("upstream");
        let data = b"fixture";
        let sha = "f16d05ec6b29248d2c61adb1e9263f78e4f7bace1b955014a2d17872cfe4064d";
        std::fs::create_dir_all(dest.parent().unwrap()).unwrap();
        relift_cache::write_if_changed(&dest, b"corrupt").unwrap();
        relift_cache::write_if_changed(&mirror, b"also corrupt").unwrap();
        relift_cache::write_if_changed(&upstream, data).unwrap();
        let url = |p: &Path| format!("file://{}", p.display());
        assert!(fetch_from(&dest, &[url(&mirror)], sha).is_err());
        assert_eq!(std::fs::read(&dest).unwrap(), b"corrupt");
        assert_eq!(
            fetch_from(&dest, &[url(&mirror), url(&upstream)], sha).unwrap(),
            dest
        );
        assert!(cached(&dest, sha));
        assert_eq!(fetch_from(&dest, &[], sha).unwrap(), dest);
        assert_eq!(std::fs::read(dest).unwrap(), data);
        std::fs::remove_dir_all(dir).unwrap();
    }
}
