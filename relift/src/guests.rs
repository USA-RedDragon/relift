//! The guests relift builds: one table of what each imports, builds and
//! runs, which `relift import`, `relift build` and `relift run` read
//! instead of asking every guest in turn. The table's last guest takes
//! every input no other guest claims and every project that names no
//! guest.

use std::path::{Path, PathBuf};

use crate::cross;
use crate::import::BoxError;
use crate::settings::Settings;
use crate::ui::Ui;

pub use relift_stage::Package;
use relift_stage::{RomPatches, RootModule, WasiRuntime};

/// What a build produced.
pub struct Built {
    /// The program.
    pub exe: PathBuf,
    /// The ROM the save belongs next to.
    pub source: PathBuf,
    /// The title the game goes by, empty when it has none.
    pub title: String,
    /// The build for another target, when there is one.
    pub cross: Option<cross::Build>,
    pub(crate) screenfx_llvm: bool,
}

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

/// Imports a whole guest's input with `--update`, `--program` and
/// `--system-data`.
pub type WholeImportFn = fn(
    &Settings,
    &Path,
    (Option<&str>, Option<&str>),
    Option<crate::import::SystemData<'_>>,
    &mut Ui,
) -> Result<(), BoxError>;

/// Builds a whole guest's project for the targets, with the mods, as a dev
/// build or not.
pub type WholeBuildFn = fn(&Settings, &[String], &[PathBuf], bool, &mut Ui) -> Result<(), BoxError>;

/// Builds and runs a whole guest's dev program for the target, with the
/// traces and the program's arguments; its exit code.
pub type WholeRunFn =
    fn(&Settings, Option<&str>, (bool, &[String]), &[String], &mut Ui) -> Result<i32, BoxError>;

