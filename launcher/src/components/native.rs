use super::{version_key, Kind, Record, NASM_HOSTS, NASM_VERSION, RECORD};
use std::collections::BTreeMap;
use std::path::{Path, PathBuf};
use std::sync::LazyLock;

#[derive(serde::Deserialize)]
struct UpstreamPins {
    version: String,
    hosts: BTreeMap<String, UpstreamPin>,
}

#[derive(serde::Deserialize)]
struct UpstreamPin {
    url: String,
    sha256: String,
}

static PINS: LazyLock<BTreeMap<String, UpstreamPins>> = LazyLock::new(|| {
    serde_json::from_str(include_str!("../../../scripts/ci/native-tool-pins.json"))
        .expect("valid build tool pins")
});

pub(super) const PROFDATA_BINARY: &str = "llvm-profdata";
pub(super) const PROFDATA_RUNTIME: &str = "libclang_rt.profile.a";

pub(super) fn zig_binary(host: &str) -> &'static str {
    if host.starts_with("windows-") {
        "zig.exe"
    } else {
        "zig"
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) enum Tool {
    Xlate,
    Flipper,
    RtcodeArm64,
    RtcodeX86,
    ScreenFx,
    Zig,
    Ninja,
    AppImage,
    Nasm,
    Profdata,
}

pub(crate) const SCREENFX_HOSTS: [(&str, &str); 8] = [
    ("linux-x64", "x86_64-unknown-linux-gnu"),
    ("linux-arm64", "aarch64-unknown-linux-gnu"),
    ("windows-x64", "x86_64-pc-windows-gnullvm"),
    ("windows-arm64", "aarch64-pc-windows-gnullvm"),
    ("macos-x64", "x86_64-apple-darwin"),
    ("macos-arm64", "aarch64-apple-darwin"),
    ("android-arm64", "aarch64-linux-android"),
    ("ios-arm64", "aarch64-apple-ios"),
];

impl Tool {
    pub(crate) const ALL: [Self; 5] = [
        Self::Zig,
        Self::Ninja,
        Self::AppImage,
        Self::Nasm,
        Self::Profdata,
    ];
    pub(crate) const RUST_LIBS: [Self; 4] = [
        Self::Xlate,
        Self::Flipper,
        Self::RtcodeArm64,
        Self::RtcodeX86,
    ];

    pub(crate) fn rust_archive(self) -> Option<(&'static str, &'static [&'static str])> {
        match self {
            Self::Xlate => Some(("librelift_gpu_xlate.a", &[])),
            Self::Flipper => Some(("librelift_gpu_flipperc.a", &["std"])),
            Self::RtcodeArm64 => Some(("librelift_rtcode_ffi.a", &["arm64"])),
            Self::RtcodeX86 => Some(("librelift_rtcode_ffi.a", &["x86"])),
            Self::ScreenFx => Some(("librelift_screenfx.a", &[])),
            _ => None,
        }
    }

    pub(crate) fn slug(self) -> &'static str {
        match self {
            Self::Xlate => "rustlib-xlate",
            Self::Flipper => "rustlib-flipper",
            Self::RtcodeArm64 => "rustlib-rtcode-arm64",
            Self::RtcodeX86 => "rustlib-rtcode-x86",
            Self::ScreenFx => "rustlib-screenfx",
            Self::Zig => "zig",
            Self::Ninja => "ninja",
            Self::AppImage => "appimagetool",
            Self::Nasm => "nasm",
            Self::Profdata => "profdata",
        }
    }

