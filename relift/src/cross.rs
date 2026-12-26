//! The host targets a build can name besides this host: Android and iOS.

use std::path::Path;

use crate::import::BoxError;
use crate::runtime_link::Extras;
use crate::settings::Settings;
use crate::{android, ios};
use relift_guest::Entry;

/// A target other than this host.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Target {
    Android(android::Target),
    Ios(ios::Target),
}

/// Cross targets selectable on this host, from the tables used by [`target`].
pub(crate) fn selectable() -> impl Iterator<Item = Target> {
    let android = android::TARGETS.into_iter().map(Target::Android);
    let ios = ios::TARGETS
        .into_iter()
        .filter(|_| cfg!(target_os = "macos"))
        .map(Target::Ios);
    android.chain(ios)
}

/// The target named `name`: `None` for `host`.
///
/// # Errors
///
/// A name no target has.
pub fn target(name: &str) -> Result<Option<Target>, BoxError> {
    if name == "host" {
        return Ok(None);
    }
    if let Some(t) = android::target(name) {
        return Ok(Some(Target::Android(t)));
    }
    if let Some(t) =
        ios::target(name).or_else(|| ios::MAC_TARGETS.into_iter().find(|t| t.name == name))
    {
        return Ok(Some(Target::Ios(t)));
    }
    Err(format!(
        "target {name}: unknown; try host, macos-arm64, macos-x64, android-arm64, android-x64, ios-arm64 or ios-sim-arm64"
    )
    .into())
}

/// The system libraries and link flags of an Android program: a shared
/// library for the app, 16 KiB page ready, with its relative relocations
/// packed (RELR, in the Android tags API 28 and newer read), which keeps a
/// lifted program's millions of code map pointers from taking 24 bytes each.
/// Symbols bind inside the library, so the lifted code's calls into the
/// runtime are direct branches rather than calls through the PLT.
const ANDROID_LIBS: [&str; 8] = [
    "-lm",
    "-ldl",
    "-shared",
    "-Wl,-z,max-page-size=16384",
    "-Wl,--no-undefined",
    "-Wl,-Bsymbolic",
    "-Wl,--pack-dyn-relocs=relr",
    "-Wl,--use-android-relr-tags",
];

/// The tools, libraries and signing of one target, found.
pub enum Build {
    Android(Box<android::AndroidBuild>),
    Ios(Box<ios::IosBuild>),
}

impl Build {
    /// Finds what `t` needs for a guest that reserves `reservation` bytes
    /// of address space at start, or says what is missing.
    ///
    /// # Errors
    ///
    /// As [`android::AndroidBuild::prepare`], [`ios::IosBuild::prepare`]
    /// and [`ios::IosBuild::for_reservation`].
    pub fn prepare(
        settings: &Settings,
        t: Target,
        name: &str,
        reservation: u64,
    ) -> Result<Self, BoxError> {
        Ok(match t {
            Target::Android(a) => {
                Self::Android(Box::new(android::AndroidBuild::prepare(settings, a, name)?))
            }
            Target::Ios(i) => {
                let mut b = ios::IosBuild::prepare(settings, i, name)?;
                b.for_reservation(reservation)?;
                Self::Ios(Box::new(b))
            }
        })
    }

