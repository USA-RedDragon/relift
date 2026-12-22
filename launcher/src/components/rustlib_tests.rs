use std::{io::Read, path::PathBuf, sync::Arc};

use serde_json::json;

use crate::downloads::{FileTransport, Transport};
use crate::manager::tests::{settle, stage};
use crate::releases::testing::entry;

use super::{cli_name, Tool};

const SCREENFX_PIN: &str = include_str!("../../../gpus/screenfx/RELEASE");

struct Mirror(PathBuf, std::sync::Mutex<Vec<String>>);

impl Transport for Mirror {
    fn open(&self, url: &str, start: u64) -> Result<Box<dyn Read + Send>, String> {
        self.1.lock().unwrap().push(url.to_owned());
        let path = url
            .strip_prefix("https://rustlibs.invalid/")
            .map_or_else(|| PathBuf::from(url), |path| self.0.join(path));
        FileTransport.open(path.to_str().unwrap(), start)
    }
}

fn fixture(root: &std::path::Path, binary: &[u8]) -> (crate::Manager, Arc<Mirror>) {
    fixture_with_screenfx(root, binary, false)
}

fn fixture_with_screenfx(
    root: &std::path::Path,
    binary: &[u8],
    screenfx: bool,
) -> (crate::Manager, Arc<Mirror>) {
    let primary = root.join("primary");
    let mirror = root.join("mirror");
    let cli = "cli-v8.7.6";
    let mut index = vec![stage(&primary, cli, &cli_name("linux-x64"), &[], binary)];
    let archive = b"!<arch>\n";
    let digest = crate::toolchain::hex(archive);
    let mut variants = vec![
        (
            "rustlib-xlate",
            "Shader translator library",
            "librelift_gpu_xlate.a",
            vec![],
        ),
        (
            "rustlib-flipper",
            "Flipper library",
            "librelift_gpu_flipperc.a",
            vec!["std"],
        ),
        (
            "rustlib-rtcode-arm64",
            "ARM64 run-time code library",
            "librelift_rtcode_ffi.a",
            vec!["arm64"],
        ),
        (
            "rustlib-rtcode-x86",
            "x86 run-time code library",
            "librelift_rtcode_ffi.a",
            vec!["x86"],
        ),
    ];
    if screenfx {
        variants.push((
            "rustlib-screenfx",
            "ScreenFX",
            "librelift_screenfx.a",
            vec![],
        ));
    }
    for (slug, _, basename, features) in &variants {
        let is_screenfx = *slug == "rustlib-screenfx";
        let versions = if is_screenfx {
            [SCREENFX_PIN.trim(), "0.1.0"]
        } else {
            ["8.7.6", "9.0.0"]
        };
        for version in versions {
            let tag = format!("toolchain-{slug}-v{version}");
            std::fs::create_dir_all(primary.join(&tag)).unwrap();
            std::fs::create_dir_all(mirror.join(&tag)).unwrap();
            let mut header = tar::Header::new_ustar();
            header.set_size(archive.len() as u64);
            header.set_mode(0o644);
            header.set_cksum();
            let mut tar = tar::Builder::new(Vec::new());
            tar.append_data(&mut header, basename, archive.as_slice())
                .unwrap();
            let compressed = zstd::encode_all(tar.into_inner().unwrap().as_slice(), 1).unwrap();
            let multi = is_screenfx && version != "0.1.0";
            let hosts = if multi {
                &super::SCREENFX_HOSTS[..]
            } else {
                &[("linux-x64", super::RUST_LIB_TARGET)]
            };
            let assets: Vec<_> = hosts
                .iter()
                .map(|(host, _)| format!("toolchain-{slug}-{host}.tar.zst"))
                .collect();
            let license = format!("{slug}-LICENSE.txt");
            let files = assets
                .iter()
                .map(|asset| (asset.as_str(), compressed.as_slice()))
                .chain([(license.as_str(), b"fixture license".as_slice())]);
            let mut rows = Vec::new();
            for (name, bytes) in files {
                let path = format!("{tag}/{name}");
                crate::fixture_file(primary.join(&path), vec![0; bytes.len()]).unwrap();
                crate::fixture_file(mirror.join(&path), bytes).unwrap();
                rows.push(
                    json!({"name":name,"size":bytes.len(),"sha256":crate::toolchain::hex(bytes),
                    "urls":[path, format!("https://rustlibs.invalid/{path}")]}),
                );
            }
            let notice = rows.pop().unwrap();
            let mut pins = serde_json::Map::new();
            for (row, (host, target)) in rows.iter_mut().zip(hosts) {
                row["host"] = (*host).into();
                if multi {
                    row["target"] = (*target).into();
                }
                pins.insert((*host).into(), json!({
                    "relift_tag":if is_screenfx { tag.clone() } else { format!("cli-v{version}") },
                    "target":target,"features":features,"archive":basename,"sha256":digest,
                }));
            }
            let mut metadata = json!({"schema":1,"component":"toolchain","tag":tag,"version":version,
                "assets":rows,"sidecars":[notice]});
            if multi {
                metadata["targets"] =
                    json!(hosts.iter().map(|(_, target)| target).collect::<Vec<_>>());
                metadata["rustlibs"] = pins.into();
            } else {
                metadata["rustlib"] = pins.remove("linux-x64").unwrap();
            }
            let listed: Vec<_> = rows
                .iter()
                .chain([&notice])
                .map(|v| {
                    (
                        v["name"].as_str().unwrap(),
                        v["size"].as_u64().unwrap(),
                        v["sha256"].as_str().unwrap(),
                    )
                })
                .collect();
            let manifest = metadata.to_string();
            crate::fixture_file(primary.join(&tag).join("manifest.json"), &manifest).unwrap();
            index.push(entry(&tag, &format!("{tag}/"), &listed, &manifest));
        }
    }
    let releases = primary.join("releases.json");
    crate::fixture_file(&releases, serde_json::to_vec(&index).unwrap()).unwrap();
    let transport = Arc::new(Mirror(mirror, Default::default()));
    let mut manager = crate::Manager::new(
        Some(root.join("installed")),
        releases.to_str(),
        transport.clone(),
    );
    manager.set_host("linux-x64");
    (manager, transport)
}