    pub(crate) fn label(self) -> &'static str {
        match self {
            Self::Xlate => "Shader translator library",
            Self::Flipper => "Flipper library",
            Self::RtcodeArm64 => "ARM64 run-time code library",
            Self::RtcodeX86 => "x86 run-time code library",
            Self::ScreenFx => "ScreenFX",
            Self::Zig => "Zig",
            Self::Ninja => "Ninja",
            Self::AppImage => "appimagetool",
            Self::Nasm => "NASM",
            Self::Profdata => "llvm-profdata",
        }
    }

    pub(crate) fn variable(self) -> &'static str {
        match self {
            Self::Xlate => "RELIFT_XLATE_COMPONENT",
            Self::Flipper => "RELIFT_FLIPPER_COMPONENT",
            Self::RtcodeArm64 => "RELIFT_RTCODE_ARM64_COMPONENT",
            Self::RtcodeX86 => "RELIFT_RTCODE_X86_COMPONENT",
            Self::ScreenFx => "RELIFT_SCREENFX_COMPONENT",
            Self::Zig => "RELIFT_ZIG",
            Self::Ninja => "RELIFT_NINJA",
            Self::AppImage => "RELIFT_APPIMAGETOOL",
            Self::Nasm => "RELIFT_NASM",
            Self::Profdata => "RELIFT_LLVM_PROFDATA",
        }
    }

    pub(crate) fn from_slug(slug: &str) -> Option<Self> {
        Self::ALL
            .into_iter()
            .chain(Self::RUST_LIBS)
            .chain([Self::ScreenFx])
            .find(|tool| tool.slug() == slug)
    }

    pub(crate) fn for_row(row: &str) -> Option<Self> {
        match row {
            "C compiler" | "Zig" => Some(Self::Zig),
            "Ninja" => Some(Self::Ninja),
            "AppImage tool" => Some(Self::AppImage),
            "NASM" => Some(Self::Nasm),
            "llvm-profdata" => Some(Self::Profdata),
            "ScreenFX" => Some(Self::ScreenFx),
            _ => Self::RUST_LIBS.into_iter().find(|tool| tool.label() == row),
        }
    }

    pub(crate) fn accepts_version(self, version: &str) -> bool {
        match self {
            Self::Nasm => version == NASM_VERSION,
            Self::ScreenFx => version == include_str!("../../../gpus/screenfx/RELEASE").trim(),
            Self::AppImage | Self::Profdata => PINS
                .get(self.slug())
                .is_some_and(|pins| version == pins.version),
            _ => true,
        }
    }

    pub(crate) fn hosts(self) -> impl Iterator<Item = &'static str> {
        let legacy = if self != Self::ScreenFx && self.rust_archive().is_some() {
            &["linux-x64"][..]
        } else if self == Self::Nasm {
            NASM_HOSTS.as_slice()
        } else {
            &[]
        };
        let pinned = PINS.get(self.slug()).filter(|_| self != Self::Nasm);
        legacy
            .iter()
            .copied()
            .chain(
                SCREENFX_HOSTS
                    .into_iter()
                    .filter_map(move |(host, _)| (self == Self::ScreenFx).then_some(host)),
            )
            .chain(pinned.into_iter().flat_map(|pins| {
                pins.hosts.iter().filter_map(|(host, pin)| {
                    (pin.url.starts_with("https://")
                        && pin.sha256.len() == 64
                        && pin.sha256.bytes().all(|byte| byte.is_ascii_hexdigit()))
                    .then_some(host.as_str())
                })
            }))
    }

    pub(crate) fn supports_host(self, host: &str) -> bool {
        self.hosts().any(|pinned| pinned == host)
    }

    pub(crate) fn limit(self) -> u64 {
        (match self {
            Self::Zig => 256,
            Self::Ninja => 8,
            Self::AppImage | Self::Nasm | Self::Profdata => 64,
            Self::Xlate | Self::Flipper | Self::RtcodeArm64 | Self::RtcodeX86 | Self::ScreenFx => {
                128
            }
        }) * 1024
            * 1024
    }

    pub(crate) fn asset(self, host: &str) -> Option<String> {
        self.supports_host(host).then_some(())?;
        if self.rust_archive().is_some() {
            return Some(format!("toolchain-{}-{host}.tar.zst", self.slug()));
        }
        let suffix = match self {
            Self::Zig => ".tar.zst",
            Self::AppImage => ".AppImage",
            _ if self.carries_profile_runtime(host) => ".tar.gz",
            _ if host.starts_with("windows-") => ".exe",
            _ => "",
        };
        Some(format!("{}-{host}{suffix}", self.slug()))
    }

    pub(super) fn carries_profile_runtime(self, host: &str) -> bool {
        self == Self::Profdata && host == "linux-x64"
    }

    pub(crate) fn id(self, host: &str) -> String {
        format!("toolchain-{}-{host}", self.slug())
    }

    pub(crate) fn from_id(id: &str) -> Option<(Self, &str)> {
        let id = id.strip_prefix("toolchain-")?;
        Self::ALL
            .into_iter()
            .chain(Self::RUST_LIBS)
            .chain([Self::ScreenFx])
            .find_map(|tool| Some((tool, id.strip_prefix(tool.slug())?.strip_prefix('-')?)))
    }

    pub(crate) fn installed(self, root: &Path, host: &str) -> Option<PathBuf> {
        if self.rust_archive().is_some() {
            return None;
        }
        let base = root.join(self.id(host));
        if !self.supports_host(host) || !base.symlink_metadata().ok()?.is_dir() {
            return None;
        }
        let version = std::fs::read_dir(&base)
            .ok()?
            .flatten()
            .filter(|e| e.file_type().is_ok_and(|t| t.is_dir()))
            .filter_map(|e| e.file_name().into_string().ok())
            .filter(|v| self.accepts_version(v))
            .filter_map(|v| Some((version_key(&v)?, v)))
            .max()?
            .1;
        self.verified(&base.join(version), host)
    }

    pub(crate) fn archive_receipt(
        self,
        root: &Path,
        host: &str,
        version: &str,
    ) -> Option<(PathBuf, String)> {
        if self == Self::ScreenFx {
            return None;
        }
        self.rust_archive()?;
        semver::Version::parse(version).ok()?;
        let (path, record) = self.verified_record(&root.join(self.id(host)).join(version), host)?;
        Some((path, record.payload?))
    }

    pub(crate) fn receipt_env(
        self,
        root: &Path,
        host: &str,
        version: &str,
    ) -> Option<(&'static str, std::ffi::OsString)> {
        let (_, features) = self.rust_archive()?;
        let (archive, sha256) = self.archive_receipt(root, host, version)?;
        let value = serde_json::json!({
            "relift_tag": format!("cli-v{version}"),
            "target": super::RUST_LIB_TARGET,
            "features": features,
            "archive": archive.to_str()?,
            "sha256": sha256,
        });
        Some((self.variable(), value.to_string().into()))
    }

    pub(super) fn verified(self, dir: &Path, host: &str) -> Option<PathBuf> {
        self.verified_record(dir, host).map(|(path, _)| path)
    }

    fn verified_record(self, dir: &Path, host: &str) -> Option<(PathBuf, Record)> {
        let asset = self.asset(host)?;
        if !dir.parent()?.symlink_metadata().ok()?.is_dir()
            || !dir.symlink_metadata().ok()?.is_dir()
        {
            return None;
        }
        let binary = if self.carries_profile_runtime(host) {
            let runtime = dir.join(PROFDATA_RUNTIME).symlink_metadata().ok()?;
            if !runtime.is_file() || runtime.len() == 0 {
                return None;
            }
            dir.join(PROFDATA_BINARY)
        } else if self == Self::Zig {
            dir.join(zig_binary(host))
        } else if let Some((archive, _)) = self.rust_archive() {
            dir.join(archive)
        } else {
            dir.join(asset)
        };
        let receipt = dir.join(RECORD);
        if !binary.symlink_metadata().ok()?.is_file() || !receipt.symlink_metadata().ok()?.is_file()
        {
            return None;
        }
        let record: Record = serde_json::from_slice(&std::fs::read(receipt).ok()?).ok()?;
        if record.kind != Kind::Toolchain || record.size == 0 {
            return None;
        }
        if self == Self::Nasm {
            let digest = dir.join(super::NASM_DIGEST);
            if !digest.symlink_metadata().ok()?.is_file()
                || binary.metadata().ok()?.len() != record.size
                || crate::downloads::sha256_of(&binary).ok()?
                    != std::fs::read_to_string(digest).ok()?
            {
                return None;
            }
        } else if self.rust_archive().is_some() {
            if record.payload.as_ref()? != &crate::downloads::sha256_of(&binary).ok()? {
                return None;
            }
        } else if record.payload.as_ref()? != &payload(dir).ok()? {
            return None;
        }
        Some((std::path::absolute(binary).ok()?, record))
    }
}

