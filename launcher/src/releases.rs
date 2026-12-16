//! Public GitHub Releases metadata. Only a loopback server or a file can replace it in tests.
use crate::components::{Abi, Catalog, Component, Kind};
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
    let list: Vec<Release> = serde_json::from_str(&read_list(API).unwrap()).unwrap();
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
    let releases=["launcher-v1.1.0","launcher-v1.9.0-rc.1","launcher-v1.0.0","v9.0.0","cli-v10.0.0","runtime-gb-v11.0.0"].map(|tag|serde_json::json!({"tag_name":tag,"draft":false,"prerelease":false,"body":"Changes","assets":[{"name":asset,"size":900,"browser_download_url":asset},{"name":"SHA256SUMS","size":90,"browser_download_url":"SHA256SUMS"}]}));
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
    let json = serde_json::json!([{"tag_name":"launcher-v1.0.0","draft":false,"prerelease":false,"assets":[{"name":"relift-linux-x64","size":8,"browser_download_url":"relift-linux-x64"},{"name":"manifest.json","size":8,"browser_download_url":"manifest.json"}]}]);
    crate::fixture_file(&src, json.to_string()).unwrap();
    assert!(fixture(src.to_str().unwrap(), false, None)
        .unwrap()
        .components
        .is_empty());
}

#[test]
fn every_component_has_its_own_tag_prefix() {
    let t = |s: &str| tag(s).map(|t| (t.kind, t.name, t.version));
    assert_eq!(t("cli-v0.1.0"), Some((Kind::Cli, None, "0.1.0".into())));
    assert_eq!(
        t("runtime-gb-v1.2.3-rc.1"),
        Some((Kind::Runtime, Some("gb".into()), "1.2.3-rc.1".into()))
    );
    assert_eq!(
        t("toolchain-llvm-wasm-22.1.8-r1"),
        Some((
            Kind::Toolchain,
            Some("llvm-wasm".into()),
            "22.1.8-r1".into()
        ))
    );
    for not in [
        "v1.0.0",
        "launcher-v1.0.0",
        "cli-1.0.0",
        "cli-v1.0",
        "cli-v01.0.0",
        "runtime-v1.0.0",
        "runtime-zx81-v1.0.0",
        "runtime-gb-1.0.0",
        "toolchain-llvm-wasm-22.1.8",
        "toolchain-llvm-wasm-22.1.8-r0",
        "toolchain-llvm-wasm-22.1.8-rx",
        "toolchain-llvm-wasm-22.1.8-rc.1-r1",
        "cli-v1.0.0+build",
    ] {
        assert_eq!(t(not), None, "{not}");
    }
}

#[test]
fn toolchain_revisions_order_by_number_not_by_text() {
    let order = |s: &str| tag(s).unwrap().order;
    assert!(order("toolchain-llvm-wasm-22.1.8-r10") > order("toolchain-llvm-wasm-22.1.8-r9"));
    assert!(order("toolchain-llvm-wasm-22.2.0-r1") > order("toolchain-llvm-wasm-22.1.8-r10"));
}

#[cfg(test)]
mod catalog_tests {
    use super::testing::{entry, manifest, File};
    use super::*;

    fn publish(
        dir: &Path,
        releases: &mut Vec<serde_json::Value>,
        release: &str,
        abi: (u32, u32, u32),
        targets: &[&str],
        files: &[File],
    ) {
        let text = manifest(release, abi, targets, files);
        std::fs::create_dir_all(dir.join(release)).unwrap();
        crate::fixture_file(dir.join(release).join("manifest.json"), &text).unwrap();
        releases.push(entry(release, &format!("{release}/"), files, &text));
    }

    fn catalog(
        releases: &[serde_json::Value],
        dir: &Path,
        preview: bool,
    ) -> Result<Catalog, String> {
        let path = dir.join("releases.json");
        crate::fixture_file(&path, serde_json::to_vec(releases).unwrap()).unwrap();
        fixture(path.to_str().unwrap(), preview, None)
    }

    const H: &str = "abababababababababababababababababababababababababababababababab";