#[test]
#[cfg(not(target_arch = "wasm32"))]
fn headless_screenfx_dispatch_requires_an_exact_consent_command() {
    let temp = tempfile::tempdir().unwrap();
    let (manager, transport) = fixture_with_screenfx(temp.path(), b"cli", true);
    assert!(crate::screenfx_install_command(["--licenses".into()], || panic!()).is_none());
    let rejected =
        crate::screenfx_install_command(["--install-screenfx".into(), "extra".into()], || panic!());
    assert!(rejected.is_some_and(|outcome| outcome.is_err()));
    assert!(transport.1.lock().unwrap().is_empty());
    let installed = crate::screenfx_install_command(["--install-screenfx".into()], || manager)
        .expect("dispatches the explicit install")
        .unwrap();
    assert_eq!(std::fs::read(&installed).unwrap(), b"!<arch>\n");
    assert_eq!(installed.file_name().unwrap(), "librelift_screenfx.a");
    assert!(transport
        .1
        .lock()
        .unwrap()
        .iter()
        .all(|path| path.contains(&format!("rustlib-screenfx-v{}", SCREENFX_PIN.trim()))));
}

#[test]
fn headless_screenfx_installs_only_the_consented_cross_target() {
    let temp = tempfile::tempdir().unwrap();
    let (manager, transport) = fixture_with_screenfx(temp.path(), b"cli", true);
    let installed = crate::screenfx_install_command(
        ["--install-screenfx", "--target", "android-arm64"].map(Into::into),
        || manager,
    )
    .unwrap()
    .unwrap();
    assert!(installed.starts_with(
        temp.path()
            .join("installed/toolchain-rustlib-screenfx-android-arm64")
    ));
    assert!(!temp
        .path()
        .join("installed/toolchain-rustlib-screenfx-linux-x64")
        .exists());
    assert!(transport
        .1
        .lock()
        .unwrap()
        .iter()
        .any(|p| p.ends_with("screenfx-android-arm64.tar.zst")));
}

#[test]
fn screenfx_install_refuses_unsupported_or_malformed_target_before_discovery() {
    for args in [
        &["--install-screenfx", "--target", "ios-sim-arm64"][..],
        &["--install-screenfx", "--target"][..],
        &["--install-screenfx", "--target", "", "extra"][..],
    ] {
        let outcome =
            crate::screenfx_install_command(args.iter().map(|s| (*s).into()), || panic!());
        assert!(outcome.is_some_and(|result| result.is_err()));
    }
}

