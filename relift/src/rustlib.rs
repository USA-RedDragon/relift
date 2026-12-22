use std::path::{Path, PathBuf};

use sha2::{Digest, Sha256};

use crate::import::BoxError;

#[derive(Debug)]
pub struct MissingArchive(pub String);

impl std::fmt::Display for MissingArchive {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(
            f,
            "Missing {}; approve its download in the launcher",
            self.0
        )
    }
}

impl std::error::Error for MissingArchive {}

const TARGET: &str = "x86_64-unknown-linux-gnu";
const SCREENFX_TARGETS: [&str; 8] = [
    TARGET,
    "aarch64-unknown-linux-gnu",
    "x86_64-pc-windows-gnullvm",
    "aarch64-pc-windows-gnullvm",
    "x86_64-apple-darwin",
    "aarch64-apple-darwin",
    "aarch64-linux-android",
    "aarch64-apple-ios",
];
const SCREENFX_SLUG: &str = "rustlib-screenfx";
const SCREENFX_PIN: &str = include_str!("../../gpus/screenfx/RELEASE");
const SCREENFX: Managed<'static> = Managed {
    env: "RELIFT_SCREENFX_COMPONENT",
    alternate: None,
    slug: SCREENFX_SLUG,
    name: "librelift_screenfx.a",
    features: &[],
};

#[derive(serde::Deserialize)]
#[serde(deny_unknown_fields)]
struct Component {
    relift_tag: String,
    target: String,
    features: Vec<String>,
    archive: PathBuf,
    sha256: String,
}

pub(crate) struct Managed<'a> {
    pub(crate) env: &'static str,
    pub(crate) alternate: Option<&'static str>,
    pub(crate) slug: &'a str,
    pub(crate) name: &'static str,
    pub(crate) features: &'a [&'a str],
}

fn sha256(bytes: &[u8]) -> String {
    Sha256::digest(bytes)
        .iter()
        .map(|b| format!("{b:02x}"))
        .collect()
}

impl Managed<'_> {
    pub(crate) fn library(
        &self,
        root: &Path,
        target: Option<&str>,
    ) -> Result<Option<PathBuf>, BoxError> {
        let (env, value) = match std::env::var(self.env) {
            Err(std::env::VarError::NotPresent) if self.alternate.is_some() => {
                let alternate = self.alternate.unwrap_or(self.env);
                (alternate, std::env::var(alternate))
            }
            value => (self.env, value),
        };
        let handoff = match value {
            Ok(handoff) => handoff,
            Err(std::env::VarError::NotPresent) => {
                if std::env::var_os("RELIFT_RUSTLIB_MANAGED").is_some() {
                    return Err(MissingArchive(self.slug.to_owned()).into());
                }
                return Ok(None);
            }
            Err(_) => return Err(format!("{env}: expected UTF-8 JSON").into()),
        };
        self.resolve(root, target.unwrap_or(env!("RELIFT_TARGET")), &handoff)
            .map(Some)
            .map_err(|err| format!("{env}: {err}").into())
    }

    fn resolve(&self, root: &Path, target: &str, handoff: &str) -> Result<PathBuf, BoxError> {
        let component: Component =
            serde_json::from_str(handoff).map_err(|err| format!("invalid JSON handoff: {err}"))?;
        let tag = if self.slug == SCREENFX_SLUG {
            format!("toolchain-{SCREENFX_SLUG}-v{}", SCREENFX_PIN.trim())
        } else if crate::cli::VERSION == "dev" {
            "dev".to_owned()
        } else {
            format!("cli-v{}", crate::cli::VERSION)
        };
        if component.relift_tag != tag {
            return Err(format!("relift_tag must match the release pin ({tag})").into());
        }
        if component.target != target {
            return Err(format!("target must match the link target ({target})").into());
        }
        let supported = if self.slug == SCREENFX_SLUG {
            SCREENFX_TARGETS.contains(&target)
        } else {
            target == TARGET
        };
        if !supported {
            return Err(format!("prebuilt {} is not supported for {target}", self.slug).into());
        }
        if component.features != self.features {
            let features = if self.features.is_empty() {
                "be empty".to_string()
            } else {
                format!("be exactly {:?}", self.features)
            };
            return Err(format!("features must {features} for {}", self.slug).into());
        }
        if !component.archive.is_absolute()
            || component.archive.file_name() != Some(self.name.as_ref())
        {
            return Err(format!("archive must be an absolute path to {}", self.name).into());
        }
        if component.sha256.len() != 64 || !component.sha256.bytes().all(|b| b.is_ascii_hexdigit())
        {
            return Err("sha256 must contain exactly 64 hexadecimal digits".into());
        }
        let meta = component.archive.symlink_metadata()?;
        if !meta.is_file() {
            return Err("archive must be a regular file".into());
        }
        if self.slug == SCREENFX_SLUG && !(8..=128 * 1024 * 1024).contains(&meta.len()) {
            return Err("ScreenFX archive size is out of range".into());
        }
        let bytes = std::fs::read(&component.archive)?;
        let digest = sha256(&bytes);
        if !digest.eq_ignore_ascii_case(&component.sha256) {
            return Err("archive SHA-256 does not match the selected pin".into());
        }
        if !bytes.starts_with(b"!<arch>\n") {
            return Err("archive must be a self-contained static library".into());
        }
        let archive_dir = root.join(digest);
        let lib = archive_dir.join(self.name);
        std::fs::create_dir_all(&archive_dir)?;
        relift_cache::write_if_changed(&lib, &bytes)?;
        Ok(lib)
    }
}

