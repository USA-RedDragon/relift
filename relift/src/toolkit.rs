//! The command's side of [`relift_stage`]: the [`Toolkit`] a guest's stage
//! builds with, over this invocation's settings and cross target, and the
//! calls that run a stage's import, build and run as the guest table's.

use std::path::{Path, PathBuf};

use relift_info::{Icon, Info, Setting};
use relift_input::PortSet;
use relift_stage::{BoxError, Cartridge, Entry, Layers, Stage, Toolkit, Ui};

use crate::cross;
use crate::gb::Built;
use crate::settings::Settings;

/// One invocation's services for a stage: the settings and the cross
/// target, prepared when the stage asks.
pub struct Session<'a> {
    settings: &'a Settings,
    target: Option<cross::Target>,
    cross: Option<cross::Build>,
}

impl<'a> Session<'a> {
    /// A session over `settings` building for `target`, `None` for this
    /// host.
    #[must_use]
    pub fn new(settings: &'a Settings, target: Option<cross::Target>) -> Self {
        Self {
            settings,
            target,
            cross: None,
        }
    }
}

impl Toolkit for Session<'_> {
    fn sha256(&self, data: &[u8]) -> [u8; 32] {
        relift_liftcache::sha256(data)
    }

    fn import_dir(&self, project: &Path) -> Result<PathBuf, BoxError> {
        crate::import::import_dir(self.settings, project)
    }

    fn write_stub(&self, path: &Path, stub: &str) -> std::io::Result<bool> {
        crate::projectfile::write_stub(path, stub)
    }

    fn merged(&self, path: &Path) -> Result<toml::Table, BoxError> {
        crate::projectfile::merged(path)
    }

    fn import_dir_of(&self, game: Option<&toml::Table>) -> Result<PathBuf, BoxError> {
        crate::import::import_dir_of(self.settings, game)
    }

    fn import_dir_value(&self, dir: &Path) -> Result<String, BoxError> {
        crate::import::import_dir_value(self.settings, dir)
    }

    fn original(&self, slot: &str) -> Option<PathBuf> {
        crate::cli::originals().get(slot).cloned()
    }

    fn info(&self) -> Info {
        Info::new(crate::cli::VERSION)
    }

    fn cross_requested(&self) -> bool {
        self.target.is_some()
    }

    fn manifest(&self) -> Result<toml::Table, BoxError> {
        crate::cartridge::manifest()
    }

    fn cartridge(
        &self,
        game: &toml::Value,
        name: &str,
        dir: Option<&Path>,
    ) -> Result<Cartridge, BoxError> {
        let input = crate::cartridge::Input::read(game, name, dir)?;
        let pin = input.pin().map(String::from);
        Ok(Cartridge {
            bytes: input.bytes,
            source: input.source,
            selected: input.selected,
            pin,
        })
    }

    fn verify(&self, cartridge: &Cartridge, normalized: &[u8]) -> Result<[u8; 32], BoxError> {
        crate::cartridge::verify(cartridge.pin.as_deref(), normalized)
    }

    fn project_out(&self) -> Result<(String, PathBuf), BoxError> {
        crate::build::project_out(self.settings)
    }

    fn prepare_cross(&mut self, name: &str, reservation: u64) -> Result<(), BoxError> {
        self.cross = self
            .target
            .map(|t| cross::Build::prepare(self.settings, t, name, reservation))
            .transpose()?;
        Ok(())
    }

    fn cross_name(&self) -> Option<&'static str> {
        self.cross.as_ref().map(cross::Build::name)
    }

    fn entry(&self) -> Entry {
        self.cross.as_ref().map_or(Entry::Main, cross::Build::entry)
    }

    fn program(&self) -> String {
        match &self.cross {
            Some(c) => c.program(&crate::progname::stem()),
            None => crate::progname::program(),
        }
    }

    fn game_settings(&self) -> Result<Vec<Setting>, BoxError> {
        crate::game_settings::read(Path::new(crate::projectfile::FILE))
    }

    fn document(
        &self,
        name: &str,
        platform: &str,
        settings: Vec<Setting>,
        ports: &PortSet,
    ) -> Info {
        crate::info::sms_document(name, platform, settings, ports)
    }

    fn take_defaults(&self, runtime: &mut [Setting]) -> Result<Vec<(String, String)>, BoxError> {
        crate::game_settings::take_defaults(Path::new(crate::projectfile::FILE), runtime)
    }

    fn stamp(&self, info: &mut Info) -> Result<(), BoxError> {
        crate::kind::stamp(info)?;
        crate::cpu::stamp(info, self.settings, self.cross.is_none())
    }

    fn write_info(&self, cdir: &Path, info: &Info) -> Result<PathBuf, BoxError> {
        let path = cdir.join(crate::info::C_FILE);
        relift_cache::write_if_changed(&path, crate::info::c_file(info).as_bytes())?;
        Ok(path)
    }

    fn winres(
        &self,
        dir: &Path,
        title: &str,
        icon: Option<&Icon>,
    ) -> std::io::Result<Option<PathBuf>> {
        crate::winres::write(dir, title, icon)
    }

    fn settings_c(&self, settings: &[Setting], defaults: &[(String, String)]) -> String {
        crate::game_settings::generate_c(settings) + &crate::game_settings::defaults_c(defaults)
    }

    fn compile(
        &self,
        (out, cdir): (&Path, &Path),
        files: (&[PathBuf], &[PathBuf]),
        layers: &Layers,
        release: bool,
        ui: &mut Ui,
    ) -> Result<bool, BoxError> {
        let layers = crate::layers::Layers {
            dirs: layers.dirs,
            lifted_inc: layers.lifted_inc,
            rt_inc: layers.rt_inc,
            lifted_opt: layers.lifted_opt,
            cache: layers.cache,
            cx16: false,
            share_lifted: false,
            ..crate::layers::Layers::BASE
        };
        crate::layers::compile_layers(
            self.settings,
            out,
            cdir,
            files,
            (&layers, &[]),
            (release, self.cross.as_ref()),
            ui,
        )
    }
}

