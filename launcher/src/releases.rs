//! Public GitHub Releases metadata. Only a loopback server or a file can replace it in tests.
use crate::components::{version_key, Catalog, Component, Kind};
use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;
use std::collections::BTreeSet;
use std::path::Path;

pub(crate) const API: &str = "https://api.github.com/repos/USA-RedDragon/relift/releases";

#[test]
#[ignore = "live public GitHub Releases metadata; never enqueue packages"]
fn public_release_rows() {
    let host = crate::own_host();
    println!("GitHub Releases · {API} · {host} · stable");
    let list: Vec<Release> = serde_json::from_str(&read(API).unwrap()).unwrap();
    println!("Public releases: {}", list.len());
    for release in &list {
        println!("{} · {} assets", release.tag_name, release.assets.len());
    }
    match launcher(API, &host, crate::upgrade::CURRENT).unwrap() {
        Some(row) => println!("Launcher: {} · {} bytes", row.version, row.size),
        None => println!("Launcher: no newer package for {host}"),
    }
    let rows = fetch(API, false, None).unwrap().components;
    println!("CLI and runtime rows: {}", rows.len());
    for item in rows {
        println!("{} · {} · {} bytes", item.title(), item.version, item.size);
    }
}

#[test]
fn launcher_offer_needs_a_stable_newer_host_asset_and_one_hash() {
    let dir = tempfile::tempdir().unwrap();
    let source = dir.path().join("releases.json");
    let asset = "relift-launcher-linux-x64.AppImage";
    let releases=["launcher-v1.1.0","launcher-v1.9.0-rc.1","launcher-v1.0.0","v9.0.0","cli-v10.0.0","runtime-v11.0.0"].map(|tag|serde_json::json!({"tag_name":tag,"draft":false,"prerelease":false,"body":"Changes","assets":[{"name":asset,"size":900,"browser_download_url":asset},{"name":"SHA256SUMS","size":90,"browser_download_url":"SHA256SUMS"}]}));
    crate::fixture_file(&source, serde_json::to_vec(&releases).unwrap()).unwrap();
    let check = |current: &str| launcher(source.to_str().unwrap(), "linux-x64", current);
    assert!(check("1.0.0").is_err());
    let hash = "f".repeat(64);
    crate::fixture_file(dir.path().join("SHA256SUMS"), format!("{hash}  {asset}\n")).unwrap();
    let offer = check("1.0.0").unwrap().unwrap();
    assert_eq!(offer.version, "1.1.0");
    assert_eq!(offer.hash, hash);
    assert_eq!(offer.note, "Changes");
    assert!(check("1.1.0").unwrap().is_none());
    assert!(launcher(source.to_str().unwrap(), "windows-x64", "0.1.0")
        .unwrap()
        .is_none());
    assert!(!dir.path().join(asset).exists());
}

#[test]
fn launcher_tags_cannot_supply_cli_or_runtimes() {
    let dir = tempfile::tempdir().unwrap();
    let src = dir.path().join("releases.json");
    let json = serde_json::json!([{"tag_name":"launcher-v1.0.0","draft":false,"prerelease":false,"assets":[{"name":"relift-linux-x64","size":8,"browser_download_url":"relift-linux-x64"},{"name":"SHA256SUMS","size":8,"browser_download_url":"SHA256SUMS"}]}]);
    crate::fixture_file(&src, json.to_string()).unwrap();
    assert!(fixture(src.to_str().unwrap(), false, None)
        .unwrap()
        .components
        .is_empty());
}

#[derive(Deserialize)]
struct Release {
    body: Option<String>,
    tag_name: String,
    draft: bool,
    prerelease: bool,
    assets: Vec<Asset>,
}