pub(crate) fn screenfx(
    root: &Path,
    target: Option<&str>,
) -> Result<Option<crate::runtime_link::ScreenFx>, BoxError> {
    let target = target.unwrap_or(env!("RELIFT_TARGET"));
    if !SCREENFX_TARGETS.contains(&target) {
        return Ok(None);
    }
    let handoff = match std::env::var(SCREENFX.env) {
        Ok(value) => value,
        Err(std::env::VarError::NotPresent) => return Ok(None),
        Err(_) => return Err(format!("{}: expected UTF-8 JSON", SCREENFX.env).into()),
    };
    screenfx_input(root, target, &handoff).map(Some)
}

fn screenfx_input(
    root: &Path,
    target: &str,
    handoff: &str,
) -> Result<crate::runtime_link::ScreenFx, BoxError> {
    let root = root.join("screenfx-prebuilt").join(target);
    let lib = SCREENFX.resolve(&root, target, handoff)?;
    let include = header(
        &root,
        "rlsfx.h",
        include_bytes!("../../gpus/screenfx/include/rlsfx.h"),
    )?;
    let libs: &[&str] = match target {
        "aarch64-linux-android" => &[
            "-lc++_static",
            "-lc++abi",
            "-lunwind",
            "-llog",
            "-ldl",
            "-lm",
        ],
        "aarch64-apple-ios" | "aarch64-apple-darwin" | "x86_64-apple-darwin" => &[
            "-lc++",
            "-framework",
            "Security",
            "-framework",
            "CoreFoundation",
        ],
        "aarch64-pc-windows-gnullvm" | "x86_64-pc-windows-gnullvm" => &[
            "-lc++",
            "-lunwind",
            "-lws2_32",
            "-luserenv",
            "-lbcrypt",
            "-lntdll",
            "-lole32",
            crate::xlate::WINDOWS_SYNCH_LIB,
        ],
        _ => &["-lc++", "-lunwind", "-ldl", "-lm", "-lpthread"],
    };
    let libs = libs.iter().map(|lib| (*lib).to_owned()).collect();
    Ok(crate::runtime_link::ScreenFx { lib, include, libs })
}