/// Imports `path` with `stage`.
///
/// # Errors
///
/// As the stage's import.
pub fn import(
    stage: &Stage,
    settings: &Settings,
    path: &Path,
    sysroot: (Option<&Path>, &[String]),
    ui: &mut Ui,
) -> Result<(), BoxError> {
    (stage.import)(&mut Session::new(settings, None), path, sysroot, ui)
}

/// Builds the project with `stage` for this host or `target`.
///
/// # Errors
///
/// As the stage's build.
pub fn build(
    stage: &Stage,
    settings: &Settings,
    mods: &[PathBuf],
    release: bool,
    target: Option<cross::Target>,
    ui: &mut Ui,
) -> Result<Built, BoxError> {
    let mut session = Session::new(settings, target);
    let built = (stage.build)(&mut session, mods, release, ui)?;
    Ok(Built {
        exe: built.exe,
        source: built.source,
        title: built.title,
        cross: session.cross,
        screenfx_llvm: built.screenfx_llvm,
    })
}

/// Builds and runs the dev program with `stage`; its exit code.
///
/// # Errors
///
/// As the stage's run.
pub fn run(
    stage: &Stage,
    settings: &Settings,
    args: &[String],
    ui: &mut Ui,
) -> Result<i32, BoxError> {
    (stage.run)(&mut Session::new(settings, None), args, ui)
}

/// Checks the original bound for this invocation with `stage`.
///
/// # Errors
///
/// As the stage's check.
pub fn check_original(stage: &Stage, settings: &Settings) -> Result<(), BoxError> {
    match stage.check_original {
        Some(check) => check(&mut Session::new(settings, None)),
        None => Ok(()),
    }
}
