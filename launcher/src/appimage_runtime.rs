//! A separate, one-shot offer for the raw AppImage loader. Consent to a CLI,
//! guest runtime, or browser toolchain never includes this file.
use crate::downloads::{DownloadId, Item};
use crate::Manager;
use std::path::{Path, PathBuf};

mod check;
#[cfg(test)]
mod tests;
pub use check::AppImageCheck;

/// The exact asset the user may accept. Dropping the offer declines it.
pub struct AppImageRuntime {
    pin: serde_json::Value,
    url: String,
    destination: PathBuf,
    legacy: PathBuf,
    sha256: &'static str,
}

impl AppImageRuntime {
    fn cached(&self) -> bool {
        [&self.destination, &self.legacy].into_iter().any(|file| {
            file.is_file()
                && crate::downloads::sha256_of(file).is_ok_and(|hash| hash == self.sha256)
        })
    }

    pub fn url(&self) -> &str {
        &self.url
    }

    pub fn destination(&self) -> &Path {
        &self.destination
    }

    pub fn sha256(&self) -> &str {
        self.sha256
    }
}

impl Manager {
    /// Pass the trusted cache root and the selected CLI's successful, unmodified
    /// `settings --resources` response. Discard offers when the CLI or settings change.
    pub fn appimage_runtime(
        &self,
        cache: &Path,
        resources: &serde_json::Value,
    ) -> Result<Option<AppImageRuntime>, String> {
        if resources["tools"]["AppImage runtime"] != false {
            return Ok(None);
        }
        if !cache.is_absolute() {
            return Err("Choose an absolute cache directory.".into());
        }
        let arch = std::env::consts::ARCH;
        let asset = match arch {
            "x86_64" => "runtime-x86_64",
            "aarch64" => "runtime-aarch64",
            _ => return Err(format!("No AppImage runtime is pinned for {arch}.")),
        };
        let pins = include_str!("../../scripts/toolchain/appimage-runtime/SHA256SUMS");
        let mut hashes = pins.lines().filter_map(|line| {
            let (digest, name) = line.split_once("  ")?;
            (name == asset).then_some(digest)
        });
        let sha256 = hashes
            .next()
            .filter(|hash| {
                hash.len() == 64
                    && hash.bytes().all(|c| c.is_ascii_hexdigit())
                    && hashes.next().is_none()
            })
            .ok_or("Missing or invalid AppImage runtime checksum.")?;
        let manifest: serde_json::Value = serde_json::from_str(include_str!(
            "../../relift/licenses/appimage-runtime/manifest.json"
        ))
        .map_err(|e| e.to_string())?;
        let tag = manifest["release_tag"]
            .as_str()
            .ok_or("Missing AppImage runtime tag.")?;
        let legacy = manifest["upstream_revision"]
            .as_str()
            .ok_or("Missing legacy AppImage runtime tag.")?;
        // A CLI can ship independently. Its probe is a compatibility check,
        // never the authority for download URLs, hashes or writable paths.
        let pin = &resources["appimage_runtime"];
        if pin["tag"] != tag
            || pin["legacy_tag"] != legacy
            || pin["arch"] != arch
            || pin["sha256"] != sha256
            || pin["cache"].as_str().map(Path::new) != Some(cache)
        {
            return Err("Cannot confirm matching AppImage runtime pins and cache. Check the launcher and CLI versions and cache directory, or select Executable only.".into());
        }
        let root = cache.join("sdk/appimage-runtime");
        let offer = AppImageRuntime {
            pin: pin.clone(),
            url: format!("https://github.com/USA-RedDragon/relift/releases/download/{tag}/{asset}"),
            destination: root.join(tag).join(arch),
            legacy: root.join(legacy).join(arch),
            sha256,
        };
        Ok((!offer.cached()).then_some(offer))
    }

    /// Only call for explicit acceptance of this offer. Activity verifies and
    /// publishes the raw file; re-run CLI preflight after DownloadState::Done.
    /// Supply a fresh preflight: the CLI or cache may have changed while the offer was open.
    pub fn download_appimage_runtime(
        &mut self,
        accepted: AppImageRuntime,
        resources: &serde_json::Value,
    ) -> Option<DownloadId> {
        if resources["tools"]["AppImage runtime"] != false
            || resources["appimage_runtime"] != accepted.pin
            || accepted.cached()
        {
            return None;
        }
        Some(self.queue().add(Item {
            name: "AppImage runtime".into(),
            url: accepted.url,
            dest: accepted.destination,
            sha256: Some(accepted.sha256.into()),
            mirrors: Vec::new(),
            // Measured on the SHA256SUMS-verified raw assets, not the HTTP
            // body length (which may describe only a resumed range). A new
            // pin gets no estimate until its file has been measured.
            size: match accepted.sha256 {
                "27de42f49517cf820cd32912a8768f503ad3a51b74f3bb3c35fee225a6a2efac" => Some(539_408),
                "94c50710f25ad0a00597ccfa345f1f81ab033bb93d96c3f8d65a358144a25f28" => Some(633_664),
                _ => None,
            },
        }))
    }
}