pub(crate) fn header(root: &Path, name: &str, bytes: &[u8]) -> Result<PathBuf, BoxError> {
    let include = root.join("include").join(sha256(bytes));
    std::fs::create_dir_all(&include)?;
    relift_cache::write_if_changed(&include.join(name), bytes)?;
    Ok(include)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn screenfx_receipts_are_bound_to_the_link_target() {
        let root = std::env::temp_dir().join(format!("screenfx-target-{}", std::process::id()));
        std::fs::create_dir(&root).unwrap();
        let archive = root.join(SCREENFX.name);
        let bytes = b"!<arch>\n";
        relift_cache::write_if_changed(&archive, bytes).unwrap();
        let mut handoff = serde_json::json!({
            "relift_tag": format!("toolchain-{SCREENFX_SLUG}-v{}", SCREENFX_PIN.trim()),
            "features": [],
            "archive": archive,
            "sha256": sha256(bytes),
        });
        let targets = [
            "aarch64-linux-android",
            "aarch64-apple-ios",
            "aarch64-apple-darwin",
            "x86_64-apple-darwin",
            "aarch64-pc-windows-gnullvm",
            "x86_64-pc-windows-gnullvm",
            "aarch64-unknown-linux-gnu",
            "x86_64-unknown-linux-gnu",
        ];
        let cache = root.join("cache");
        let accepted = targets.map(|target| {
            handoff["target"] = target.into();
            SCREENFX
                .resolve(&cache, target, &handoff.to_string())
                .is_ok()
        });
        let rejects_wrong = SCREENFX
            .resolve(&cache, targets[0], &handoff.to_string())
            .is_err();
        handoff["target"] = "aarch64-apple-ios-sim".into();
        let rejects_sim = SCREENFX
            .resolve(&cache, "aarch64-apple-ios-sim", &handoff.to_string())
            .is_err();
        std::fs::remove_dir_all(&root).unwrap();
        assert_eq!(accepted, [true; 8]);
        assert!(rejects_wrong && rejects_sim);
    }

    #[test]
    fn screenfx_receipt_pins_the_component_not_the_cli() {
        struct Scratch(PathBuf);
        impl Drop for Scratch {
            fn drop(&mut self) {
                let _ = std::fs::remove_dir_all(&self.0);
            }
        }
        let root =
            Scratch(std::env::temp_dir().join(format!("screenfx-receipt-{}", std::process::id())));
        std::fs::create_dir(&root.0).unwrap();
        let bytes = b"!<arch>\n";
        let archive = root.0.join(SCREENFX.name);
        relift_cache::write_if_changed(&archive, bytes).unwrap();
        let mut handoff = serde_json::json!({
            "relift_tag": format!("toolchain-{SCREENFX_SLUG}-v{}", SCREENFX_PIN.trim()),
            "target": TARGET,
            "features": [],
            "archive": archive,
            "sha256": sha256(bytes),
        });
        let cache = root.0.join("cache");
        let native = screenfx_input(&cache, TARGET, &handoff.to_string()).unwrap();
        assert_eq!(std::fs::read(&native.lib).unwrap(), bytes);
        assert_eq!(
            std::fs::read(native.include.join("rlsfx.h")).unwrap(),
            include_bytes!("../../gpus/screenfx/include/rlsfx.h")
        );
        assert!(native.libs.contains(&"-lc++".to_string()));
        for wrong in ["cli-v0.1.0", "toolchain-rustlib-screenfx-v9.0.0"] {
            handoff["relift_tag"] = wrong.into();
            assert!(screenfx_input(&cache, TARGET, &handoff.to_string()).is_err());
        }
        handoff["relift_tag"] =
            format!("toolchain-{SCREENFX_SLUG}-v{}", SCREENFX_PIN.trim()).into();
        handoff["sha256"] = "ab".repeat(32).into();
        assert!(screenfx_input(&cache, TARGET, &handoff.to_string()).is_err());
    }
}
