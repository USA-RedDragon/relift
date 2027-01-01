//! The command's side of [`relift_stage`]: the [`Toolkit`] a guest's stage
//! builds with, over this invocation's settings and cross target, and the
//! calls that run a stage's import, build and run as the guest table's.

use std::path::{Path, PathBuf};

use relift_info::{Icon, Identity, Info, Setting};
use relift_input::PortSet;
use relift_stage::{
    BoxError, Cartridge, Entry, HookCpu, HookMods, Layers, RomIdentity, Stage, Toolkit, Ui,
    WasiHost, WasiRuntime,
};

use crate::cross;
use crate::guests::Built;
use crate::settings::Settings;

/// One invocation's services for a stage: the settings and the cross
/// target, prepared when the stage asks.
pub struct Session<'a> {
    key: &'static str,
    settings: &'a Settings,
    target: Option<cross::Target>,
    cross: Option<cross::Build>,
    wasi_game: Option<bool>,
    command_name: Option<String>,
    command: std::cell::RefCell<Option<crate::layers::CommandTarget>>,
    command_program: Option<(String, &'static str)>,
}

impl<'a> Session<'a> {
    /// A session of the guest `key` over `settings` building for
    /// `target`, `None` for this host.
    #[must_use]
    pub fn new(key: &'static str, settings: &'a Settings, target: Option<cross::Target>) -> Self {
        Self {
            key,
            settings,
            target,
            cross: None,
            wasi_game: None,
            command_name: None,
            command: std::cell::RefCell::new(None),
            command_program: None,
        }
    }
}