    #[test]
    fn each_component_is_found_by_its_own_prefix_and_the_newest_of_each_wins() {
        let dir = tempfile::tempdir().unwrap();
        let mut r = Vec::new();
        publish(
            dir.path(),
            &mut r,
            "cli-v0.9.0",
            (20, 20, 20),
            &[],
            &[("relift-linux-x64", 5, H)],
        );
        publish(
            dir.path(),
            &mut r,
            "cli-v0.10.0",
            (20, 20, 20),
            &[],
            &[("relift-linux-x64", 6, H), ("relift-windows-x64.exe", 7, H)],
        );
        publish(
            dir.path(),
            &mut r,
            "runtime-gb-v0.3.0",
            (20, 20, 20),
            &["linux-x64", "macos-arm64"],
            &[("runtime-gb.tar.zst", 100, H)],
        );
        publish(
            dir.path(),
            &mut r,
            "runtime-gba-v0.1.0",
            (20, 20, 20),
            &["linux-x64"],
            &[("runtime-gba.tar.zst", 90, H)],
        );
        publish(
            dir.path(),
            &mut r,
            "toolchain-llvm-wasm-22.1.8-r9",
            (0, 0, 0),
            &[],
            &[("llvm.tar.zst", 50, H)],
        );
        publish(
            dir.path(),
            &mut r,
            "toolchain-llvm-wasm-22.1.8-r10",
            (0, 0, 0),
            &[],
            &[("llvm.tar.zst", 60, H)],
        );
        let c = catalog(&r, dir.path(), false).unwrap();
        let mut rows: Vec<_> = c
            .components
            .iter()
            .map(|c| (c.id(), c.version.clone(), c.size))
            .collect();
        rows.sort();
        assert_eq!(
            rows,
            [
                ("relift-cli-linux-x64".to_string(), "0.10.0".to_string(), 6),
                (
                    "relift-cli-windows-x64".to_string(),
                    "0.10.0".to_string(),
                    7
                ),
                ("runtime-gb-linux-x64".to_string(), "0.3.0".to_string(), 100),
                (
                    "runtime-gb-macos-arm64".to_string(),
                    "0.3.0".to_string(),
                    100
                ),
                ("runtime-gba-linux-x64".to_string(), "0.1.0".to_string(), 90),
                (
                    "toolchain-llvm-wasm".to_string(),
                    "22.1.8-r10".to_string(),
                    60
                ),
            ]
        );
        let gb: Vec<_> = c
            .components
            .iter()
            .filter(|c| c.guest.as_deref() == Some("gb"))
            .collect();
        assert_eq!(gb[0].url, gb[1].url, "one archive serves every host");
        assert_eq!(gb[0].sha256.as_deref(), Some(H));
        assert_eq!(
            gb[0].abi,
            Some(Abi {
                provides: 20,
                min: 20,
                max: 20
            })
        );
    }

    #[test]
    fn a_bare_v_tag_and_a_release_without_a_manifest_are_not_components() {
        let dir = tempfile::tempdir().unwrap();
        let mut r = Vec::new();
        publish(
            dir.path(),
            &mut r,
            "cli-v0.1.0",
            (20, 20, 20),
            &[],
            &[("relift-linux-x64", 5, H)],
        );
        let mut old = r[0].clone();
        old["tag_name"] = "v9.0.0".into();
        r.push(old);
        let mut bare = r[0].clone();
        bare["tag_name"] = "cli-v0.2.0".into();
        bare["assets"]
            .as_array_mut()
            .unwrap()
            .retain(|a| a["name"] != "manifest.json");
        r.push(bare);
        let c = catalog(&r, dir.path(), false).unwrap();
        assert_eq!(c.components.len(), 1);
        assert_eq!(
            c.components[0].version, "0.1.0",
            "falls back to the newest release that has a manifest"
        );
    }

