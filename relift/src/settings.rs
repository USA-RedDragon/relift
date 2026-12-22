//! The tool's own settings, loaded by configulator-rs from defaults,
//! `relift.toml`, `RELIFT_*` environment variables and global flags.
//!
//! Per-game data lives in the project tables of the same file (see
//! [`crate::projectfile`]), never here. No key
//! may share a flag name with a subcommand flag, so `target` is never a key.

use std::path::PathBuf;

use configulator::{Config, HasShadow, Validate};
use serde_json::{Map, Value, json};

use crate::{cross, guests};

pub const ENV_PREFIX: &str = "RELIFT_";
pub const ENV_SEPARATOR: &str = "_";
pub const FLAG_SEPARATOR: &str = ".";

/// Prints the reference table generated from the CLI's settings schema.
pub fn describe_markdown() {
    let table = configulator::__schema::markdown(
        &<Settings as HasShadow>::fields(),
        FLAG_SEPARATOR,
        ENV_PREFIX,
        ENV_SEPARATOR,
    );
    let body = table.strip_prefix("# Configuration\n\n").unwrap_or(&table);
    print!("{body}");
}

fn display_arch(arch: &str) -> &str {
    match arch.split('-').next().unwrap_or(arch) {
        "aarch64" => "ARM64",
        "x86_64" => "x86-64",
        other => other,
    }
}

fn build_targets() -> Value {
    let os = match std::env::consts::OS {
        "linux" => "Linux",
        "macos" => "macOS",
        "windows" => "Windows",
        other => other,
    };
    let mut targets =
        vec![json!({"id": "host", "os": os, "arch": display_arch(std::env::consts::ARCH)})];
    for target in cross::selectable() {
        let (id, os, triple) = match target {
            cross::Target::Android(t) => (t.name, "Android", t.triple),
            cross::Target::Ios(t) => {
                let os = if t.simulator() {
                    "iOS Simulator"
                } else {
                    "iOS"
                };
                (t.name, os, t.triple)
            }
        };
        targets.push(json!({"id": id, "os": os, "arch": display_arch(triple)}));
    }
    Value::Array(targets)
}

/// The build flag, not a TOML property. Standalone desktop programs also
/// accept `--dev`, but only cartridge projects offer the choice here.
fn build_types() -> Value {
    let field = json!({
        "title": "Build type",
        "type": "string",
        "default": "release",
        "enum": ["release", "dev"],
        "x-relift-labels": ["Release", "Development"],
        "x-relift-help": "Development favors shorter builds.",
        "x-relift-launcher": "settings"
    });
    let mut types = Map::new();
    for guest in guests::GUESTS {
        if guest.dev_build && guest.package != guests::Package::Never {
            types.insert(guest.key.into(), field.clone());
            if guest.key == "gb" {
                types.insert("gbc".into(), field.clone());
            }
        }
    }
    Value::Object(types)
}

/// Prints the settings' description for `relift settings`: with `json`,
/// the JSON Schema configulator generates from [`Settings`] (names, types,
/// defaults, help) plus launcher build choices; without, the sample `relift.toml`.
///
/// # Errors
///
/// The generated schema cannot be parsed or serialized.
pub fn describe(settings: &Settings, json: bool) -> Result<(), crate::import::BoxError> {
    let doc = if json {
        let mut schema: Value =
            serde_json::from_str(&configulator::Configulator::<Settings>::json_schema())?;
        schema["x-relift-targets"] = build_targets();
        if cfg!(target_os = "linux") {
            let sdks = crate::import::cache_root(settings)
                .map(|cache| crate::apple::remembered(&cache))
                .unwrap_or_default();
            schema["x-relift-apple-sdks"] = json!(sdks);
        }
        schema["x-relift-build-types"] = build_types();
        serde_json::to_string_pretty(&schema)?
    } else {
        configulator::Configulator::<Settings>::sample_config()
    };
    print!("{doc}");
    Ok(())
}