#[test]
fn optional_screenfx_uses_its_own_pin_and_explicit_consent() {
    let tmp = tempfile::tempdir().unwrap();
    let (mut manager, transport) = fixture_with_screenfx(tmp.path(), b"cli", true);
    let tool = Tool::from_slug("rustlib-screenfx").expect("ScreenFX is a native component");
    let offer = manager.tool_offer(tool).unwrap().clone();
    assert_eq!(offer.version, SCREENFX_PIN.trim());
    assert!(tool.asset("linux-arm64").is_some());
    assert!(tool.asset("ios-sim-arm64").is_none());
    manager.selection.toolchain = true;
    assert_eq!(manager.download_selected(), 0);
    assert!(manager.verified_tool(tool).is_none());
    assert!(manager.download_tool(&[], &offer).is_err());
    assert!(transport.1.lock().unwrap().is_empty());
    manager.download_tool(&["ScreenFX".into()], &offer).unwrap();
    settle(&mut manager);
    let path = manager.verified_tool(tool).unwrap();
    let root = tmp.path().join("installed");
    assert!(offer.archive_env(&root).is_some());
    assert_eq!(
        std::fs::read(path.with_file_name("LICENSE")).unwrap(),
        b"fixture license"
    );
    assert!(!manager.archive_consent(&offer));
    crate::fixture_file(&path, b"!<arch>\nchanged").unwrap();
    assert!(manager.verified_tool(tool).is_none());
    assert!(offer.archive_env(&root).is_none());
}