    #[test]
    fn drafts_and_prereleases_are_hidden_unless_asked_for() {
        let dir = tempfile::tempdir().unwrap();
        let mut r = Vec::new();
        publish(
            dir.path(),
            &mut r,
            "cli-v0.1.0",
            (20, 20, 20),
            &[],
            &[("relift-linux-x64", 5, H)],
        );
        publish(
            dir.path(),
            &mut r,
            "cli-v0.2.0-rc.1",
            (20, 20, 20),
            &[],
            &[("relift-linux-x64", 5, H)],
        );
        publish(
            dir.path(),
            &mut r,
            "cli-v0.3.0",
            (20, 20, 20),
            &[],
            &[("relift-linux-x64", 5, H)],
        );
        r[2]["draft"] = true.into();
        assert_eq!(
            catalog(&r, dir.path(), false).unwrap().components[0].version,
            "0.1.0"
        );
        assert_eq!(
            catalog(&r, dir.path(), true).unwrap().components[0].version,
            "0.2.0-rc.1"
        );
    }

    #[test]
    fn a_manifest_that_disagrees_with_the_release_stops_discovery() {
        let dir = tempfile::tempdir().unwrap();
        let ok = |files: &[File], tweak: &dyn Fn(&mut serde_json::Value)| {
            let mut r = Vec::new();
            publish(
                dir.path(),
                &mut r,
                "runtime-gb-v0.1.0",
                (20, 20, 20),
                &["linux-x64"],
                files,
            );
            let path = dir.path().join("runtime-gb-v0.1.0/manifest.json");
            let mut m: serde_json::Value =
                serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).unwrap();
            tweak(&mut m);
            let text = m.to_string();
            crate::fixture_file(&path, &text).unwrap();
            let last = r[0]["assets"].as_array().unwrap().len() - 1;
            r[0]["assets"][last]["size"] = text.len().into();
            catalog(&r, dir.path(), false)
        };
        let f: &[File] = &[("runtime-gb.tar.zst", 100, H)];
        assert!(ok(f, &|_| {}).is_ok());
        for (why, tweak) in [
            (
                "tag",
                Box::new(|m: &mut serde_json::Value| m["tag"] = "runtime-gb-v0.2.0".into())
                    as Box<dyn Fn(&mut serde_json::Value)>,
            ),
            ("guest", Box::new(|m| m["guest"] = "gba".into())),
            ("schema", Box::new(|m| m["schema"] = 2.into())),
            ("size", Box::new(|m| m["assets"][0]["size"] = 99.into())),
            ("hash", Box::new(|m| m["assets"][0]["sha256"] = "zz".into())),
            (
                "abi",
                Box::new(|m| {
                    m.as_object_mut().unwrap().remove("abi");
                }),
            ),
            (
                "requires",
                Box::new(|m| {
                    m.as_object_mut().unwrap().remove("requires");
                }),
            ),
            (
                "range",
                Box::new(|m| m["requires"]["abi"]["min"] = 99.into()),
            ),
            (
                "unlisted file",
                Box::new(|m| m["assets"][0]["name"] = "runtime-gb-extra.tar.zst".into()),
            ),
            (
                "second archive",
                Box::new(|m| {
                    let a = m["assets"][0].clone();
                    m["assets"].as_array_mut().unwrap().push(a);
                }),
            ),
        ] {
            let err = ok(f, &*tweak).expect_err(why);
            assert!(err.contains("runtime-gb-v0.1.0"), "{why}: {err}");
        }
    }

    #[test]
    fn mirrors_follow_the_release_address_and_must_be_https() {
        let dir = tempfile::tempdir().unwrap();
        let try_urls = |second: &str| {
            let mut r = Vec::new();
            let files: &[File] = &[("runtime-gb.tar.zst", 100, H)];
            publish(
                dir.path(),
                &mut r,
                "runtime-gb-v0.1.0",
                (20, 20, 20),
                &["linux-x64"],
                files,
            );
            let path = dir.path().join("runtime-gb-v0.1.0/manifest.json");
            let mut m: serde_json::Value =
                serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).unwrap();
            m["assets"][0]["urls"] =
                serde_json::json!(["runtime-gb-v0.1.0/runtime-gb.tar.zst", second]);
            let text = m.to_string();
            crate::fixture_file(&path, &text).unwrap();
            let last = r[0]["assets"].as_array().unwrap().len() - 1;
            r[0]["assets"][last]["size"] = text.len().into();
            catalog(&r, dir.path(), false)
        };
        let good = "https://r2.example/runtime-gb-v0.1.0/runtime-gb.tar.zst";
        let c = try_urls(good).unwrap();
        assert_eq!(c.components[0].mirrors, [good]);
        assert!(c.components[0].url.ends_with("runtime-gb.tar.zst"));
        for bad in [
            "http://r2.example/x",
            "ftp://r2.example/x",
            "/etc/passwd",
            "https://r2 .example/x",
            "",
        ] {
            assert!(try_urls(bad).unwrap_err().contains("mirror"), "{bad}");
        }
    }

    #[test]
    fn a_cli_manifest_must_name_the_right_host_for_each_file() {
        let dir = tempfile::tempdir().unwrap();
        let mut r = Vec::new();
        publish(
            dir.path(),
            &mut r,
            "cli-v0.1.0",
            (20, 20, 20),
            &[],
            &[("relift-linux-x64", 5, H)],
        );
        let path = dir.path().join("cli-v0.1.0/manifest.json");
        let mut m: serde_json::Value =
            serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).unwrap();
        m["assets"][0]["host"] = "macos-x64".into();
        let text = m.to_string();
        crate::fixture_file(&path, &text).unwrap();
        let last = r[0]["assets"].as_array().unwrap().len() - 1;
        r[0]["assets"][last]["size"] = text.len().into();
        assert!(catalog(&r, dir.path(), false)
            .unwrap_err()
            .contains("wrong host"));
    }
}