impl Toolkit for Session<'_> {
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

    fn system_file(&self, key: &str) -> Option<PathBuf> {
        crate::cli::system_files().get(key).cloned()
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

    fn weakly_ordered(&self) -> bool {
        cross::weakly_ordered(self.cross.as_ref().map(cross::Build::triple))
    }

    fn entry(&self) -> Entry {
        self.cross.as_ref().map_or(Entry::Main, cross::Build::entry)
    }

    fn program(&self) -> String {
        if let Some((program, _)) = &self.command_program {
            return program.clone();
        }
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
        crate::cpu::stamp(info, self.settings, self.cross.is_none() && !self.wasi())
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

    fn settings_section(&self, game: Vec<Setting>) -> relift_info::Settings {
        crate::guest_settings::section_for(self.key, game)
    }

    fn runtime_dir(&self) -> Result<PathBuf, BoxError> {
        crate::build::runtime_dir(self.settings)
    }

    fn cache_root(&self) -> Result<PathBuf, BoxError> {
        crate::import::cache_root(self.settings)
    }

    fn lift_hash(&self, key: &str) -> Option<&'static str> {
        env!("RELIFT_GUEST_LIFT_HASHES")
            .split(';')
            .filter_map(|entry| entry.split_once('='))
            .find_map(|(guest, hash)| (guest == key).then_some(hash))
    }

    fn managed_library(
        &self,
        env: &'static str,
        (slug, name): (&str, &'static str),
        features: &[&str],
        root: &Path,
    ) -> Result<Option<PathBuf>, BoxError> {
        crate::rustlib::Managed {
            env,
            alternate: None,
            slug,
            name,
            features,
        }
        .library(root, None)
    }

    fn check_pin(
        &self,
        pin: &toml::Table,
        key: &str,
        (title_id, version): (&str, u32),
    ) -> Result<(), String> {
        crate::projectfile::check_pin(
            pin,
            key,
            &crate::projectfile::DumpId {
                title_id,
                version,
                modules: &[],
            },
        )
    }

    fn runtime_ui(&self, key: &str) -> relift_info::SettingUi {
        crate::game_settings::runtime_ui(key)
    }

    fn jobs(&self) -> usize {
        relift_build::job_count(self.settings.jobs) as usize
    }

    fn cold_piece_bytes(&self) -> Option<usize> {
        let emit = &self.settings.emit;
        emit.cold.then(|| emit.cold_piece_kib as usize * 1024)
    }

    fn icon_from_rgba(&self, width: u32, height: u32, rgba: &[u8]) -> Option<Icon> {
        crate::icon::from_rgba(width, height, rgba)
    }

    fn code_hints(&self) -> Result<Vec<relift_stage::Hint>, BoxError> {
        Ok(crate::hints::read(Path::new(crate::projectfile::FILE))?
            .into_iter()
            .collect())
    }

    fn hook_mods(&self, cpu: HookCpu, modules: &[&str]) -> Result<Box<dyn HookMods>, BoxError> {
        use crate::mods::cpus;
        let cpu = match cpu {
            HookCpu::A64 => cpus::A64,
            HookCpu::Arm32 => cpus::ARM32,
            HookCpu::Sm83 => cpus::SM83,
            HookCpu::Z80 => cpus::Z80,
            HookCpu::Mips => cpus::MIPS,
            HookCpu::Rsp => cpus::RSP,
        };
        Ok(Box::new(crate::mods::guest::read_project(cpu, modules)?))
    }

    fn patch_rom(
        &self,
        rom: Vec<u8>,
        mods: &[PathBuf],
        identity: RomIdentity,
        ui: &mut Ui,
    ) -> Result<(Vec<u8>, Option<Identity>, relift_info::Mods), BoxError> {
        let (rom, hack, section) = crate::mods::rom::patched(rom, mods, identity, ui, false)?;
        Ok((rom, hack.map(|h| h.identity), section))
    }

    fn wasi(&self) -> bool {
        self.wasi_game.is_some()
    }

    fn command_name(&self) -> Result<Option<String>, BoxError> {
        if let Some(name) = &self.command_name {
            return Ok(Some(name.clone()));
        }
        match &self.target {
            Some(cross::Target::Android(t)) => Ok(Some(t.name.to_string())),
            Some(cross::Target::Ios(_)) => Err("no iOS command launcher".into()),
            None => Ok(None),
        }
    }

    fn prepare_command(&mut self) -> Result<(), BoxError> {
        if let Some(name) = self.command_name()? {
            let target = crate::layers::CommandTarget::find(self.settings, &name)?;
            self.command_program = Some((target.program.clone(), target.os));
            *self.command.get_mut() = Some(target);
        }
        Ok(())
    }

    fn notices_beside(&self, exe: &Path, screenfx_llvm: bool) -> Result<(), BoxError> {
        let os = self
            .command_program
            .as_ref()
            .map_or(std::env::consts::OS, |(_, os)| os);
        if os == "windows" {
            crate::runtime_notices::beside(exe, screenfx_llvm)?;
        }
        Ok(())
    }

    fn originals(&self) -> std::collections::BTreeMap<String, PathBuf> {
        crate::cli::originals().clone()
    }

    fn execution(&self) -> Result<(bool, bool), BoxError> {
        let mode = relift_native::Exec::parse(&self.settings.emit.exec)?;
        Ok((mode.lifted(), mode.native()))
    }

    fn emit_settings(&self) -> relift_stage::EmitSettings {
        let emit = &self.settings.emit;
        relift_stage::EmitSettings {
            trampoline: emit.trampoline,
            cold: emit.cold,
            shard_bytes: (emit.shard_kib as usize).max(1) << 10,
        }
    }

    fn desktop_entry(&self, program: &Path, sysroot: Option<&Path>) -> Option<(PathBuf, bool)> {
        crate::kind::desktop_entry(program, sysroot)
    }

    fn interpret_log(&self) -> &'static str {
        crate::interpret::LOG
    }

    fn interpret_update(&self, modules: &[(String, u64, u64)]) -> Result<Vec<u64>, BoxError> {
        crate::interpret::update(
            Path::new("relift.toml"),
            Path::new(crate::interpret::LOG),
            modules,
        )
    }

    fn rtcode_library(&self, rt: &Path, feature: &str) -> Result<PathBuf, BoxError> {
        crate::rtcode::library(
            self.settings,
            rt,
            self.cross.as_ref().map(cross::Build::triple),
            feature,
        )
    }

    fn code_map_c(
        &self,
        fe: &dyn relift_guest::Frontend,
        module: &relift_guest::Module,
        (hot, cold): (
            &std::collections::BTreeSet<u64>,
            &[&relift_analyze::Outline],
        ),
        (sym, hot_unit, cold_unit, name): (&str, &str, &str, &str),
    ) -> Result<(String, String), String> {
        let map = relift_analyze::total::code_map(fe, module, hot, cold)?;
        Ok((
            relift_analyze::total::code_map_c(
                fe.abi_headers(),
                &map,
                sym,
                hot_unit,
                cold_unit,
                name,
            ),
            map.census.line(),
        ))
    }

    fn originals_bound(&self) -> bool {
        !crate::cli::originals().is_empty()
    }

    fn wasi_can_compile(&self) -> bool {
        crate::wasm_c::can_compile()
    }

    fn zig(&self) -> Option<PathBuf> {
        crate::build::tool(&self.settings.toolchain.zig, "zig")
    }

    fn wasi_console_sources(&self, runtime: &Path) -> Vec<PathBuf> {
        crate::wasm_c::console_sources(runtime).collect()
    }

    fn wasi_link(
        &self,
        cc: &mut std::process::Command,
        work: &Path,
        inputs: &[PathBuf],
        extras: &[PathBuf],
        exe: &Path,
    ) -> Result<(), BoxError> {
        crate::wasm_c::link(cc, work, inputs, extras, exe)
    }

    fn wasi_save_marker(&self, guest: &str, rom: &[u8]) -> String {
        crate::wasm_c::save_marker(guest, rom)
    }

    fn wasi_settings(&self, dir: &Path, settings: &[Setting]) -> Result<PathBuf, BoxError> {
        let path = dir.join("game_settings.c");
        relift_cache::write_if_changed(&path, self.settings_c(settings, &[]).as_bytes())?;
        Ok(path)
    }

    fn compile_wasi(
        &self,
        (out, lifted, prog): (&Path, &[PathBuf], &[PathBuf]),
        host: WasiHost,
        runtime: &WasiRuntime<'_>,
    ) -> Result<Option<PathBuf>, BoxError> {
        if !crate::wasm_c::can_compile() {
            return Ok(None);
        }
        let root = crate::build::runtime_dir(self.settings)?;
        let exe = std::env::current_dir()?.join("program.wasm");
        let built = crate::wasm_c::compile(
            self.settings,
            &root,
            &crate::wasm_c::Program {
                host,
                out,
                exe: &exe,
                lifted,
                prog,
                runtime,
            },
        )?;
        Ok(built.then_some(exe))
    }

    fn settings_c(&self, settings: &[Setting], defaults: &[(String, String)]) -> String {
        let mut source = crate::game_settings::generate_c(settings)
            + &crate::game_settings::defaults_c(defaults);
        if let Some(game) = self.wasi_game {
            source.push_str(&crate::wasm_c::game_kind(game));
        }
        source
    }

    fn compile_with(
        &self,
        (out, cdir): (&Path, &Path),
        files: (&[PathBuf], &[PathBuf]),
        layers: &Layers,
        (extra_inc, extra_libs): (Option<&Path>, &[PathBuf]),
        release: bool,
        ui: &mut Ui,
    ) -> Result<bool, BoxError> {
        let layers = crate::layers::Layers {
            dirs: layers.dirs,
            source_manifest: layers.source_manifest,
            files: layers.files,
            mirror: layers.mirror,
            lifted_inc: layers.lifted_inc,
            rt_inc: layers.rt_inc,
            lifted_opt: layers.lifted_opt,
            release_lifted_opt: layers.release_lifted_opt,
            lifted_extra_flags: layers.lifted_extra_flags,
            omit_release_line_tables: layers.omit_release_line_tables,
            libraries: layers.libraries,
            skip: layers.skip,
            far_cold: layers.far_cold,
            far_large: layers.far_large,
            cache: layers.cache,
            release_compiler: layers.release_compiler,
            cross_vk: layers.cross_vk,
            cxx: layers.cxx,
            game_backends: layers.game_backends,
            windows_system_libs: layers.windows_system_libs,
            command: self.command.borrow_mut().take(),
            lifted_defines: layers.lifted_defines,
            rt_defines: layers.rt_defines,
            file_opt: layers.file_opt,
            runtime_extra: layers.runtime_extra,
            extra_inc: extra_inc.map(Path::to_path_buf),
            cx16: layers.cx16,
            share_lifted: layers.share_lifted,
        };
        crate::layers::compile_layers(
            self.settings,
            out,
            cdir,
            files,
            (&layers, extra_libs),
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
    (stage.import)(
        &mut Session::new(stage.key, settings, None),
        path,
        sysroot,
        ui,
    )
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
    let mut session = Session::new(stage.key, settings, target);
    let built = (stage.build)(&mut session, mods, release, ui)?;
    Ok(Built {
        exe: built.exe,
        source: built.source,
        title: built.title,
        cross: session.cross,
        screenfx_llvm: built.screenfx_llvm,
    })
}

/// Builds the `wasm32-wasip1` program with `stage`.
///
/// # Errors
///
/// As the stage's build.
pub fn build_wasi(
    stage: &Stage,
    settings: &Settings,
    mods: &[PathBuf],
    release: bool,
    ui: &mut Ui,
) -> Result<(), BoxError> {
    let mut session = Session::new(stage.key, settings, None);
    let key = crate::kind::read(Path::new(crate::projectfile::FILE))?;
    session.wasi_game = Some(crate::kind::resolve(stage.key, key));
    (stage.build)(&mut session, mods, release, ui).map(drop)
}

/// Builds the standalone command target `name`'s program with `stage`.
///
/// # Errors
///
/// As the stage's build.
pub fn build_command(
    stage: &Stage,
    settings: &Settings,
    mods: &[PathBuf],
    release: bool,
    name: &str,
    ui: &mut Ui,
) -> Result<Built, BoxError> {
    let mut session = Session::new(stage.key, settings, None);
    session.command_name = Some(name.to_string());
    let built = (stage.build)(&mut session, mods, release, ui)?;
    Ok(Built {
        exe: built.exe,
        source: built.source,
        title: built.title,
        cross: None,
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
    (stage.run)(&mut Session::new(stage.key, settings, None), args, ui)
}

/// Checks the original bound for this invocation with `stage`.
///
/// # Errors
///
/// As the stage's check.
pub fn check_original(stage: &Stage, settings: &Settings) -> Result<(), BoxError> {
    match stage.check_original {
        Some(check) => check(&mut Session::new(stage.key, settings, None)),
        None => Ok(()),
    }
}
