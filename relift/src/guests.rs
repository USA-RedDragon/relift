//! The guests relift builds besides the Switch: one table of what each
//! imports, builds and runs, which `relift import`, `relift build` and
//! `relift run` read instead of asking every guest in turn. A project
//! whose `relift.toml` names no guest of the table is a Switch project and
//! goes through [`crate::build`]'s pipeline.

use std::path::{Path, PathBuf};

use crate::cross;
use crate::gb::Built;
use crate::import::BoxError;
use crate::settings::Settings;
use crate::ui::Ui;

pub use relift_stage::Package;
use relift_stage::{RomPatches, RootModule, WasiRuntime};

/// Builds a guest's project: the settings, the mods, whether the build is
/// a release one, the cross target and the screen.
pub type BuildFn =
    fn(&Settings, &[PathBuf], bool, Option<cross::Target>, &mut Ui) -> Result<Built, BoxError>;

/// How a guest imports: the settings, the input, the sysroot with the extra
/// files, and the progress display.
pub type ImportFn =
    fn(&Settings, &Path, (Option<&Path>, &[String]), &mut Ui) -> Result<(), BoxError>;

/// Builds the dev program and runs it with the arguments given; its exit
/// code.
pub type RunFn = fn(&Settings, &[String], &mut Ui) -> Result<i32, BoxError>;

/// Checks an original bound with `--original` before anything is cached.
pub type CheckFn = fn(&Settings) -> Result<(), BoxError>;

/// Builds a guest's `wasm32-wasip1` program: the settings, the mods,
/// whether the build is a release one, and the screen.
pub type WasiFn = fn(&Settings, &[PathBuf], bool, &mut Ui) -> Result<(), BoxError>;

/// How the command reaches a guest: through its stage crate, or through a
/// module of the command that has not moved to one yet.
pub enum Ops {
    /// The guest's stage.
    Stage(&'static relift_stage::Stage),
    /// The command's own functions for the guest.
    Cli {
        /// Whether `path` is this guest's input.
        is_input: fn(&Path) -> bool,
        /// Imports `path`.
        import: ImportFn,
        /// Builds the project.
        build: BuildFn,
        /// Builds and runs the dev program.
        run: RunFn,
        /// Checks a bound original, for a guest that takes one.
        check_original: Option<CheckFn>,
        /// Builds the `wasm32-wasip1` program, for a guest that has one.
        build_wasi: Option<WasiFn>,
    },
}

/// One guest of the table.
pub struct Guest {
    /// The guest's name in `relift.toml` (`[game] guest`).
    pub key: &'static str,
    /// The guest's name in messages.
    pub label: &'static str,
    /// What the guest imports, in messages ("a cartridge ROM").
    pub input: &'static str,
    /// Whether `relift build --dev` makes this guest's dev build (or only
    /// `relift run` does).
    pub dev_build: bool,
    /// When a release build is packaged.
    pub package: Package,
    /// Whether the import takes `--sysroot`.
    pub sysroot: bool,
    /// Adds a stop report's missed target as a root of the project, when
    /// the guest reads roots (`relift report --hint add`).
    pub report_root: Option<crate::report::ReportRoot>,
    /// The module a stop report's target becomes a hint of, for a guest
    /// whose roots are module hints.
    pub root_module: Option<&'static RootModule>,
    /// How the guest takes ROM patches, for a guest that does.
    pub rom_patches: Option<&'static RomPatches>,
    /// How the command reaches the guest.
    pub ops: Ops,
}

impl Guest {
    /// The table's entry of a guest's `stage`.
    #[must_use]
    pub const fn stage(stage: &'static relift_stage::Stage) -> Self {
        Self {
            key: stage.key,
            label: stage.label,
            input: stage.input,
            dev_build: stage.dev_build,
            package: stage.package,
            sysroot: stage.sysroot,
            report_root: None,
            root_module: stage.root_module.as_ref(),
            rom_patches: stage.rom_patches.as_ref(),
            ops: Ops::Stage(stage),
        }
    }