/// Builders for the release fixtures the tests across the launcher share.
#[cfg(test)]
pub(crate) mod testing {
    use super::{tag, Kind};
    use serde_json::{json, Value};

    /// One file of a fixture release: name, size, sha256.
    pub(crate) type File<'a> = (&'a str, u64, &'a str);

    /// A `manifest.json` for `tag`: the interface version it has, the range it requires of the
    /// other side, the targets of a runtime and its files.
    pub(crate) fn manifest(
        release: &str,
        abi: (u32, u32, u32),
        targets: &[&str],
        files: &[File],
    ) -> String {
        let t = tag(release).expect("a component tag");
        let component = match t.kind {
            Kind::Cli => "cli",
            Kind::Runtime => "runtime",
            Kind::Toolchain => "toolchain",
        };
        let assets: Vec<Value> = files
            .iter()
            .map(|(name, size, sha)| {
                let mut a = json!({"name":name,"size":size,"sha256":sha});
                if let Some(host) = name
                    .strip_prefix("relift-")
                    .map(|h| h.trim_end_matches(".exe"))
                {
                    a["host"] = host.into();
                }
                a
            })
            .collect();
        let mut m = json!({"schema":1,"component":component,"tag":release,"version":t.version,
            "assets":assets,"targets":targets});
        if t.kind != Kind::Toolchain {
            m["abi"] = abi.0.into();
            m["requires"] = json!({"abi":{"min":abi.1,"max":abi.2}});
        }
        if t.kind == Kind::Runtime {
            m["guest"] = t.name.into();
        }
        m.to_string()
    }