/// Global settings, shared by every subcommand.
#[derive(Config, Debug)]
pub struct Settings {
    #[configulator(
        name = "cache-dir",
        description = "where lifted, emitted and built artifacts are cached (empty: the user cache dir)"
    )]
    pub cache_dir: PathBuf,

    #[configulator(
        name = "jobs",
        short = 'j',
        default = "0",
        description = "worker threads for every parallel stage of a build: analysis, emit and compile (0: one per CPU)"
    )]
    pub jobs: u32,

    #[configulator(
        name = "runtime-dir",
        description = "the C runtime sources to build against (empty: the ones beside this relift's source)"
    )]
    pub runtime_dir: PathBuf,

    #[configulator(
        name = "color",
        default = "auto",
        description = "color in output: auto (a terminal that shows it, and NO_COLOR unset), always or never"
    )]
    pub color: String,

    #[configulator(
        name = "shader-math",
        default = "exact",
        description = "the GPU float math of the shader tables a build makes for this machine: exact (the console's results), or native or both (also the table of the host GPU's own math, which a run uses with gpu.math=native). Packages and phone targets always carry both"
    )]
    pub shader_math: String,

    #[configulator(
        name = "cpu",
        default = "this-computer",
        description = "the CPU a desktop build is compiled for: this-computer (the computer that builds), or for a game played on another computer modern-pc (AMD Ryzen 3000 / Intel Core 10th gen or newer), ryzen-3000 (AMD Ryzen 3000 or newer), intel-core-10 (Intel Core 10th gen or newer), steam-deck, any-pc (any 64-bit PC), apple-silicon (Apple silicon Mac), any-arm64; a compiler CPU name such as znver3 also works. The game stops at start, saying why, on a computer whose CPU lacks what it was built for"
    )]
    pub cpu: String,

    #[configulator(name = "toolchain", nested)]
    pub toolchain: Toolchain,

    #[configulator(name = "emit", nested)]
    pub emit: Emit,

    #[configulator(name = "package", nested)]
    pub package: Package,

    #[configulator(name = "build", nested)]
    pub build: BuildSettings,
}

/// How a release build compiles, beyond the toolchain.
#[derive(Config, Debug)]
pub struct BuildSettings {
    #[configulator(
        name = "profile",
        description = "a profile to compile the lifted code and the runtime with (profile-guided optimization): a merged .profdata, a raw .profraw, or a folder of them, which relift merges; relative to the project folder (empty: none)"
    )]
    pub profile: PathBuf,

    #[configulator(
        name = "profile-generate",
        default = "false",
        description = "make a release build that writes a raw profile on exit for build.profile. Needs the managed llvm-profdata pair with Zig on Linux x64 GNU, or clang with its profile runtime"
    )]
    pub profile_generate: bool,

    #[configulator(
        name = "hot",
        description = "the hot list: a file of the guest functions that take most of the time (lifted C names or module+0xoffset, one per line, an optional weight after), or a merged .profdata whose heaviest functions are taken (see hot-cover); they are emitted together in hot shards so hot callees inline into hot callers. Relative to the project folder (empty: none)"
    )]
    pub hot: PathBuf,

    #[configulator(
        name = "hot-cover",
        default = "0.95",
        description = "with a .profdata as build.hot: the share of each module's counted work the hot functions make, heaviest first"
    )]
    pub hot_cover: f64,

    #[configulator(
        name = "profile-scope",
        default = "all",
        description = "what a profile build instruments or optimizes with the profile: all (every lifted file and the runtime) or hot (only the hot shards of build.hot and the runtime, so the other objects stay the plain ones)"
    )]
    pub profile_scope: String,
}

