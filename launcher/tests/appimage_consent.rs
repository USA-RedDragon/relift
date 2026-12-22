#![cfg(all(
    target_os = "linux",
    any(target_arch = "x86_64", target_arch = "aarch64")
))]

use relift_launcher::{DownloadState, Manager, Transport};
use std::io::Read;
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

// Measured on the SHA256SUMS-verified raw files. A wrong payload of exactly
// the expected length must still fail checksum verification.
const PINNED_BYTES: u64 = if cfg!(target_arch = "x86_64") {
    539_408
} else {
    633_664
};

#[derive(Default)]
struct Requests(Mutex<Vec<String>>);
impl Transport for Requests {
    fn open(&self, url: &str, _: u64) -> Result<Box<dyn Read + Send>, String> {
        self.0.lock().unwrap().push(url.into());
        Ok(Box::new(std::io::repeat(0).take(PINNED_BYTES)))
    }
}

fn probe(cache: &std::path::Path) -> serde_json::Value {
    let arch = std::env::consts::ARCH;
    let sums = include_str!("../../scripts/toolchain/appimage-runtime/SHA256SUMS");
    let hash = sums
        .lines()
        .find_map(|line| {
            let (digest, name) = line.split_once("  ")?;
            (name == format!("runtime-{arch}")).then_some(digest)
        })
        .unwrap();
    serde_json::json!({
        "tools": { "AppImage runtime": false },
        "appimage_runtime": {
            "tag": "toolchain-appimage-runtime-v0.0.0",
            "legacy_tag": "toolchain-appimage-runtime-20251108-r2",
            "arch": arch,
            "sha256": hash,
            "cache": cache,
        }
    })
}

#[test]
fn independent_cli_pins_cannot_authorize_an_unusable_loader() {
    let root = tempfile::tempdir().unwrap();
    let cache = root.path().join("cache");
    let requests = Arc::new(Requests::default());
    let mut manager = Manager::new(None, None, requests.clone());
    let matching = probe(&cache);
    for (field, other) in [
        ("tag", "toolchain-appimage-runtime-v0.0.1"),
        (
            "sha256",
            "0000000000000000000000000000000000000000000000000000000000000000",
        ),
        ("legacy_tag", "toolchain-appimage-runtime-v0.0.0"),
        ("arch", "other"),
        ("cache", "/other-cache"),
    ] {
        let mut different = matching.clone();
        different["appimage_runtime"][field] = other.into();
        let stale = manager
            .appimage_runtime(&cache, &matching)
            .unwrap()
            .unwrap();
        assert!(
            manager
                .download_appimage_runtime(stale, &different)
                .is_none(),
            "{field} changed after preview"
        );
        assert!(
            manager.appimage_runtime(&cache, &different).is_err(),
            "{field} mismatch must block the offer"
        );
    }
    let old = serde_json::json!({"tools": {"AppImage runtime": false}});
    assert!(manager.appimage_runtime(&cache, &old).is_err());
    let mut ready = matching.clone();
    ready["tools"]["AppImage runtime"] = true.into();
    for skip in [ready, serde_json::json!({"tools": {}})] {
        assert!(manager.appimage_runtime(&cache, &skip).unwrap().is_none());
    }
    manager.tick();
    assert!(manager.views().is_empty());
    assert!(requests.0.lock().unwrap().is_empty());
    assert!(!cache.exists());
}

#[test]
fn only_explicit_loader_consent_can_queue_the_pinned_asset() {
    let root = tempfile::tempdir().unwrap();
    let cache = root.path().join("cache");
    let requests = Arc::new(Requests::default());
    let mut manager = Manager::new(None, None, requests.clone());
    let offer = manager
        .appimage_runtime(&cache, &probe(&cache))
        .unwrap()
        .unwrap();
    let arch = std::env::consts::ARCH;
    let tag = "toolchain-appimage-runtime-v0.0.0";
    let url =
        format!("https://github.com/USA-RedDragon/relift/releases/download/{tag}/runtime-{arch}");
    let dest = cache.join("sdk/appimage-runtime").join(tag).join(arch);
    assert_eq!(offer.url(), url);
    assert_eq!(offer.destination(), dest);
    assert_eq!(offer.sha256().len(), 64);
    drop(offer); // Declined. Other selections must not imply consent either.
    manager.selection.toolchain = true;
    assert_eq!(manager.download_selected(), 0);
    assert_eq!(manager.download_cli_only(), 0);
    manager.tick();
    assert!(manager.views().is_empty());
    assert!(requests.0.lock().unwrap().is_empty());
    assert!(!cache.exists());

    let accepted = manager
        .appimage_runtime(&cache, &probe(&cache))
        .unwrap()
        .unwrap();
    let id = manager
        .download_appimage_runtime(accepted, &probe(&cache))
        .expect("explicit consent queues the loader");
    assert_eq!(manager.views()[0].size, Some(PINNED_BYTES));
    settle(&mut manager);
    let views = manager.views();
    assert_eq!(views.len(), 1);
    assert_eq!(views[0].id, id);
    assert!(
        matches!(&views[0].state, DownloadState::Failed(reason) if reason.contains("checksum"))
    );
    assert_eq!(*requests.0.lock().unwrap(), [url]);
    assert!(!dest.exists());
    assert!(!dest.with_extension("part").exists());
}

fn settle(manager: &mut Manager) {
    let deadline = Instant::now() + Duration::from_secs(5);
    while manager.queue().unfinished() != 0 {
        assert!(Instant::now() < deadline);
        manager.tick();
        std::thread::yield_now();
    }
}

#[test]
#[ignore = "set RELIFT_TEST_APPIMAGE_RUNTIME to the pinned runtime for this host"]
fn a_verified_loader_suppresses_current_legacy_and_stale_downloads() {
    struct Local;
    impl Transport for Local {
        fn open(&self, _: &str, start: u64) -> Result<Box<dyn Read + Send>, String> {
            assert_eq!(start, 0);
            let path = std::env::var_os("RELIFT_TEST_APPIMAGE_RUNTIME").unwrap();
            Ok(Box::new(std::fs::File::open(path).unwrap()))
        }
    }
    let root = tempfile::tempdir().unwrap();
    let cache = root.path();
    let mut manager = Manager::new(None, None, Arc::new(Local));
    let stale = manager
        .appimage_runtime(cache, &probe(cache))
        .unwrap()
        .unwrap();
    let accepted = manager
        .appimage_runtime(cache, &probe(cache))
        .unwrap()
        .unwrap();
    let dest = accepted.destination().to_owned();
    manager
        .download_appimage_runtime(accepted, &probe(cache))
        .unwrap();
    settle(&mut manager);
    assert_eq!(manager.views()[0].state, DownloadState::Done);
    assert!(manager
        .appimage_runtime(cache, &probe(cache))
        .unwrap()
        .is_none());
    assert!(manager
        .download_appimage_runtime(stale, &probe(cache))
        .is_none());
    let legacy = cache.join("sdk/appimage-runtime/toolchain-appimage-runtime-20251108-r2");
    std::fs::create_dir_all(&legacy).unwrap();
    std::fs::rename(dest, legacy.join(std::env::consts::ARCH)).unwrap();
    assert!(manager
        .appimage_runtime(cache, &probe(cache))
        .unwrap()
        .is_none());
    assert_eq!(manager.views().len(), 1);
}