#[derive(Deserialize)]
struct Asset {
    digest: Option<String>,
    name: String,
    size: u64,
    browser_download_url: String,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub(crate) struct Offer {
    pub version: String,
    pub note: String,
    pub size: u64,
    pub hash: String,
    pub url: String,
}

pub(crate) fn launcher_name(host: &str) -> Result<String, String> {
    let ext = match host.split('-').next() {
        Some("linux") => "AppImage",
        Some("windows") => "exe",
        Some("macos") => "app.zip",
        Some("android") => "apk",
        _ => return Err("This installation is managed by the system.".into()),
    };
    Ok(format!("relift-launcher-{host}.{ext}"))
}

/// Use the releases API, never arbitrary remote catalogs. Do not fetch the
/// executable here: the caller must present the offer and wait for consent.
pub(crate) fn launcher(source: &str, host: &str, current: &str) -> Result<Option<Offer>, String> {
    let source = source.strip_prefix("file://").unwrap_or(source);
    if source != API && source.contains("://") && !loopback(source) {
        return Err("Use a local Releases fixture.".into());
    }
    let name = launcher_name(host)?;
    let installed =
        semver::Version::parse(current.trim_start_matches('v')).map_err(|e| e.to_string())?;
    let list: Vec<Release> = serde_json::from_str(&read(source)?).map_err(|e| e.to_string())?;
    let Some((version, release)) = list
        .into_iter()
        .filter_map(|r| {
            let v = semver::Version::parse(r.tag_name.strip_prefix("launcher-v")?).ok()?;
            (!r.draft
                && !r.prerelease
                && v.pre.is_empty()
                && v.build.is_empty()
                && v.cmp_precedence(&installed).is_gt()
                && r.assets.iter().any(|a| a.name == name && a.size > 0))
            .then_some((v, r))
        })
        .max_by(|a, b| a.0.cmp_precedence(&b.0))
    else {
        return Ok(None);
    };
    let unique = |n: &str| {
        let mut found = release.assets.iter().filter(|a| a.name == n);
        found
            .next()
            .filter(|_| found.next().is_none())
            .ok_or_else(|| format!("Missing or duplicate {n}."))
    };
    let asset = unique(&name)?;
    let url = address(source, asset)?;
    let checked = |address: &str| {
        source != API
            || address.starts_with(&format!(
                "https://github.com/USA-RedDragon/relift/releases/download/{}/",
                release.tag_name
            ))
    };
    if !checked(&url) {
        return Err("Launcher does not belong to this release.".into());
    }
    let hash = if let Some(digest) = &asset.digest {
        digest
            .strip_prefix("sha256:")
            .filter(|h| h.len() == 64 && h.bytes().all(|b| b.is_ascii_hexdigit()))
            .ok_or("Invalid launcher checksum.")?
            .to_ascii_lowercase()
    } else {
        let sums = address(source, unique("SHA256SUMS")?)?;
        if !checked(&sums) {
            return Err("Checksum does not belong to this release.".into());
        }
        checksum(&read(&sums)?, &name)?
    };
    Ok(Some(Offer {
        version: version.to_string(),
        note: release
            .body
            .unwrap_or_default()
            .trim()
            .chars()
            .take(480)
            .collect(),
        size: asset.size,
        hash,
        url,
    }))
}

pub(crate) fn host_label(host: &str) -> Option<&'static str> {
    Some(match host {
        "linux-x64" => "Linux · x86-64",
        "linux-arm64" => "Linux · ARM64",
        "macos-x64" => "macOS · x86-64",
        "macos-arm64" => "macOS · ARM64",
        "windows-x64" => "Windows · x86-64",
        "windows-arm64" => "Windows · ARM64",
        "android-arm64" => "Android · ARM64",
        "android-x64" => "Android · x86-64",
        "ios-arm64" => "iOS · ARM64",
        "ios-sim-arm64" => "iOS Simulator · ARM64",
        _ => return None,
    })
}

fn identify(name: &str) -> Option<(Kind, Option<&str>, &str)> {
    if let Some(binary) = name.strip_prefix("relift-") {
        let host = binary.strip_suffix(".exe").unwrap_or(binary);
        if host.starts_with("windows-") != binary.ends_with(".exe") {
            return None;
        }
        return Some((Kind::Cli, None, host));
    }
    let (guest, host) = name
        .strip_prefix("runtime-")?
        .strip_suffix(".tar.zst")?
        .split_once('-')?;
    crate::SOURCE_GUESTS
        .contains(&guest)
        .then_some((Kind::Runtime, Some(guest), host))
}

pub(crate) fn guest_label(guest: &str) -> String {
    match guest {
        "gb" => "Game Boy",
        "switch" => "Nintendo Switch",
        "gba" => "Game Boy Advance",
        "nds" => "Nintendo DS",
        "n64" => "Nintendo 64",
        "gc" => "GameCube",
        "sms" => "Master System",
        "linux" => "Linux",
        "macos" => "macOS",
        "windows" => "Windows",
        other => other,
    }
    .into()
}

fn loopback(url: &str) -> bool {
    url.strip_prefix("http://127.0.0.1:")
        .and_then(|s| s.split_once('/'))
        .is_some_and(|(port, _)| port.parse::<u16>().is_ok())
}