    /// Whether `path` is this guest's input.
    #[must_use]
    pub fn is_input(&self, path: &Path) -> bool {
        match &self.ops {
            Ops::Stage(s) => (s.is_input)(path),
            Ops::Cli { is_input, .. } => is_input(path),
        }
    }

    /// Imports `path`, with the sysroot when [`Guest::sysroot`].
    ///
    /// # Errors
    ///
    /// As the guest's import.
    pub fn import(
        &self,
        settings: &Settings,
        path: &Path,
        sysroot: (Option<&Path>, &[String]),
        ui: &mut Ui,
    ) -> Result<(), BoxError> {
        match &self.ops {
            Ops::Stage(s) => crate::toolkit::import(s, settings, path, sysroot, ui),
            Ops::Cli { import, .. } => import(settings, path, sysroot, ui),
        }
    }

    /// Builds the project with the mods given, as a release build or not,
    /// for the host or a cross target.
    ///
    /// # Errors
    ///
    /// As the guest's build.
    pub fn build(
        &self,
        settings: &Settings,
        mods: &[PathBuf],
        release: bool,
        target: Option<cross::Target>,
        ui: &mut Ui,
    ) -> Result<Built, BoxError> {
        match &self.ops {
            Ops::Stage(s) => crate::toolkit::build(s, settings, mods, release, target, ui),
            Ops::Cli { build, .. } => build(settings, mods, release, target, ui),
        }
    }

    /// Builds the dev program and runs it with `args`; its exit code.
    ///
    /// # Errors
    ///
    /// As the guest's run.
    pub fn run(&self, settings: &Settings, args: &[String], ui: &mut Ui) -> Result<i32, BoxError> {
        match &self.ops {
            Ops::Stage(s) => crate::toolkit::run(s, settings, args, ui),
            Ops::Cli { run, .. } => run(settings, args, ui),
        }
    }

    /// The runtime of the guest's `wasm32-wasip1` program, when its stage
    /// builds one.
    #[must_use]
    pub fn wasi_runtime(&self) -> Option<&'static WasiRuntime<'static>> {
        match &self.ops {
            Ops::Stage(s) => s.wasi,
            Ops::Cli { .. } => None,
        }
    }

    /// Whether the guest builds a `wasm32-wasip1` program.
    #[must_use]
    pub fn has_wasi(&self) -> bool {
        match &self.ops {
            Ops::Stage(s) => s.wasi.is_some(),
            Ops::Cli { build_wasi, .. } => build_wasi.is_some(),
        }
    }

    /// Builds the guest's `wasm32-wasip1` program with the mods given, as
    /// a release build or not.
    ///
    /// # Errors
    ///
    /// The guest builds none, or as the guest's build.
    pub fn build_wasi(
        &self,
        settings: &Settings,
        mods: &[PathBuf],
        release: bool,
        ui: &mut Ui,
    ) -> Result<(), BoxError> {
        match &self.ops {
            Ops::Stage(s) if s.wasi.is_some() => {
                crate::toolkit::build_wasi(s, settings, mods, release, ui)
            }
            Ops::Cli {
                build_wasi: Some(build),
                ..
            } => build(settings, mods, release, ui),
            _ => Err(format!("no wasm32-wasip1 build for {}", self.label).into()),
        }
    }