pub(super) fn payload(dir: &Path) -> std::io::Result<String> {
    use sha2::{Digest, Sha256};
    use std::io::Error;
    let mut pending = vec![dir.to_path_buf()];
    let mut hash = Sha256::new();
    let mut count = 0;
    let mut size = 0;
    while let Some(parent) = pending.pop() {
        let mut files = Vec::new();
        for entry in std::fs::read_dir(&parent)? {
            count += 1;
            if count > 50000 {
                return Err(Error::other("Too many tool files"));
            }
            files.push(entry?.path());
        }
        files.sort();
        for path in files {
            let name = path.strip_prefix(dir).map_err(Error::other)?;
            if name == Path::new(RECORD) {
                continue;
            }
            let meta = path.symlink_metadata()?;
            if meta.is_dir() {
                pending.push(path);
            } else if meta.is_file() && meta.len() <= 512 * 1024 * 1024 {
                size += meta.len();
                if size > 1024 * 1024 * 1024 {
                    return Err(Error::other("Tool files exceed the size limit"));
                }
                hash.update(name.as_os_str().as_encoded_bytes());
                hash.update([0]);
                hash.update(crate::downloads::sha256_of(&path)?);
            } else {
                return Err(Error::other("Invalid tool file"));
            }
        }
    }
    Ok(hash.finalize().iter().map(|b| format!("{b:02x}")).collect())
}