fn address(source: &str, asset: &Asset) -> Result<String, String> {
    let url = &asset.browser_download_url;
    if source == API {
        if url.starts_with("https://github.com/USA-RedDragon/relift/releases/download/")
            && url.rsplit('/').next() == Some(asset.name.as_str())
        {
            return Ok(url.clone());
        }
    } else if loopback(source) {
        if loopback(url) && url.split('/').nth(2) == source.split('/').nth(2) {
            return Ok(url.clone());
        }
    } else if !url.contains("://")
        && Path::new(url)
            .components()
            .all(|p| matches!(p, std::path::Component::Normal(_)))
        && Path::new(url).file_name() == Some(asset.name.as_ref())
    {
        return Ok(Path::new(source).with_file_name(url).display().to_string());
    }
    Err(format!("Invalid release address for {}.", asset.name))
}

#[cfg(not(target_os = "android"))]
fn curl(url: &str) -> std::process::Command {
    let mut cmd = relift_proc::command("curl");
    cmd.args([
        "-q",
        "--silent",
        "--globoff",
        "--user-agent",
        "relift-launcher",
        "--max-time",
        "25",
        "--max-filesize",
        "16777216",
    ]);
    if loopback(url) {
        cmd.args(["--noproxy", "*", "--max-redirs", "0"]);
    } else {
        cmd.args(["--proto", "=https"]);
    }
    cmd.arg(url);
    cmd
}

fn read(url: &str) -> Result<String, String> {
    if !url.starts_with("https://") && !loopback(url) {
        return std::fs::read_to_string(url).map_err(|e| format!("Could not read {url}: {e}"));
    }
    #[cfg(target_os = "android")]
    {
        use std::io::Read;
        let mut text = String::new();
        crate::android::open(url, 0)?
            .take(16_777_217)
            .read_to_string(&mut text)
            .map_err(|e| e.to_string())?;
        if text.len() > 16_777_216 {
            return Err("Release information is too large.".into());
        }
        Ok(text)
    }
    #[cfg(not(target_os = "android"))]
    {
        let mut cmd = curl(url);
        cmd.arg("--location");
        let out = cmd
            .arg("--fail")
            .output()
            .map_err(|e| format!("Could not start curl: {e}"))?;
        if !out.status.success() {
            return Err(
                "Could not download release information. Check your connection and try again."
                    .into(),
            );
        }
        String::from_utf8(out.stdout).map_err(|_| "Invalid release information.".into())
    }
}

fn checksum(text: &str, name: &str) -> Result<String, String> {
    let mut matches = text
        .lines()
        .filter_map(|l| l.split_once("  "))
        .filter(|(_, n)| *n == name);
    if let Some((hash, _)) = matches.next() {
        if matches.next().is_none()
            && hash.len() == 64
            && hash.bytes().all(|b| b.is_ascii_hexdigit())
        {
            return Ok(hash.to_ascii_lowercase());
        }
    }
    Err(format!(
        "SHA256SUMS has no unique valid checksum for {name}."
    ))
}

#[derive(Default, Serialize, Deserialize)]
struct Cache {
    source: String,
    etag: Option<String>,
    body: String,
    sums: BTreeMap<String, String>,
    retry_at: u64,
}

fn now() -> u64 {
    std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .unwrap_or_default()
        .as_secs()
}

fn limited(until: u64) -> String {
    format!(
        "GitHub's request limit was reached. Try again in {} minutes.",
        until.saturating_sub(now()).div_ceil(60).max(1)
    )
}