    /// Checks an original bound with `--original`.
    ///
    /// # Errors
    ///
    /// The bound original cannot be read or does not match the project.
    pub fn check_original(&self, settings: &Settings) -> Result<(), BoxError> {
        match &self.ops {
            Ops::Stage(s) => crate::toolkit::check_original(s, settings),
            Ops::Cli {
                check_original: Some(check),
                ..
            } => check(settings),
            Ops::Cli { .. } => Ok(()),
        }
    }
}

/// Every guest besides the Switch, in the order an import asks them
/// whether a file is theirs.
pub const GUESTS: &[Guest] = &[
    Guest {
        key: "gc",
        label: "GameCube and Wii",
        input: "a GameCube disc image or decrypted Wii partition",
        dev_build: true,
        package: Package::Never,
        sysroot: false,
        report_root: None,
        root_module: None,
        rom_patches: None,
        ops: Ops::Cli {
            is_input: crate::gc::is_disc,
            import: |s, p, _, ui| crate::gc::import(s, p, ui),
            build: crate::gc::build,
            run: crate::gc::run,
            check_original: None,
            build_wasi: None,
        },
    },
    Guest {
        key: "wasm",
        label: "WebAssembly",
        input: "a WebAssembly module",
        dev_build: true,
        package: Package::Never,
        sysroot: false,
        report_root: None,
        root_module: None,
        rom_patches: None,
        ops: Ops::Cli {
            is_input: crate::wasm::is_module,
            import: |s, p, _, ui| crate::wasm::import(s, p, ui),
            build: crate::wasm::build,
            run: crate::wasm::run,
            check_original: None,
            build_wasi: None,
        },
    },
    Guest::stage(&relift_ps1_stage::STAGE),
    Guest {
        key: "ps3",
        label: "PlayStation 3",
        input: "a decrypted PPU ELF or an extracted PS3_GAME tree",
        dev_build: true,
        package: Package::Never,
        sysroot: false,
        report_root: None,
        root_module: None,
        rom_patches: None,
        ops: Ops::Cli {
            is_input: crate::ps3::is_input,
            import: |s, p, _, ui| crate::ps3::import(s, p, ui),
            build: crate::ps3::build,
            run: crate::ps3::run,
            check_original: None,
            build_wasi: None,
        },
    },
    Guest {
        key: "gb",
        label: "Game Boy",
        input: "a cartridge ROM",
        dev_build: true,
        package: Package::Always,
        sysroot: false,
        report_root: Some(crate::report::gb_root),
        root_module: None,
        rom_patches: Some(&RomPatches {
            file: "rom.gb",
            identity: crate::mods::rom::gb_identity,
        }),
        ops: Ops::Cli {
            is_input: crate::gb::is_rom,
            import: |s, p, _, ui| crate::gb::import(s, p, ui),
            build: crate::gb::build,
            run: |s, _, ui| crate::gb::run(s, ui),
            check_original: Some(crate::gb::check_original),
            build_wasi: Some(crate::gb::build_wasi),
        },
    },
    Guest {
        key: "nds",
        label: "Nintendo DS",
        input: "a cartridge image",
        dev_build: true,
        // The DS executable embeds its cartridge and banner, so the Linux
        // packager needs the same host assets as the Game Boy guests.
        package: if cfg!(target_os = "linux") {
            Package::Always
        } else {
            Package::Cross
        },
        sysroot: false,
        report_root: None,
        root_module: None,
        rom_patches: None,
        ops: Ops::Cli {
            is_input: crate::nds::is_rom,
            import: |s, p, _, ui| crate::nds::import(s, p, ui),
            build: crate::nds::build,
            run: |s, _, ui| crate::nds::run(s, ui),
            check_original: Some(|_| crate::nds::check_original()),
            build_wasi: Some(crate::nds::build_wasi),
        },
    },
    Guest {
        key: "3ds",
        label: "Nintendo 3DS",
        input: "a decrypted 3DSX or CXI",
        dev_build: true,
        package: Package::Never,
        sysroot: false,
        report_root: None,
        root_module: None,
        rom_patches: None,
        ops: Ops::Cli {
            is_input: crate::ctr::is_input,
            import: |s, p, _, ui| crate::ctr::import(s, p, ui),
            build: crate::ctr::build,
            run: |s, _, ui| crate::ctr::run(s, ui),
            check_original: Some(|_| crate::ctr::check_original()),
            build_wasi: None,
        },
    },
    Guest {
        key: "gba",
        label: "Game Boy Advance",
        input: "a cartridge ROM",
        dev_build: true,
        package: Package::Always,
        sysroot: false,
        report_root: Some(crate::report::gba_root),
        root_module: None,
        rom_patches: None,
        ops: Ops::Cli {
            is_input: crate::gba::is_rom,
            import: |s, p, _, ui| crate::gba::import(s, p, ui),
            build: crate::gba::build,
            run: |s, _, ui| crate::gba::run(s, ui),
            check_original: Some(|_| crate::gba::check_original()),
            build_wasi: Some(crate::gba::build_wasi),
        },
    },
    Guest {
        key: "sms",
        label: "Master System",
        input: "a cartridge ROM",
        dev_build: true,
        package: Package::Always,
        sysroot: false,
        report_root: None,
        root_module: None,
        rom_patches: None,
        ops: Ops::Cli {
            is_input: crate::sms::is_rom,
            import: |s, p, _, ui| crate::sms::import(s, p, ui),
            build: |s, mods, release, target, ui| {
                if !mods.is_empty() {
                    return Err("mods are not supported for Sega 8-bit ROMs yet".into());
                }
                crate::sms::build(s, release, target, ui)
            },
            run: |s, _, ui| crate::sms::run(s, ui),
            check_original: Some(|_| crate::sms::check_original()),
            build_wasi: None,
        },
    },
    Guest::stage(&relift_ngp_stage::STAGE),
    Guest {
        key: "linux",
        label: "Linux",
        input: "a Linux program",
        dev_build: true,
        package: Package::Never,
        sysroot: true,
        report_root: None,
        root_module: None,
        rom_patches: None,
        ops: Ops::Cli {
            is_input: crate::linux::is_executable,
            import: |s, p, (root, extra), ui| crate::linux::import(s, p, root, extra, ui),
            build: |s, _, release, target, ui| {
                let built = crate::linux::build(s, release, target, ui)?;
                Ok(Built {
                    exe: built.exe,
                    source: PathBuf::new(),
                    title: String::new(),
                    cross: None,
                    screenfx_llvm: false,
                })
            },
            run: crate::linux::run,
            check_original: None,
            build_wasi: None,
        },
    },
    Guest {
        key: "macos",
        label: "macOS",
        input: "a Mac program",
        dev_build: true,
        package: Package::Never,
        sysroot: true,
        report_root: None,
        root_module: None,
        rom_patches: None,
        ops: Ops::Cli {
            is_input: crate::macos::is_executable,
            import: |s, p, (root, _), ui| crate::macos::import(s, p, root, ui),
            build: |s, _, release, target, ui| {
                let built = crate::macos::build(s, release, target, ui)?;
                Ok(Built {
                    exe: built.exe,
                    source: PathBuf::new(),
                    title: String::new(),
                    cross: None,
                    screenfx_llvm: false,
                })
            },
            run: crate::macos::run,
            check_original: None,
            build_wasi: None,
        },
    },
    Guest {
        key: "n64",
        label: "Nintendo 64",
        input: "a cartridge ROM",
        dev_build: true,
        package: Package::Cross,
        sysroot: false,
        report_root: None,
        root_module: None,
        rom_patches: None,
        ops: Ops::Cli {
            is_input: crate::n64::is_rom,
            import: |s, p, _, ui| crate::n64::import(s, p, ui),
            build: crate::n64::build,
            run: |s, _, ui| crate::n64::run(s, ui),
            check_original: Some(|_| crate::n64::check_original()),
            build_wasi: Some(crate::n64::build_wasi),
        },
    },
    Guest {
        key: "windows",
        label: "Windows",
        input: "an x86-64 Windows program",
        dev_build: true,
        package: Package::Never,
        sysroot: false,
        report_root: None,
        root_module: None,
        rom_patches: None,
        ops: Ops::Cli {
            is_input: crate::windows::is_input,
            import: |s, p, _, ui| crate::windows::import(s, p, ui),
            build: |s, mods, release, _, ui| {
                if !mods.is_empty() {
                    return Err("mods are not supported for Windows programs yet".into());
                }
                crate::windows::build(s, release, ui)
            },
            run: crate::windows::run,
            check_original: None,
            build_wasi: None,
        },
    },
];

pub(crate) use relift_stage::header;

/// The guest `key` names, if it is one of the table.
#[must_use]
pub fn by_key(key: &str) -> Option<&'static Guest> {
    GUESTS.iter().find(|g| g.key == key)
}