#[cfg(test)]
mod tests {
    #[test]
    fn appimagetool_requires_the_reviewed_version() {
        let tool = super::Tool::AppImage;
        assert!(tool.accepts_version(&super::PINS[tool.slug()].version));
        assert!(!tool.accepts_version("999.0.0"));
    }

    #[test]
    fn profdata_requires_a_pinned_host_and_version() {
        let tool = super::Tool::for_row("llvm-profdata").expect("profdata build-tool row");
        assert_eq!(tool.variable(), "RELIFT_LLVM_PROFDATA");
        assert_eq!(
            tool.asset("linux-x64").as_deref(),
            Some("profdata-linux-x64.tar.gz")
        );
        assert_eq!(
            tool.asset("windows-arm64").as_deref(),
            Some("profdata-windows-arm64.exe")
        );
        assert_eq!(tool.asset("macos-x64"), None);
        assert!(!tool.accepts_version("21.1.9"));
    }

    #[test]
    fn profdata_install_requires_and_verifies_both_files() {
        use super::super::{install, Component, Kind};
        use std::sync::atomic::AtomicBool;

        let root = tempfile::tempdir().unwrap();
        let tool = super::Tool::Profdata;
        let host = "linux-x64";
        let base = root.path().join(tool.id(host));
        std::fs::create_dir(&base).unwrap();
        let dest = base.join("21.1.8");
        let part = root.path().join("download");
        let publish = |names: &[&str]| {
            let encoder = flate2::write::GzEncoder::new(Vec::new(), flate2::Compression::fast());
            let mut archive = tar::Builder::new(encoder);
            for name in names {
                let mut header = tar::Header::new_ustar();
                header.set_size(7);
                header.set_mode(0o644);
                archive
                    .append_data(&mut header, name, &b"fixture"[..])
                    .unwrap();
            }
            let bytes = archive.into_inner().unwrap().finish().unwrap();
            let size = bytes.len() as u64;
            crate::fixture_file(&part, bytes).unwrap();
            let component = Component {
                kind: Kind::Toolchain,
                guest: Some("profdata".into()),
                rustlib: None,
                host: host.into(),
                version: "21.1.8".into(),
                url: "https://example.invalid/profdata-linux-x64.tar.gz".into(),
                size,
                sha256: None,
                notice: None,
                guest_label: None,
                host_label: None,
                abi: None,
                mirrors: Vec::new(),
            };
            install::publish(
                &component,
                &part,
                &dest,
                Some(b"license"),
                &AtomicBool::new(false),
            )
        };
        assert!(publish(&["llvm-profdata"]).is_err());
        assert!(!dest.exists());
        assert!(publish(&["llvm-profdata", "libclang_rt.profile.a", "other"]).is_err());
        assert!(!dest.exists());
        assert!(publish(&["llvm-profdata", "llvm-profdata"]).is_err());
        assert!(!dest.exists());
        publish(&["llvm-profdata", "libclang_rt.profile.a"]).unwrap();
        assert_eq!(
            tool.installed(root.path(), host),
            Some(dest.join("llvm-profdata"))
        );
        let runtime = dest.join("libclang_rt.profile.a");
        assert_eq!(std::fs::read(&runtime).unwrap(), b"fixture");
        crate::fixture_file(&runtime, b"changed").unwrap();
        assert!(tool.installed(root.path(), host).is_none());
    }
}