impl Cache {
    fn refresh(&mut self) -> Result<(), String> {
        if self.retry_at > now() {
            return Err(limited(self.retry_at));
        }
        #[cfg(target_os = "android")]
        {
            self.body = read(&self.source)?;
            self.sums.clear();
            Ok(())
        }
        #[cfg(not(target_os = "android"))]
        {
            let mut cmd = curl(&self.source);
            cmd.args([
                "--include",
                "--suppress-connect-headers",
                "--header",
                "Accept: application/vnd.github+json",
            ]);
            if let Some(tag) = &self.etag {
                if !tag.contains(['\r', '\n']) {
                    cmd.args(["--header", &format!("If-None-Match: {tag}")]);
                }
            }
            let out = cmd
                .output()
                .map_err(|e| format!("Could not start curl: {e}"))?;
            if !out.status.success() {
                return Err(
                    "Could not check GitHub Releases. Check your connection and try again.".into(),
                );
            }
            let response =
                String::from_utf8(out.stdout).map_err(|_| "Invalid response from GitHub.")?;
            let (headers, body) = response
                .split_once("\r\n\r\n")
                .ok_or("Missing response headers.")?;
            let header = |name: &str| {
                headers
                    .lines()
                    .filter_map(|l| l.split_once(':'))
                    .find(|(key, _)| key.eq_ignore_ascii_case(name))
                    .map(|(_, v)| v.trim())
            };
            let status = headers.split_whitespace().nth(1).unwrap_or("");
            let exhausted = header("x-ratelimit-remaining") == Some("0");
            if exhausted || matches!(status, "403" | "429") {
                let delay = header("retry-after")
                    .and_then(|s| s.parse().ok())
                    .unwrap_or(60);
                self.retry_at = now().saturating_add(delay).max(if exhausted {
                    header("x-ratelimit-reset")
                        .and_then(|s| s.parse().ok())
                        .unwrap_or(0)
                } else {
                    0
                });
            }
            match status {
                "403" | "429" => Err(limited(self.retry_at)),
                "304" if !self.body.is_empty() => Ok(()),
                "200" => {
                    self.etag = header("etag").map(str::to_owned);
                    self.body = body.into();
                    self.sums.clear();
                    Ok(())
                }
                _ => Err(format!("GitHub could not list releases (HTTP {status}).")),
            }
        }
    }
}

pub(crate) fn fixture(source: &str, preview: bool, root: Option<&Path>) -> Result<Catalog, String> {
    let source = source.strip_prefix("file://").unwrap_or(source);
    if loopback(source) {
        return fetch(source, preview, root);
    }
    if source.contains("://") {
        return Err("Use a local Releases fixture.".into());
    }
    parse(source, preview, &read(source)?, &mut BTreeMap::new())
}

pub(crate) fn fetch(source: &str, preview: bool, root: Option<&Path>) -> Result<Catalog, String> {
    let file = root.map(|r| {
        r.join(if source == API {
            "github-releases.json"
        } else {
            "fixture-releases.json"
        })
    });
    let mut cache = file
        .as_ref()
        .and_then(|p| std::fs::read(p).ok())
        .and_then(|b| serde_json::from_slice::<Cache>(&b).ok())
        .filter(|c| c.source == source)
        .unwrap_or_else(|| Cache {
            source: source.into(),
            ..Cache::default()
        });
    let result = cache
        .refresh()
        .and_then(|()| parse(source, preview, &cache.body, &mut cache.sums));
    if let Some(path) = file {
        if let Ok(bytes) = serde_json::to_vec(&cache) {
            let _ = std::fs::create_dir_all(path.parent().unwrap());
            let _ = relift_cache::write_if_changed(&path, &bytes);
        }
    }
    result
}

fn parse(
    source: &str,
    preview: bool,
    text: &str,
    checksums: &mut BTreeMap<String, String>,
) -> Result<Catalog, String> {
    let mut list: Vec<Release> =
        serde_json::from_str(text).map_err(|e| format!("Invalid releases list: {e}"))?;
    list.sort_by_cached_key(|r| std::cmp::Reverse(version_key(&r.tag_name)));
    let mut components = Vec::new();
    let mut seen = BTreeSet::new();
    let mut prereleases = BTreeSet::new();
    for release in list {
        let tag = &release.tag_name;
        if tag.starts_with("launcher-")
            || release.draft
            || (!preview && release.prerelease)
            || !tag.starts_with(|c: char| c.is_ascii_alphanumeric())
            || !tag
                .bytes()
                .all(|b| b.is_ascii_alphanumeric() || b".-_".contains(&b))
            || tag.ends_with('.')
        {
            continue;
        }
        let Some(sums) = release.assets.iter().find(|a| a.name == "SHA256SUMS") else {
            continue;
        };
        if release.prerelease {
            prereleases.insert(tag.clone());
        }
        let manifest = address(source, sums)?;
        for a in &release.assets {
            let Some((kind, guest, host)) = identify(&a.name) else {
                continue;
            };
            let Some(label) = host_label(host) else {
                continue;
            };
            if a.size == 0 || !seen.insert(a.name.clone()) {
                continue;
            }
            if !checksums.contains_key(&manifest) {
                checksums.insert(manifest.clone(), read(&manifest)?);
            }
            let text = &checksums[&manifest];
            components.push(Component {
                kind,
                guest: guest.map(str::to_owned),
                host: host.into(),
                version: tag.clone(),
                url: address(source, a)?,
                size: a.size,
                sha256: Some(checksum(text, &a.name)?),
                guest_label: guest.map(guest_label),
                host_label: Some(label.into()),
            });
        }
    }
    Ok(Catalog {
        components,
        prereleases,
    })
}