/// The guest of the project in the working directory (`[game] guest` of
/// its `relift.toml`); `None` for a Switch project.
pub fn of_project() -> Result<Option<&'static Guest>, BoxError> {
    let manifest = crate::projectfile::FILE;
    let text = match std::fs::read_to_string(manifest) {
        Ok(text) => text,
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => return Ok(None),
        Err(e) => return Err(format!("{manifest}: {e}").into()),
    };
    let project: toml::Table = text.parse().map_err(|e| format!("{manifest}: {e}"))?;
    let Some(game) = project.get("game") else {
        return Ok(None);
    };
    let game = game.as_table().ok_or("relift.toml: game must be a table")?;
    let Some(key) = game.get("guest") else {
        return Ok(None);
    };
    let key = key
        .as_str()
        .ok_or("relift.toml: game.guest must be a string")?;
    if key == "switch" {
        return Ok(None);
    }
    by_key(key)
        .map(Some)
        .ok_or_else(|| format!("{manifest}: unknown guest {key:?}").into())
}

/// The guest whose input `path` is; `None` for a Switch dump.
#[must_use]
pub fn of_input(path: &Path) -> Option<&'static Guest> {
    GUESTS.iter().find(|g| g.is_input(path))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn large_input_detection_uses_guest_headers_not_file_size() {
        use std::fs;
        let dir = std::path::Path::new(env!("CARGO_MANIFEST_DIR"))
            .join("../target/tmp")
            .join(format!("large-guest-{}", std::process::id()));
        fs::create_dir_all(&dir).unwrap();
        let probe = |name: &str, data: &[u8], detect: fn(&std::path::Path) -> bool| {
            let path = dir.join(name);
            relift_cache::write_if_changed(&path, data).unwrap();
            relift_cache::lock_file(&path)
                .unwrap()
                .set_len((1 << 30) + 4)
                .unwrap();
            let found = detect(&path);
            fs::remove_file(path).unwrap();
            found
        };
        let elf = include_bytes!("../../core/objfile/tests/fixtures/elf64x/tiny64");
        let macho = include_bytes!("../../core/objfile/tests/fixtures/macho/hello");
        let nds = relift_nds_formats::synth::rom(&relift_nds_formats::synth::Spec::default());
        let n64 = relift_n64_formats::synth::rom(&relift_n64_formats::synth::Spec::default());
        let found = [
            probe("big.gb", &[0; 0x150], crate::gb::is_rom),
            probe("big.nds", &nds, crate::nds::is_rom),
            probe("big.z64", &n64, crate::n64::is_rom),
            probe("big.elf", elf, crate::linux::is_executable),
            probe("big.macho", macho, crate::macos::is_executable),
        ];
        fs::remove_dir(dir).unwrap();
        assert_eq!(found, [true; 5]);
    }

    #[test]
    fn rejects_unknown_project_guest() {
        if std::env::var_os("RELIFT_TEST_UNKNOWN_GUEST").is_some() {
            let result = format!("{:?}", of_project().map(|_| ()));
            assert!(result.contains("unknown guest"), "{result}");
            return;
        }
        let dir = std::env::temp_dir().join(format!("relift-unknown-guest-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        relift_cache::write_if_changed(
            &dir.join("relift.toml"),
            b"[game]\nguest = \"not-a-guest\"\n",
        )
        .unwrap();
        let status = relift_proc::command(std::env::current_exe().unwrap())
            .arg("--exact")
            .arg("guests::tests::rejects_unknown_project_guest")
            .arg("--nocapture")
            .env("RELIFT_TEST_UNKNOWN_GUEST", "1")
            .current_dir(&dir)
            .status()
            .unwrap();
        std::fs::remove_dir_all(dir).unwrap();
        assert!(status.success());
    }

    #[test]
    fn every_guest_has_its_own_key() {
        let mut keys: Vec<&str> = GUESTS.iter().map(|g| g.key).collect();
        keys.sort_unstable();
        keys.dedup();
        assert_eq!(keys.len(), GUESTS.len());
        assert!(by_key("gba").is_some_and(|g| g.label == "Game Boy Advance"));
        assert!(by_key("switch").is_none());
    }
}