#[test]
fn native_build_libraries_use_the_exact_cli_release_and_consent_before_mirror_download() {
    let temp = tempfile::tempdir().unwrap();
    let (mut manager, transport) = fixture(temp.path(), b"cli");
    let primary = temp.path().join("primary");
    let cli = "cli-v8.7.6";
    let archive = b"!<arch>\n";
    let digest = crate::toolchain::hex(archive);
    let variants = Tool::RUST_LIBS.map(|tool| {
        (
            tool.slug(),
            tool.label(),
            tool.rust_archive().unwrap().0,
            (),
        )
    });
    assert_eq!(
        manager.catalog().unwrap().components.len(),
        9,
        "each Rust library version must remain selectable"
    );
    manager.selection.toolchain = true;
    assert_eq!(manager.download_selected(), 0);
    assert!(transport.1.lock().unwrap().is_empty());
    assert_eq!(manager.download_cli_only(), 1);
    settle(&mut manager);
    transport.1.lock().unwrap().clear();
    for (slug, row, basename, _) in variants {
        let tool = Tool::from_slug(slug).unwrap();
        let offer = manager.tool_offer(tool).unwrap().clone();
        assert_eq!(offer.version, "8.7.6");
        assert!(manager.download_tool(&[], &offer).is_err());
        let mut stale = offer.clone();
        stale.sha256 = Some("00".repeat(32));
        let missing = [row.to_owned()];
        assert!(manager.download_tool(&missing, &stale).is_err());
        assert!(transport.1.lock().unwrap().is_empty());
        manager.download_tool(&missing, &offer).unwrap();
        settle(&mut manager);
        let path = manager.verified_tool(tool).unwrap();
        assert_eq!(path.file_name().unwrap(), basename);
        assert_eq!(std::fs::read(&path).unwrap(), archive);
        let root = temp.path().join("installed");
        let (variable, handoff) = offer.archive_env(&root).unwrap();
        assert_eq!(variable, tool.variable());
        let handoff: serde_json::Value = serde_json::from_str(handoff.to_str().unwrap()).unwrap();
        assert_eq!(handoff["relift_tag"], cli);
        assert_eq!(handoff["target"], "x86_64-unknown-linux-gnu");
        assert_eq!(handoff["archive"], path.to_str().unwrap());
        assert_eq!(handoff["sha256"], digest);
        assert!(transport
            .1
            .lock()
            .unwrap()
            .iter()
            .any(|url| url.starts_with("https://rustlibs.invalid/")));
        transport.1.lock().unwrap().clear();
        let missing_index = primary.join("missing-releases.json");
        let mut offline = crate::Manager::new(
            Some(root.clone()),
            missing_index.to_str(),
            transport.clone(),
        );
        offline.set_host("linux-x64");
        assert_eq!(offline.verified_tool(tool).as_deref(), Some(path.as_path()));
        let (name, offline_handoff) = tool.receipt_env(&root, "linux-x64", "8.7.6").unwrap();
        assert_eq!(name, variable);
        assert_eq!(
            serde_json::from_str::<serde_json::Value>(offline_handoff.to_str().unwrap()).unwrap(),
            handoff
        );
        assert!(transport.1.lock().unwrap().is_empty());
        crate::fixture_file(&path, b"corrupt!").unwrap();
        assert!(manager.verified_tool(tool).is_none());
        assert!(offline.verified_tool(tool).is_none());
    }
}
#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
#[test]
fn a_late_archive_parks_the_same_build_instead_of_failing_it() {
    use crate::QueueSink;

    let temp = tempfile::tempdir().unwrap();
    let script = br#"#!/bin/sh
need() { printf 'relift-rustlib-required %s\n' "$1" >&2; exit 79; }
[ -n "$RELIFT_XLATE_COMPONENT" ] || need rustlib-xlate
[ -n "$RELIFT_RTCODE_ARM64_COMPONENT" ] || need rustlib-rtcode-arm64
case "$RELIFT_XLATE_COMPONENT" in *librelift_gpu_xlate.a*cli-v8.7.6*) ;; *) exit 2;; esac
case "$RELIFT_RTCODE_ARM64_COMPONENT" in *librelift_rtcode_ffi.a*cli-v8.7.6*) ;; *) exit 3;; esac
exit 0
"#;
    let (mut manager, transport) = fixture(temp.path(), script);
    assert_eq!(manager.download_cli_only(), 1);
    settle(&mut manager);
    transport.1.lock().unwrap().clear();
    let mut backend = crate::Backend::new(vec![], None);
    backend.select_cli(&manager);
    let id = backend.enqueue(
        "fresh Switch",
        "",
        &["relift-linux-x64".into(), "build".into()],
    );
    backend.start_worker().unwrap().join().unwrap();
    assert_eq!(backend.job(id).unwrap().state(), &crate::JobState::Waiting);
    let (prompt_id, offer) = backend.late_archive(&mut manager, None).unwrap();
    assert_eq!(prompt_id, id);
    assert_eq!(offer.version, "8.7.6");
    assert_eq!(offer.native_tool(), Some(Tool::Xlate));
    assert!(transport.1.lock().unwrap().is_empty());
    let mut stale = offer.clone();
    stale.sha256 = Some("00".repeat(32));
    assert_eq!(
        backend.late_archive(&mut manager, Some((id, stale))),
        Some((id, offer.clone()))
    );
    assert!(transport.1.lock().unwrap().is_empty());
    assert!(backend
        .late_archive(&mut manager, Some((id, offer)))
        .is_none());
    settle(&mut manager);
    assert!(backend.late_archive(&mut manager, None).is_none());
    let before = web_time::Instant::now();
    loop {
        assert!(before.elapsed() < std::time::Duration::from_secs(10));
        if backend.job(id).unwrap().late_archive == Some(Tool::RtcodeArm64) {
            break;
        }
        std::thread::yield_now();
    }
    let offline_restart = crate::Manager::new(
        Some(temp.path().join("installed")),
        temp.path().join("primary/releases.json").to_str(),
        transport.clone(),
    );
    let second = offline_restart
        .archive_offer(Tool::RtcodeArm64, "8.7.6")
        .unwrap();
    assert!(
        offline_restart.archive_consent(second),
        "a verified install remembers prior consent"
    );
    assert!(
        backend.late_archive(&mut manager, None).is_none(),
        "approval covers the next late library"
    );
    settle(&mut manager);
    assert!(backend.late_archive(&mut manager, None).is_none());
    loop {
        assert!(before.elapsed() < std::time::Duration::from_secs(10));
        match backend.job(id).unwrap().state() {
            crate::JobState::Done => break,
            crate::JobState::Failed(error) => panic!("{error}"),
            _ => std::thread::yield_now(),
        }
    }
    assert_eq!(backend.jobs().len(), 1);
    let urls = transport.1.lock().unwrap();
    for tool in ["xlate", "rtcode-arm64"] {
        let path = format!("https://rustlibs.invalid/toolchain-rustlib-{tool}-v8.7.6/toolchain-rustlib-{tool}-linux-x64.tar.zst");
        assert_eq!(urls.iter().filter(|url| *url == &path).count(), 1);
    }
    assert!(!urls.iter().any(|url| url.contains("v9.0.0")));
}