/// The command's own `relift import`, `relift build` and `relift run` for
/// a guest that takes their arguments whole.
pub struct Whole {
    /// Imports `path` with `--update`, `--program` and `--system-data`.
    pub import: WholeImportFn,
    /// Builds the project for the targets, with the mods, as a dev build or
    /// not.
    pub build: WholeBuildFn,
    /// Builds and runs the dev program for the target, with the traces and
    /// the program's arguments; its exit code.
    pub run: WholeRunFn,
}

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
        /// Checks a program bound with `--original`: whether for any
        /// binding, and the check.
        program_check: Option<(bool, CheckFn)>,
    },
    /// The command's own commands for the guest, which take every input no
    /// other guest claims.
    Whole(&'static Whole),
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
    /// Whether the import takes `--disk`, a second medium the title uses;
    /// it reaches the import where a sysroot would.
    pub companion: bool,
    /// Adds a stop report's missed target as a root of the project, when
    /// the guest reads roots (`relift report --hint add`).
    pub report_root: Option<crate::report::ReportRoot>,
    /// The module a stop report's target becomes a hint of, for a guest
    /// whose roots are module hints.
    pub root_module: Option<&'static RootModule>,
    /// How the guest takes ROM patches, for a guest that does.
    pub rom_patches: Option<&'static RomPatches>,
    /// Whether the guest's A64 builds take profile builds and
    /// `emit.fp-mxcsr-entry`.
    pub a64_tuning: bool,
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
            companion: stage.companion,
            report_root: None,
            root_module: stage.root_module.as_ref(),
            rom_patches: stage.rom_patches.as_ref(),
            a64_tuning: false,
            ops: Ops::Stage(stage),
        }
    }

    /// Whether `path` is this guest's input.
    #[must_use]
    pub fn is_input(&self, path: &Path) -> bool {
        match &self.ops {
            Ops::Stage(s) => (s.is_input)(path),
            Ops::Cli { is_input, .. } => is_input(path),
            Ops::Whole(_) => unclaimed(path),
        }
    }

    /// The command's own commands, for a guest that takes them whole.
    #[must_use]
    pub fn whole(&self) -> Option<&'static Whole> {
        match &self.ops {
            Ops::Whole(w) => Some(w),
            _ => None,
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
            Ops::Whole(_) => Err(format!("no table import for {}", self.label).into()),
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
            Ops::Whole(_) => Err(format!("no table build for {}", self.label).into()),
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
            Ops::Whole(_) => Err(format!("no table run for {}", self.label).into()),
        }
    }

    /// The runtime of the guest's `wasm32-wasip1` program, when its stage
    /// builds one.
    #[must_use]
    pub fn wasi_runtime(&self) -> Option<&'static WasiRuntime<'static>> {
        match &self.ops {
            Ops::Stage(s) => s.wasi,
            Ops::Cli { .. } | Ops::Whole(_) => None,
        }
    }

    /// Whether the guest builds a cartridge `wasm32-wasip1` program, with
    /// the web viewer, `--dev` and mods.
    #[must_use]
    pub fn has_wasi(&self) -> bool {
        match &self.ops {
            Ops::Stage(s) => s.wasi.is_some() && !s.wasi_command,
            Ops::Cli { build_wasi, .. } => build_wasi.is_some(),
            Ops::Whole(_) => false,
        }
    }

    /// Whether the guest builds a `wasm32-wasip1` program of any kind.
    #[must_use]
    pub fn builds_wasi(&self) -> bool {
        match &self.ops {
            Ops::Stage(s) => s.wasi.is_some(),
            Ops::Cli { build_wasi, .. } => build_wasi.is_some(),
            Ops::Whole(_) => false,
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

    /// Whether `relift build --target` names a standalone command target
    /// for this guest.
    #[must_use]
    pub fn builds_commands(&self) -> bool {
        matches!(&self.ops, Ops::Stage(s) if s.commands)
    }

    /// Builds the standalone command target `name`'s program.
    ///
    /// # Errors
    ///
    /// The guest builds no commands, or as the guest's build.
    pub fn build_command(
        &self,
        settings: &Settings,
        mods: &[PathBuf],
        release: bool,
        name: &str,
        ui: &mut Ui,
    ) -> Result<Built, BoxError> {
        match &self.ops {
            Ops::Stage(s) if s.commands => {
                crate::toolkit::build_command(s, settings, mods, release, name, ui)
            }
            _ => Err(format!("no command builds for {}", self.label).into()),
        }
    }

    /// The guest's check of a bound program: whether it runs for any
    /// binding, and the check.
    #[must_use]
    pub fn program_check(&self) -> Option<(bool, ProgramRun)> {
        match &self.ops {
            Ops::Stage(s) => s
                .program_check
                .map(|p| (p.any_original, ProgramRun::Stage(s, p.check))),
            Ops::Cli { program_check, .. } => {
                program_check.map(|(any, check)| (any, ProgramRun::Cli(check)))
            }
            Ops::Whole(_) => None,
        }
    }

    /// The include folders a bundled mod's C compiles with, for a guest
    /// whose mods are C.
    #[must_use]
    pub fn mod_includes(&self) -> Option<&'static [&'static str]> {
        match &self.ops {
            Ops::Stage(s) => s.mod_includes,
            Ops::Cli { .. } | Ops::Whole(_) => None,
        }
    }

    /// Whether the guest's import takes `--system-data`.
    #[must_use]
    pub fn takes_system_data(&self) -> bool {
        matches!(&self.ops, Ops::Stage(s) if s.system_data.is_some())
    }

    /// Imports `path` with the system data of `data`'s folder.
    ///
    /// # Errors
    ///
    /// The guest takes no system data, or as the guest's import.
    pub fn import_system_data(
        &self,
        settings: &Settings,
        path: &Path,
        data: &crate::import::SystemData<'_>,
        ui: &mut Ui,
    ) -> Result<(), BoxError> {
        match &self.ops {
            Ops::Stage(s) if let Some(import) = s.system_data => import(
                &mut crate::toolkit::Session::new(s.key, settings, None),
                path,
                (data.directory, data.replace),
                ui,
            ),
            _ => Err(format!("no system data import for {}", self.label).into()),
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
            Ops::Cli { .. } | Ops::Whole(_) => Ok(()),
        }
    }
}