/// What a release build packages.
#[derive(Config, Debug)]
pub struct Package {
    #[configulator(
        name = "appimage",
        default = "auto",
        description = "packaging for eligible release builds: auto makes an AppImage on Linux if appimagetool is available; always requires that tool on Linux. Both allow a signed .app for eligible macOS builds. never skips these desktop packages; Android and iOS packaging is separate"
    )]
    pub appimage: String,

    #[configulator(
        name = "android-id",
        description = "the application id of the Android APK (empty: dev.relift.game.<project folder>)"
    )]
    pub android_id: String,

    #[configulator(
        name = "android-keystore",
        description = "the keystore that signs the APK, with the key alias relift (empty: a debug key in the cache)"
    )]
    pub android_keystore: PathBuf,

    #[configulator(
        name = "android-keystore-pass",
        description = "the password of the keystore and its key"
    )]
    pub android_keystore_pass: String,

    #[configulator(
        name = "notarize",
        default = "false",
        description = "notarize a macOS game build with Apple (needs toolchain.codesign-identity and the notarize-* keys)"
    )]
    pub notarize: bool,

    #[configulator(
        name = "notarize-key",
        description = "the App Store Connect API key file (.p8) that notarization signs in with"
    )]
    pub notarize_key: PathBuf,

    #[configulator(
        name = "notarize-key-id",
        description = "the key ID of the notarization API key"
    )]
    pub notarize_key_id: String,

    #[configulator(
        name = "notarize-issuer",
        description = "the issuer ID of the notarization API key"
    )]
    pub notarize_issuer: String,

    #[configulator(
        name = "ios-id",
        description = "the bundle identifier of the iOS app (empty: dev.relift.game.<project folder>)"
    )]
    pub ios_id: String,

    #[configulator(
        name = "ios-identity",
        description = "the keychain identity that signs the iOS app for a device (empty: the first Apple Development identity)"
    )]
    pub ios_identity: String,

    #[configulator(
        name = "ios-data",
        default = "bundle",
        description = "where an iOS app finds the game data: bundle (copied into the app, sealed by its signature) or documents (added later to the app's Documents, for example with relift push)"
    )]
    pub ios_data: String,

    #[configulator(
        name = "ios-profile",
        description = "the provisioning profile of the iOS app (empty: one from Xcode's profile folders that covers the bundle identifier)"
    )]
    pub ios_profile: PathBuf,
}

/// How lifted code is written as C.
#[derive(Config, Debug)]
pub struct Emit {
    #[configulator(
        name = "shard-kib",
        default = "4096",
        description = "the most KiB of C per emitted file; clang needs about 120 bytes of memory per byte of C"
    )]
    pub shard_kib: u32,

    #[configulator(
        name = "piece-kib",
        default = "1024",
        description = "the most KiB of C per C function; a larger guest function is split into several"
    )]
    pub piece_kib: u32,

    #[configulator(
        name = "cold",
        default = "true",
        description = "also emit a cold copy of every function that dispatch enters at any instruction, so no guest code is missed"
    )]
    pub cold: bool,

    #[configulator(
        name = "cold-piece-kib",
        default = "4",
        description = "the most KiB of C per C function of the cold copy"
    )]
    pub cold_piece_kib: u32,

    #[configulator(
        name = "cold-first",
        default = "false",
        description = "for tests: run every function from the cold copy, which then calls only itself"
    )]
    pub cold_first: bool,

    #[configulator(
        name = "fpcr-guards",
        default = "false",
        description = "for debugging: keep the FPCR guards of lifted code even when the build proves the FP mode constant (RELIFT_FP_EXACT=1 needs them)"
    )]
    pub fpcr_guards: bool,

    #[configulator(
        name = "fenv-windows",
        default = "false",
        description = "for measuring: let a saved and restored FP environment (fegetenv then fesetenv on a stack slot) hide the FPSR flags in between, which holds only under assumptions about code the build cannot see (no reads past an object's bounds, no pointer arguments kept past a call, no reads of unwritten stack memory)"
    )]
    pub fenv_windows: bool,

    #[configulator(
        name = "fp-mxcsr-entry",
        default = "false",
        description = "on x86-64 hosts: keep the guest's flush-to-zero mode in MXCSR while lifted code runs, set at every entry into lifted code and every FPCR write, with the host's own mode around runtime calls, so FPCR.FZ operations write no MXCSR"
    )]
    pub fp_mxcsr_entry: bool,

    #[configulator(
        name = "exec",
        default = "lifted",
        description = "what a Switch build carries to run the program's own A64 code: lifted (C lifted from it), or both (also its native patch table, program_native.c, for an arm64 host that runs the code as it is). native, without the lifted C, is not built yet and stops the build"
    )]
    pub exec: String,

    #[configulator(
        name = "trampoline",
        default = "false",
        description = "make every guest return and indirect branch go through dispatch, so the host stack never mirrors the guest stack (a Linux program that the build proves safe otherwise returns directly)"
    )]
    pub trampoline: bool,

    #[configulator(
        name = "line-tables",
        default = "true",
        description = "give the lifted C of a host build line tables, so a crash names the guest function; false compiles it about 40% faster"
    )]
    pub line_tables: bool,
}