    /// The Releases API entry for `release`, its files and manifest at `{prefix}{name}`.
    pub(crate) fn entry(release: &str, prefix: &str, files: &[File], manifest_text: &str) -> Value {
        let mut assets: Vec<Value> = files
            .iter()
            .map(|(name, size, _)| json!({"name":name,"size":size,"browser_download_url":format!("{prefix}{name}")}))
            .collect();
        assets.push(json!({"name":"manifest.json","size":manifest_text.len(),
            "browser_download_url":format!("{prefix}manifest.json")}));
        json!({"tag_name":release,"draft":false,"prerelease":release.contains("-rc")||release.contains("-beta"),"assets":assets})
    }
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
    let list: Vec<Release> =
        serde_json::from_str(&read_list(source)?).map_err(|e| e.to_string())?;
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
    let binary = name.strip_prefix("relift-")?;
    let host = binary.strip_suffix(".exe").unwrap_or(binary);
    if host.starts_with("windows-") != binary.ends_with(".exe") {
        return None;
    }
    Some((Kind::Cli, None, host))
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

/// The whole releases list: every page when `source` is a web address, else the file.
fn read_list(source: &str) -> Result<String, String> {
    if source != API && !loopback(source) {
        return read(source);
    }
    let mut all: Vec<serde_json::Value> = Vec::new();
    for page in 1..=MAX_PAGES {
        let items: Vec<serde_json::Value> = serde_json::from_str(&read(&page_url(source, page))?)
            .map_err(|e| format!("Invalid releases list: {e}"))?;
        let last = items.len() < PER_PAGE;
        all.extend(items);
        if last {
            break;
        }
    }
    serde_json::to_string(&all).map_err(|e| e.to_string())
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
    manifests: BTreeMap<String, String>,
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

/// Releases per request, the most GitHub allows, and the most pages read. Each component
/// is its own tag in one repository, so the list is long and the newest of each component
/// can sit beyond the first page.
const PER_PAGE: usize = 100;
const MAX_PAGES: usize = 20;

fn page_url(source: &str, page: usize) -> String {
    let join = if source.contains('?') { '&' } else { '?' };
    format!("{source}{join}per_page={PER_PAGE}&page={page}")
}

impl Cache {
    /// Reads every page of the list into one JSON array.
    fn refresh(&mut self) -> Result<(), String> {
        if self.retry_at > now() {
            return Err(limited(self.retry_at));
        }
        let mut all: Vec<serde_json::Value> = Vec::new();
        for page in 1..=MAX_PAGES {
            let Some(text) = self.page(page)? else {
                return Ok(());
            };
            let items: Vec<serde_json::Value> =
                serde_json::from_str(&text).map_err(|e| format!("Invalid releases list: {e}"))?;
            let last = items.len() < PER_PAGE;
            all.extend(items);
            if last {
                break;
            }
        }
        self.body = serde_json::to_string(&all).map_err(|e| e.to_string())?;
        self.manifests.clear();
        Ok(())
    }

    /// One page of the list; `None` when the first page is unchanged since the cached copy.
    #[cfg(target_os = "android")]
    fn page(&mut self, page: usize) -> Result<Option<String>, String> {
        read(&page_url(&self.source, page)).map(Some)
    }

    #[cfg(not(target_os = "android"))]
    fn page(&mut self, page: usize) -> Result<Option<String>, String> {
        let mut cmd = curl(&page_url(&self.source, page));
        cmd.args([
            "--include",
            "--suppress-connect-headers",
            "--header",
            "Accept: application/vnd.github+json",
        ]);
        if let (1, Some(tag)) = (page, &self.etag) {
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
            "304" if page == 1 && !self.body.is_empty() => Ok(None),
            "200" => {
                if page == 1 {
                    self.etag = header("etag").map(str::to_owned);
                }
                Ok(Some(body.into()))
            }
            _ => Err(format!("GitHub could not list releases (HTTP {status}).")),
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
        .and_then(|()| parse(source, preview, &cache.body, &mut cache.manifests));
    if let Some(path) = file {
        if let Ok(bytes) = serde_json::to_vec(&cache) {
            let _ = std::fs::create_dir_all(path.parent().unwrap());
            let _ = relift_cache::write_if_changed(&path, &bytes);
        }
    }
    result
}

/// What a release tag names. Every component has its own tag prefix: `cli-v1.2.3`,
/// `runtime-gb-v1.2.3` and `toolchain-llvm-wasm-22.1.8-r1`. A bare `v1.2.3` or a
/// `launcher-` tag belongs to no component.
#[derive(Debug, PartialEq, Eq)]
pub(crate) struct Tag {
    pub kind: Kind,
    /// The guest of a runtime, the name of a toolchain.
    pub name: Option<String>,
    /// The version directory name: `1.2.3`, `22.1.8-r1`.
    pub version: String,
    order: (semver::Version, u64),
}

pub(crate) fn tag(text: &str) -> Option<Tag> {
    let plain = |v: &str| {
        let parsed = semver::Version::parse(v).ok()?;
        (parsed.build.is_empty()
            && v.bytes()
                .all(|b| b.is_ascii_alphanumeric() || b".-".contains(&b)))
        .then_some(parsed)
    };
    if let Some(v) = text.strip_prefix("cli-v") {
        return Some(Tag {
            kind: Kind::Cli,
            name: None,
            version: v.into(),
            order: (plain(v)?, 0),
        });
    }
    if let Some(rest) = text.strip_prefix("runtime-") {
        let (guest, v) = rest.split_once("-v")?;
        crate::SOURCE_GUESTS.contains(&guest).then_some(())?;
        return Some(Tag {
            kind: Kind::Runtime,
            name: Some(guest.into()),
            version: v.into(),
            order: (plain(v)?, 0),
        });
    }
    if let Some(v) = text.strip_prefix("toolchain-llvm-wasm-") {
        let (llvm, revision) = v.split_once("-r")?;
        let number = revision
            .parse::<u64>()
            .ok()
            .filter(|_| !revision.starts_with('0'))?;
        let parsed = plain(llvm).filter(|p| p.pre.is_empty())?;
        return Some(Tag {
            kind: Kind::Toolchain,
            name: Some("llvm-wasm".into()),
            version: v.into(),
            order: (parsed, number),
        });
    }
    None
}

#[derive(Deserialize)]
struct Manifest {
    schema: u32,
    component: String,
    tag: String,
    version: String,
    guest: Option<String>,
    abi: Option<u32>,
    requires: Option<Requires>,
    #[serde(default)]
    targets: Vec<String>,
    assets: Vec<Listed>,
}

#[derive(Deserialize)]
struct Requires {
    abi: Option<Range>,
}

#[derive(Deserialize)]
struct Range {
    min: u32,
    max: u32,
}

#[derive(Deserialize)]
struct Listed {
    name: String,
    size: u64,
    sha256: String,
    host: Option<String>,
    /// The address GitHub serves the file at, then mirrors with the same bytes.
    urls: Option<Vec<String>>,
}

fn component_name(kind: Kind) -> &'static str {
    match kind {
        Kind::Cli => "cli",
        Kind::Runtime => "runtime",
        Kind::Toolchain => "toolchain",
    }
}

/// The rows one release offers, checked against its `manifest.json`. A release without a
/// manifest is not a component release. A manifest that disagrees with its tag, or with
/// the assets GitHub lists, stops discovery rather than offering a file nobody vouched for.
fn rows(
    source: &str,
    release: &Release,
    tag: &Tag,
    manifest: &Manifest,
) -> Result<Vec<Component>, String> {
    let bad = |why: &str| format!("The manifest of {} {why}.", release.tag_name);
    if manifest.schema != 1 {
        return Err(bad("has an unknown schema"));
    }
    if manifest.tag != release.tag_name
        || manifest.version != tag.version
        || manifest.component != component_name(tag.kind)
        || (tag.kind == Kind::Runtime && manifest.guest != tag.name)
    {
        return Err(bad("does not match its tag"));
    }
    let abi = match (
        tag.kind,
        manifest.abi,
        manifest.requires.as_ref().and_then(|r| r.abi.as_ref()),
    ) {
        (Kind::Toolchain, None, _) => None,
        (_, Some(provides), Some(r)) if r.min <= r.max => Some(Abi {
            provides,
            min: r.min,
            max: r.max,
        }),
        _ => return Err(bad("does not state its ABI and the ABI it requires")),
    };
    let mut listed = BTreeSet::new();
    let mut found = Vec::new();
    for l in &manifest.assets {
        if !listed.insert(l.name.as_str()) {
            return Err(bad("lists a file twice"));
        }
        if l.sha256.len() != 64 || !l.sha256.bytes().all(|b| b.is_ascii_hexdigit()) {
            return Err(bad(&format!("has an invalid checksum for {}", l.name)));
        }
        let mut same = release.assets.iter().filter(|a| a.name == l.name);
        let asset = match (same.next(), same.next()) {
            (Some(a), None) if a.size == l.size && l.size > 0 => a,
            _ => return Err(bad(&format!("does not match the file {}", l.name))),
        };
        let url = address(source, asset)?;
        let mut mirrors = Vec::new();
        if let Some(urls) = &l.urls {
            if urls.first() != Some(&asset.browser_download_url) {
                return Err(bad(&format!(
                    "lists a first address for {} that is not the release's",
                    l.name
                )));
            }
            for m in &urls[1..] {
                let web = m.starts_with("https://") || (loopback(source) && loopback(m));
                if !web || m.bytes().any(|b| b.is_ascii_control() || b == b' ') {
                    return Err(bad(&format!("lists an unusable mirror for {}", l.name)));
                }
                mirrors.push(m.clone());
            }
        }
        found.push((l, url, mirrors));
    }
    let row = |kind, guest: Option<&str>, host: &str, l: &Listed, url: &str, mirrors: &[String]| {
        Component {
            kind,
            guest: guest.map(str::to_owned),
            host: host.into(),
            version: tag.version.clone(),
            url: url.into(),
            size: l.size,
            sha256: Some(l.sha256.to_ascii_lowercase()),
            guest_label: guest.map(guest_label),
            host_label: host_label(host).map(str::to_owned),
            abi,
            mirrors: mirrors.to_vec(),
        }
    };
    let mut out = Vec::new();
    match tag.kind {
        Kind::Cli => {
            for (l, url, mirrors) in &found {
                let Some((Kind::Cli, None, host)) = identify(&l.name) else {
                    return Err(bad(&format!("lists {}, which is not a CLI file", l.name)));
                };
                if l.host.as_deref() != Some(host) {
                    return Err(bad(&format!("names the wrong host for {}", l.name)));
                }
                if host_label(host).is_some() {
                    out.push(row(Kind::Cli, None, host, l, url, mirrors));
                }
            }
        }
        Kind::Runtime => {
            let guest = tag.name.as_deref().unwrap_or_default();
            let [(l, url, mirrors)] = found.as_slice() else {
                return Err(bad("must list exactly one runtime archive"));
            };
            if l.name != format!("runtime-{guest}.tar.zst") {
                return Err(bad("lists the wrong archive for its guest"));
            }
            let mut seen = BTreeSet::new();
            for host in &manifest.targets {
                if !seen.insert(host) {
                    return Err(bad("lists a target twice"));
                }
                if host_label(host).is_some() {
                    out.push(row(Kind::Runtime, Some(guest), host, l, url, mirrors));
                }
            }
        }
        Kind::Toolchain => {
            let [(l, url, mirrors)] = found.as_slice() else {
                return Err(bad("must list exactly one toolchain archive"));
            };
            out.push(row(
                Kind::Toolchain,
                tag.name.as_deref(),
                "any",
                l,
                url,
                mirrors,
            ));
        }
    }
    Ok(out)
}

fn parse(
    source: &str,
    preview: bool,
    text: &str,
    manifests: &mut BTreeMap<String, String>,
) -> Result<Catalog, String> {
    let list: Vec<Release> =
        serde_json::from_str(text).map_err(|e| format!("Invalid releases list: {e}"))?;
    let mut tagged: Vec<(Tag, Release)> = list
        .into_iter()
        .filter(|r| !r.draft && (preview || !r.prerelease))
        .filter_map(|r| Some((tag(&r.tag_name)?, r)))
        .collect();
    tagged.sort_by(|a, b| b.0.order.cmp(&a.0.order));
    let mut components = Vec::new();
    let mut seen = BTreeSet::new();
    let mut prereleases = BTreeSet::new();
    for (tag, release) in tagged {
        if !seen.insert((tag.kind, tag.name.clone())) {
            continue;
        }
        let Some(listed) = release.assets.iter().find(|a| a.name == "manifest.json") else {
            seen.remove(&(tag.kind, tag.name.clone()));
            continue;
        };
        let url = address(source, listed)?;
        if !manifests.contains_key(&url) {
            manifests.insert(url.clone(), read(&url)?);
        }
        let manifest: Manifest = serde_json::from_str(&manifests[&url])
            .map_err(|e| format!("The manifest of {} is invalid: {e}", release.tag_name))?;
        if release.prerelease {
            prereleases.insert(release.tag_name.clone());
        }
        components.extend(rows(source, &release, &tag, &manifest)?);
    }
    components.sort_by(|a, b| (a.kind, &a.guest).cmp(&(b.kind, &b.guest)));
    Ok(Catalog {
        components,
        prereleases,
    })
}