/// The runtime settings the guests' stages declare beside the command's,
/// with the settings screen's fields of each.
#[must_use]
pub fn runtime_settings() -> Vec<relift_info::Setting> {
    GUESTS
        .iter()
        .filter_map(|g| match &g.ops {
            Ops::Stage(s) => s.runtime_settings,
            Ops::Cli { .. } | Ops::Whole(_) => None,
        })
        .flat_map(|f| f(&crate::game_settings::runtime_ui))
        .collect()
}

/// The learned file of the project in the working directory, for a
/// guest whose dev programs learn code they ran without lifted code.
///
/// # Errors
///
/// No project, a guest that learns nothing, or the guest's own error.
pub fn learned_file(settings: &Settings) -> Result<PathBuf, BoxError> {
    match &of_project()?.ops {
        Ops::Stage(s) if let Some(learned) = s.learned_file => {
            learned(&mut crate::toolkit::Session::new(s.key, settings, None))
        }
        _ => Err("the project's guest keeps no learned file".into()),
    }
}

/// The verified cartridge size of the project in the working directory,
/// for the guest `key` when its hooks name ROM offsets.
///
/// # Errors
///
/// No import, or the cartridge does not verify.
pub fn rom_len(key: &str, settings: &Settings) -> Result<Option<u64>, BoxError> {
    match by_key(key).map(|g| &g.ops) {
        Some(Ops::Stage(s)) if let Some(len) = s.rom_len => {
            len(&mut crate::toolkit::Session::new(s.key, settings, None)).map(Some)
        }
        _ => Ok(None),
    }
}

/// Checks a program bound with `--original` for the project in the working
/// directory before anything is cached: the guest's check for any binding
/// when it takes one so, else its check of a bound `game.program`.
///
/// # Errors
///
/// The bound program does not fit the project, or the project's guest
/// takes no program.
pub fn preflight_program(settings: &Settings) -> Result<(), BoxError> {
    let originals = crate::cli::originals();
    if originals.is_empty() {
        return Ok(());
    }
    let check = of_project()?.program_check();
    if let Some((true, _)) = check {
        return check.map_or(Ok(()), |(_, run)| run.run(settings));
    }
    if !originals.contains_key("game.program") {
        return Ok(());
    }
    match check {
        Some((_, run)) => run.run(settings),
        None => Err("game.program requires a Linux or macOS project".into()),
    }
}