    /// The name `--target` took.
    #[must_use]
    pub fn name(&self) -> &'static str {
        match self {
            Self::Android(a) => a.target.name,
            Self::Ios(i) => i.target.name,
        }
    }

    /// Rust's name for the target.
    #[must_use]
    pub fn triple(&self) -> &'static str {
        match self {
            Self::Android(a) => a.target.triple,
            Self::Ios(i) => i.target.triple,
        }
    }

    /// The compiler command.
    ///
    /// # Errors
    ///
    /// The compiler path is not valid UTF-8.
    pub fn cc(&self) -> Result<Vec<String>, BoxError> {
        match self {
            Self::Android(a) => Ok(vec![relift_build::compiler_path(&a.ndk.clang)?]),
            Self::Ios(i) => i.cc(),
        }
    }

    /// The file the link writes for the program `stem` (the project's file
    /// name): `lib<stem>.so` for Android, `<stem>` for iOS.
    #[must_use]
    pub fn program(&self, stem: &str) -> String {
        match self {
            Self::Android(_) => android::library(stem),
            Self::Ios(_) => stem.to_string(),
        }
    }

    /// How the program enters.
    #[must_use]
    pub fn entry(&self) -> Entry {
        match self {
            Self::Android(_) => Entry::Android,
            Self::Ios(i) if i.target.sdk == "macosx" => Entry::Main,
            Self::Ios(_) => Entry::Ios,
        }
    }

    /// Whether the code is compiled position independent for a shared
    /// library.
    #[must_use]
    pub fn pic(&self) -> bool {
        matches!(self, Self::Android(_))
    }

    /// The window, sound and platform glue backends.
    ///
    /// # Errors
    ///
    /// The runtime's Vulkan sources cannot be listed.
    pub fn extras(&self, rt: &Path, with_vk: bool) -> std::io::Result<Extras> {
        match self {
            Self::Android(a) => crate::runtime_link::android_extras(rt, &a.deps, a.target, with_vk),
            Self::Ios(i) => {
                let mac = i.target.sdk == "macosx";
                if mac && i.deps.sdl3_lib.as_os_str().is_empty() && !with_vk {
                    return Ok(Extras::default());
                }
                let mut e = crate::runtime_link::ios_extras(rt, &i.deps, i.target, with_vk)?;
                if mac {
                    e.host
                        .retain(|p| !p.ends_with("ios_sdl3.c") && !p.ends_with("data_sdl3.c"));
                }
                if !i.xcode.link.is_empty() {
                    e.host.push(rt.join("host/apple_availability.c"));
                }
                Ok(e)
            }
        }
    }

    /// The system libraries and link flags of the program.
    #[must_use]
    pub fn libs(&self, stem: &str) -> Vec<String> {
        match self {
            Self::Android(_) => {
                let mut v: Vec<String> = ANDROID_LIBS.map(String::from).into();
                v.push(format!("-Wl,-soname,{}", android::library(stem)));
                v
            }
            Self::Ios(i) => i.libs(),
        }
    }
}

/// Whether the host of a build is weakly ordered (not x86), so x86 guest
/// code is lifted with x86-TSO ordered memory accesses: the cross target's
/// Rust triple `triple`, or this machine when there is none.
#[must_use]
pub fn weakly_ordered(triple: Option<&str>) -> bool {
    match triple {
        Some(t) => !["x86_64", "i386", "i586", "i686"]
            .iter()
            .any(|a| t.starts_with(a)),
        None => !cfg!(any(target_arch = "x86_64", target_arch = "x86")),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn android_libraries_pack_their_relative_relocations() {
        assert!(ANDROID_LIBS.contains(&"-Wl,-Bsymbolic"));
        assert!(ANDROID_LIBS.contains(&"-Wl,--pack-dyn-relocs=relr"));
        assert!(ANDROID_LIBS.contains(&"-Wl,--use-android-relr-tags"));
    }

    #[test]
    fn supplied_apple_targets_parse() {
        use clap::Parser;
        for t in ["macos-arm64", "macos-x64", "ios-arm64"] {
            let args = ["relift", "build", "--target", t, "--apple-sdk", "local.sdk"];
            crate::cli::Cli::try_parse_from(args).unwrap();
            assert!(target(t).unwrap().is_some());
        }
    }

    #[test]
    fn names_pick_the_target_kind() {
        assert_eq!(target("host").unwrap(), None);
        assert!(matches!(
            target("android-arm64").unwrap(),
            Some(Target::Android(_))
        ));
        assert!(matches!(target("ios-arm64").unwrap(), Some(Target::Ios(_))));
        let e = target("wasm").unwrap_err().to_string();
        assert!(e.contains("ios-sim-arm64"), "{e}");
    }

    #[test]
    fn x86_guests_are_ordered_only_on_weakly_ordered_hosts() {
        assert!(super::weakly_ordered(Some("aarch64-linux-android")));
        assert!(super::weakly_ordered(Some("aarch64-apple-ios")));
        assert!(!super::weakly_ordered(Some("x86_64-linux-android")));
        assert!(!super::weakly_ordered(Some("i686-linux-android")));
        assert_eq!(
            super::weakly_ordered(None),
            !cfg!(any(target_arch = "x86_64", target_arch = "x86"))
        );
    }
}