/// Host tools relift drives. An empty path means look it up on `PATH`.
#[derive(Config, Debug)]
pub struct Toolchain {
    #[configulator(name = "clang", description = "the clang driver")]
    pub clang: PathBuf,

    #[configulator(name = "zig", description = "zig, for `zig cc` player builds")]
    pub zig: PathBuf,

    #[configulator(name = "ninja", description = "the ninja build tool")]
    pub ninja: PathBuf,

    #[configulator(
        name = "appimagetool",
        description = "appimagetool, which packs the Linux release output"
    )]
    pub appimagetool: PathBuf,

    #[configulator(
        name = "android-sdk",
        description = "the Android SDK with build-tools and platforms (empty: ANDROID_HOME, then common places)"
    )]
    pub android_sdk: PathBuf,

    #[configulator(
        name = "android-ndk",
        description = "the Android NDK (empty: ANDROID_NDK_HOME, then the SDK's newest)"
    )]
    pub android_ndk: PathBuf,

    #[configulator(
        name = "codesign-identity",
        description = "the identity that signs macOS game builds, such as a Developer ID Application certificate name or its SHA-1 (empty: an ad-hoc signature)"
    )]
    pub codesign_identity: String,

    #[configulator(
        name = "codesign-keychain",
        description = "the keychain that holds the signing identity (empty: the default keychain search list)"
    )]
    pub codesign_keychain: PathBuf,

    #[configulator(
        name = "llvm-profdata",
        description = "llvm-profdata, which merges raw profiles (empty: beside configured clang, then managed tool, then PATH)"
    )]
    pub llvm_profdata: PathBuf,
}

impl Settings {
    /// Makes the relative directory settings absolute, from the working
    /// directory: the build steps run in other directories and must find
    /// the same cache and runtime.
    ///
    /// # Errors
    ///
    /// No working directory.
    pub fn resolve_paths(&mut self) -> std::io::Result<()> {
        for p in [
            &mut self.cache_dir,
            &mut self.runtime_dir,
            &mut self.build.profile,
            &mut self.build.hot,
        ] {
            if !p.as_os_str().is_empty() {
                *p = std::path::absolute(&*p)?;
            }
        }
        Ok(())
    }
}

impl Validate for Settings {
    fn validate(&self) -> Result<(), Box<dyn std::error::Error + Send + Sync>> {
        relift_progress::ColorChoice::parse(&self.color)?;
        crate::appimage::Policy::parse(&self.package.appimage)?;
        crate::cpu::check_form(&self.cpu)?;
        if !matches!(self.build.profile_scope.as_str(), "all" | "hot") {
            return Err("build.profile-scope must be all or hot".into());
        }
        if self.build.profile_scope == "hot" && self.build.hot.as_os_str().is_empty() {
            return Err("build.profile-scope = hot needs a hot list in build.hot".into());
        }
        if !(0.0..=1.0).contains(&self.build.hot_cover) {
            return Err("build.hot-cover must be in [0,1]".into());
        }
        Ok(())
    }
}