/// A guest's check of a bound program.
#[derive(Clone, Copy)]
pub enum ProgramRun {
    /// The guest's stage's check.
    Stage(&'static relift_stage::Stage, relift_stage::CheckFn),
    /// The command's own check for the guest.
    Cli(CheckFn),
}

impl ProgramRun {
    /// Runs the check.
    ///
    /// # Errors
    ///
    /// As the guest's check.
    pub fn run(self, settings: &Settings) -> Result<(), BoxError> {
        match self {
            ProgramRun::Stage(s, check) => {
                check(&mut crate::toolkit::Session::new(s.key, settings, None))
            }
            ProgramRun::Cli(check) => check(settings),
        }
    }
}

/// Registered guests, in the order import asks whether a file is theirs.
pub const GUESTS: &[Guest] = &[
    Guest::stage(&relift_gc_stage::STAGE),
    Guest::stage(&relift_wasm_stage::STAGE),
    Guest::stage(&relift_ps1_stage::STAGE),
    Guest::stage(&relift_ps3_stage::STAGE),
    Guest {
        report_root: Some(crate::report::gb_root),
        ..Guest::stage(&relift_gb_stage::STAGE)
    },
    Guest::stage(&relift_nds_stage::STAGE),
    Guest::stage(&relift_3ds_stage::STAGE),
    Guest::stage(&relift_gba_stage::STAGE),
    Guest::stage(&relift_sms_stage::STAGE),
    Guest::stage(&relift_ngp_stage::STAGE),
    Guest::stage(&relift_odyssey2_stage::STAGE),
    Guest::stage(&relift_channelf_stage::STAGE),
    Guest::stage(&relift_supervision_stage::STAGE),
    Guest::stage(&relift_pce_stage::STAGE),
    Guest::stage(&relift_vb_stage::STAGE),
    Guest::stage(&relift_java_stage::STAGE),
    Guest::stage(&relift_vita_stage::STAGE),
    Guest::stage(&relift_linux_stage::STAGE),
    Guest::stage(&relift_macos_stage::STAGE),
    Guest::stage(&relift_n64_stage::STAGE),
    Guest {
        key: "windows",
        label: "Windows",
        input: "an x86-64 Windows program",
        dev_build: true,
        package: Package::Never,
        sysroot: false,
        companion: false,
        report_root: None,
        root_module: None,
        rom_patches: None,
        a64_tuning: false,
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
            program_check: None,
        },
    },
    Guest {
        key: "switch",
        label: "Switch",
        input: "a Switch dump",
        dev_build: false,
        package: Package::Always,
        sysroot: false,
        companion: false,
        report_root: Some(crate::report::dump_root),
        root_module: None,
        rom_patches: None,
        a64_tuning: true,
        ops: Ops::Whole(&Whole {
            import: crate::import::import_dump,
            build: crate::build::build_dump,
            run: crate::build::run_dump,
        }),
    },
];

/// Whether no guest of the table but the one that takes the rest claims
/// `path`.
fn unclaimed(path: &Path) -> bool {
    !GUESTS
        .iter()
        .any(|g| g.whole().is_none() && g.is_input(path))
}

/// The guest that takes every input and project no other guest claims.
fn rest() -> &'static Guest {
    match GUESTS.iter().find(|g| g.whole().is_some()) {
        Some(g) => g,
        None => unreachable!("the table ends with the guest that takes the rest"),
    }
}

/// The guest `key` names, if it is one of the table.
#[must_use]
pub fn by_key(key: &str) -> Option<&'static Guest> {
    GUESTS.iter().find(|g| g.key == key)
}

/// The guest of the project in the working directory (`[game] guest` of
/// its `relift.toml`), or the guest that takes the rest when it names none
/// or there is no project.
pub fn of_project() -> Result<&'static Guest, BoxError> {
    let manifest = crate::projectfile::FILE;
    let text = match std::fs::read_to_string(manifest) {
        Ok(text) => text,
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => return Ok(rest()),
        Err(e) => return Err(format!("{manifest}: {e}").into()),
    };
    let project: toml::Table = text.parse().map_err(|e| format!("{manifest}: {e}"))?;
    let Some(game) = project.get("game") else {
        return Ok(rest());
    };
    let game = game.as_table().ok_or("relift.toml: game must be a table")?;
    let Some(key) = game.get("guest") else {
        return Ok(rest());
    };
    let key = key
        .as_str()
        .ok_or("relift.toml: game.guest must be a string")?;
    by_key(key).ok_or_else(|| format!("{manifest}: unknown guest {key:?}").into())
}

/// The guest whose input `path` is: the first of the table that claims it.
#[must_use]
pub fn of_input(path: &Path) -> &'static Guest {
    GUESTS
        .iter()
        .find(|g| g.is_input(path))
        .unwrap_or_else(rest)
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
            probe("big.gb", &[0; 0x150], relift_gb_stage::is_rom),
            probe("big.nds", &nds, relift_nds_stage::is_rom),
            probe("big.z64", &n64, relift_n64_stage::is_rom),
            probe("big.elf", elf, |p| {
                by_key("linux").is_some_and(|g| g.is_input(p))
            }),
            probe("big.macho", macho, |p| {
                by_key("macos").is_some_and(|g| g.is_input(p))
            }),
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
        assert!(by_key("switch").is_some_and(|g| g.whole().is_some()));
    }
}
