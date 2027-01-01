//! The contract between the `relift` command and a guest's stage.
//!
//! A guest's stage (`guests/<guest>/stage`) implements [`Stage`]: what it
//! imports, how it builds a project and how it runs one. The command keeps
//! one table of stages and asks each in turn; it names no guest elsewhere.
//! A stage reaches the command only through [`Toolkit`], the services every
//! guest builds with (the import directory, the cartridge binding, the cross
//! target, the self-description and the compile of the runtime layers), so
//! a stage sees no setting and no module of the command.

mod hints;
mod mods;
mod runtime;
mod wasi;

use std::io::Stderr;
use std::path::{Path, PathBuf};

pub use relift_guest::Entry;
use relift_info::{Icon, Identity, Info, Save, Setting};
use relift_input::PortSet;
use relift_progress::Reporter;

pub use hints::{Bank, BankLayout, Hint};
pub use mods::{HookCpu, HookMods, RomIdentity, RomPatches, RootModule};
pub use runtime::{Fetch, Libraries, LibraryCtx, RuntimeCtx, RuntimeExtra};

pub mod gb_devices;
pub use gb_devices::device_library_name;
pub use wasi::{WasiHost, WasiRuntime, stopped_at_c};

/// The error every stage operation returns.
pub type BoxError = Box<dyn std::error::Error + Send + Sync>;

/// The progress reporter a stage writes to.
pub type Ui = Reporter<Stderr>;

fn system_file_slot(
    g: &toml::Value,
    key: &str,
) -> Result<&'static relift_sysfiles::SystemFile, BoxError> {
    let guest = g
        .get("guest")
        .and_then(toml::Value::as_str)
        .unwrap_or_default();
    let console = g.get("console").and_then(toml::Value::as_str);
    Ok(relift_sysfiles::slot(
        relift_sysfiles::lists::for_project(guest, console),
        key,
    )?)
}

/// Loads a bound or manifest-selected file for a registered guest slot.
/// Returns `None` when neither source is selected.
///
/// # Errors
///
/// The slot is unknown, the file cannot be read or staged, or its size or pin is invalid.
pub fn system_file_with(
    bound: Option<&Path>,
    g: &toml::Value,
    dir: &Path,
    key: &str,
) -> Result<Option<relift_sysfiles::Loaded>, BoxError> {
    Ok(system_file_with_checked(bound, g, dir, key, |_, _| Ok(()))?.map(|(file, ())| file))
}

/// Checks guest-specific content before publishing the staged copy.
///
/// # Errors
/// As in [`system_file_with`], or the format check rejects the file.
pub fn system_file_with_checked<T>(
    bound: Option<&Path>,
    g: &toml::Value,
    dir: &Path,
    key: &str,
    check_format: impl FnOnce(&[u8], &Path) -> Result<T, BoxError>,
) -> Result<Option<(relift_sysfiles::Loaded, T)>, BoxError> {
    let slot = system_file_slot(g, key)?;
    let text = |key: &str, expected: &str| -> Result<Option<&str>, BoxError> {
        g.get(key)
            .map(|v| {
                v.as_str()
                    .ok_or_else(|| format!("relift.toml: game.{key} must be {expected}").into())
            })
            .transpose()
    };
    relift_sysfiles::load_checked(
        slot,
        text(key, "a path")?,
        text(&slot.pin_key(), "a 64-digit hexadecimal string")?,
        bound,
        dir,
        check_format,
    )
}

/// Loads a file with the current invocation's slot binding, if any.
///
/// # Errors
///
/// As in [`system_file_with`].
pub fn system_file(
    tk: &dyn Toolkit,
    g: &toml::Value,
    dir: &Path,
    key: &str,
) -> Result<Option<relift_sysfiles::Loaded>, BoxError> {
    system_file_with(tk.system_file(key).as_deref(), g, dir, key)
}

/// Loads a required file with an explicit binding or the manifest.
///
/// # Errors
///
/// As in [`system_file_with`], or no file was selected.
pub fn required_system_file_with(
    bound: Option<&Path>,
    g: &toml::Value,
    dir: &Path,
    key: &str,
) -> Result<relift_sysfiles::Loaded, BoxError> {
    let (file, ()) = required_system_file_with_checked(bound, g, dir, key, |_, _| Ok(()))?;
    Ok(file)
}

/// Checks a required file's guest-specific content before publishing its staged copy.
///
/// # Errors
/// As in [`system_file_with_checked`], or no file was selected.
pub fn required_system_file_with_checked<T>(
    bound: Option<&Path>,
    g: &toml::Value,
    dir: &Path,
    key: &str,
    check_format: impl FnOnce(&[u8], &Path) -> Result<T, BoxError>,
) -> Result<(relift_sysfiles::Loaded, T), BoxError> {
    if let Some(file) = system_file_with_checked(bound, g, dir, key, check_format)? {
        return Ok(file);
    }
    let slot = system_file_slot(g, key)?;
    Err(format!(
        "missing required system file game.{key}: supply the {} ({}) in relift.toml or pass --system-file {key} PATH; relift ships none",
        slot.name,
        slot.sizes.describe(),
    )
    .into())
}

/// Loads a required file with the current invocation's slot binding, if any.
///
/// # Errors
///
/// As in [`required_system_file_with`].
pub fn required_system_file(
    tk: &dyn Toolkit,
    g: &toml::Value,
    dir: &Path,
    key: &str,
) -> Result<relift_sysfiles::Loaded, BoxError> {
    required_system_file_with(tk.system_file(key).as_deref(), g, dir, key)
}

/// The SHA-256 of `data`.
#[must_use]
pub fn sha256(data: &[u8]) -> [u8; 32] {
    use sha2::{Digest as _, Sha256};
    Sha256::digest(data).into()
}

/// `bytes` as lowercase hex digits.
#[must_use]
pub fn hex(bytes: &[u8]) -> String {
    bytes.iter().map(|b| format!("{b:02x}")).collect()
}

/// The SHA-256 of `bytes` in lowercase hex.
#[must_use]
pub fn sha256_hex(bytes: &[u8]) -> String {
    hex(&sha256(bytes))
}

/// The program of a project's `[game]` table `g`: the bound `original`, or
/// the file `name` of the import directory `dir`, checked against
/// `game.program_sha256`.
///
/// # Errors
///
/// The binding is not absolute, there is no import directory, the file
/// cannot be read, or it does not match its pin.
pub fn read_program(
    g: &toml::Table,
    original: Option<&Path>,
    dir: Option<&Path>,
    name: &str,
) -> Result<Vec<u8>, BoxError> {
    let path = match original {
        Some(p) if p.is_absolute() => p.to_path_buf(),
        Some(_) => return Err("game.program binding must be absolute".into()),
        None => dir.ok_or("relift.toml has no game.import_dir")?.join(name),
    };
    let bytes =
        std::fs::read(&path).map_err(|e| format!("game.program {}: {e}", path.display()))?;
    if let Some(pin) = g.get("program_sha256") {
        let expected = pin
            .as_str()
            .ok_or("game.program_sha256 must be a SHA-256 string")?;
        if !expected.eq_ignore_ascii_case(&sha256_hex(&bytes)) {
            return Err(format!("{} does not match game.program_sha256", path.display()).into());
        }
    }
    Ok(bytes)
}

/// How lifted code is emitted.
#[derive(Clone, Copy, Debug)]
pub struct EmitSettings {
    /// Whether returns always go through the trampoline.
    pub trampoline: bool,
    /// Whether a cold copy is emitted.
    pub cold: bool,
    /// The bytes of C per shard.
    pub shard_bytes: usize,
}

/// How a guest checks a program bound with `--original game.program`
/// before anything is cached: whether it checks every binding (or only a
/// bound `game.program`), and the check.
#[derive(Clone, Copy)]
pub struct ProgramCheck {
    /// Whether the check runs for any binding, not only `game.program`.
    pub any_original: bool,
    /// The check.
    pub check: CheckFn,
}

/// The text of a header field, up to its first NUL, trimmed.
#[must_use]
pub fn header_text(b: &[u8]) -> String {
    let end = b.iter().position(|&c| c == 0).unwrap_or(b.len());
    String::from_utf8_lossy(&b[..end]).trim().to_string()
}

/// The self-description `info` of a handheld cartridge build: the
/// cartridge's identity and save (`hack`'s identity for a patched image),
/// named `name`, with the `settings` section, the input of `ports` and the
/// `mods` section.
#[must_use]
pub fn handheld_document(
    mut info: Info,
    name: &str,
    (id, save): (Identity, Save),
    settings: relift_info::Settings,
    ports: &PortSet,
    mods: relift_info::Mods,
    hack: Option<&Identity>,
) -> Info {
    info.identity = hack.map_or(id, Clone::clone);
    info.identity.names = std::iter::once(("default".to_string(), name.to_string())).collect();
    info.identity.default_language = info.identity.first_language();
    info.save = save;
    info.mods = mods;
    info.settings = settings;
    info.input = relift_input::input_section(ports);
    info
}

/// When a release build of a guest is packaged.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Package {
    /// For the host and for a cross target.
    Always,
    /// Only for a cross target; a host build leaves the program where it
    /// is.
    Cross,
    /// Never: the build is the program.
    Never,
}

/// What a build made.
pub struct Built {
    /// The program.
    pub exe: PathBuf,
    /// The ROM the save belongs next to.
    pub source: PathBuf,
    /// The title the game goes by, empty when it has none.
    pub title: String,
    /// Whether the program links the LLVM screen effects.
    pub screenfx_llvm: bool,
}

/// The runtime a guest's program compiles: its directories below the
/// runtime root, the include paths of lifted code and of the runtime, and
/// the name of the runtime object's cache.
pub struct Layers {
    /// The runtime directories the program compiles.
    pub dirs: &'static [&'static str],
    /// Runtime files the program compiles, one per line, before
    /// [`Layers::files`].
    pub source_manifest: &'static str,
    /// Runtime files the program compiles beside its directories.
    pub files: &'static [&'static str],
    /// The runtime directories copied into the cache before the build, so
    /// the runtime object is kept whatever path the runtime has; empty
    /// compiles the runtime where it is.
    pub mirror: &'static [&'static str],
    /// The include paths of lifted code.
    pub lifted_inc: &'static [&'static str],
    /// The include paths of the runtime and program files.
    pub rt_inc: &'static [&'static str],
    /// The optimization of lifted code.
    pub lifted_opt: &'static str,
    /// The optimization of lifted code in a release build, when it is not
    /// the release default.
    pub release_lifted_opt: Option<&'static str>,
    /// Compiler flags of this guest's lifted code.
    pub lifted_extra_flags: &'static [&'static str],
    /// Whether release lifted code omits line tables even when the host
    /// setting is on.
    pub omit_release_line_tables: bool,
    /// Whether cold copies are placed beyond the small-model runtime on
    /// x86-64 ELF.
    pub far_cold: bool,
    /// Whether oversized builds move all lifted code outside the small-model runtime.
    pub far_large: bool,
    /// Whether the layers include the A64 header, which needs 16-byte
    /// compare-and-swap on an x86-64 host.
    pub cx16: bool,
    /// Whether the lifted files of one directory (but `unit.c`) compile once
    /// into an object kept by content in the shared cache.
    pub share_lifted: bool,
    /// The name of the runtime object's cache.
    pub cache: &'static str,
    /// Whether a release build uses the release compiler (or the host's C
    /// compiler, as a dev build does).
    pub release_compiler: bool,
    /// Whether a cross build's backends include the Vulkan loader's
    /// libraries.
    pub cross_vk: bool,
    /// Whether the program links C++ code, and so the C++ library.
    pub cxx: bool,
    /// Whether the guest uses the game window and audio backends.
    pub game_backends: bool,
    /// The Windows system libraries the program links beside the runtime's.
    pub windows_system_libs: &'static [&'static str],
    /// Defines of lifted files, by whether the build is a release one.
    pub lifted_defines: fn(bool) -> Vec<String>,
    /// Defines of runtime and program files, by whether the build is a
    /// release one.
    pub rt_defines: fn(bool) -> Vec<String>,
    /// The optimization of one lifted file (its path and the C directory),
    /// when it is not the guest's `lifted_opt`.
    pub file_opt: fn(&Path, &Path) -> Option<&'static str>,
    /// Compiles the guest adds to the runtime object.
    pub runtime_extra: Option<RuntimeExtra>,
    /// Libraries the guest builds itself and the program links.
    pub libraries: Option<Libraries>,
    /// Runtime files, as paths below the runtime root, that the layers do
    /// not compile: another architecture's implementation of a file the
    /// layer picks one of.
    pub skip: &'static [&'static str],
}

fn no_defines(_: bool) -> Vec<String> {
    Vec::new()
}

fn guest_opt(_: &Path, _: &Path) -> Option<&'static str> {
    None
}

impl Layers {
    /// The layers of a guest that names nothing but its directories.
    pub const BASE: Layers = Layers {
        dirs: &[],
        source_manifest: "",
        files: &[],
        mirror: &[],
        lifted_inc: &[],
        rt_inc: &[],
        lifted_opt: "-O1",
        release_lifted_opt: None,
        lifted_extra_flags: &[],
        omit_release_line_tables: false,
        far_cold: false,
        far_large: false,
        cx16: false,
        share_lifted: false,
        cache: "",
        release_compiler: true,
        cross_vk: false,
        cxx: false,
        game_backends: true,
        windows_system_libs: &[],
        lifted_defines: no_defines,
        rt_defines: no_defines,
        file_opt: guest_opt,
        runtime_extra: None,
        libraries: None,
        skip: &[],
    };

    /// The optimization of lifted code in a release build or a dev one.
    #[must_use]
    pub fn lifted_opt_for(&self, release: bool) -> &'static str {
        match self.release_lifted_opt {
            Some(o) if release => o,
            _ if release => relift_build::RELEASE_LIFTED_OPT,
            _ => self.lifted_opt,
        }
    }

    /// The flags of lifted code: `base` with its `-O2` replaced by the
    /// guest's optimization, then the guest's own flags and the debug info
    /// of a host build.
    #[must_use]
    pub fn lifted_flags(
        &self,
        base: &[String],
        release: bool,
        cross: bool,
        line_tables: bool,
    ) -> Vec<String> {
        lifted_flags(
            base,
            self.lifted_opt_for(release),
            (self.lifted_extra_flags, self.omit_release_line_tables),
            release,
            cross,
            line_tables,
        )
    }
}

/// The flags of lifted code: `base` with its `-O2` replaced by `opt`, then
/// the guest's `extra` flags, the frame pointer and, for a host build, line
/// tables when `line_tables` is on and a release build does not omit them.
#[must_use]
pub fn lifted_flags(
    base: &[String],
    opt: &str,
    (extra, omit_release_line_tables): (&[&str], bool),
    release: bool,
    cross: bool,
    line_tables: bool,
) -> Vec<String> {
    let line_tables = line_tables && !(release && omit_release_line_tables);
    base.iter()
        .map(|f| if f == "-O2" { opt.into() } else { f.clone() })
        .chain(extra.iter().copied().map(String::from))
        .chain(
            ["-fno-omit-frame-pointer"]
                .into_iter()
                .chain((!cross).then_some(if line_tables {
                    "-gline-tables-only"
                } else {
                    "-g0"
                }))
                .map(String::from),
        )
        .collect()
}

/// Whether `key` is a well-formed setting key: lowercase words, digits,
/// underscores and dots, starting with a letter.
#[must_use]
pub fn key_ok(key: &str) -> bool {
    key.chars().next().is_some_and(|c| c.is_ascii_lowercase())
        && key
            .chars()
            .all(|c| c.is_ascii_lowercase() || c.is_ascii_digit() || c == '_' || c == '.')
}

/// The canonical form of `path` that the C compiler can search from. On
/// Windows `std::fs::canonicalize` returns a `\\?\` verbatim path, and
/// clang looks up a quoted `#include` beside the including file by
/// textual path, which fails for that form. A verbatim drive path is
/// turned back into the plain one only if it fits within Win32's legacy
/// `MAX_PATH` limit. Elsewhere this is `canonicalize`.
///
/// # Errors
///
/// As [`std::fs::canonicalize`].
pub fn canonical(path: impl AsRef<Path>) -> std::io::Result<PathBuf> {
    let p = std::fs::canonicalize(path)?;
    Ok(plain(p))
}

/// `p` without the verbatim prefix of [`canonical`] when the plain form
/// fits within `MAX_PATH`, which counts UTF-16 units with the terminating
/// NUL.
#[must_use]
pub fn plain(p: PathBuf) -> PathBuf {
    match p.to_str().and_then(|s| s.strip_prefix(r"\\?\")) {
        Some(rest) if is_drive_path(rest) && rest.encode_utf16().count() < 260 => {
            PathBuf::from(rest)
        }
        _ => p,
    }
}

fn is_drive_path(s: &str) -> bool {
    let b = s.as_bytes();
    b.len() >= 3 && b[0].is_ascii_alphabetic() && b[1] == b':' && (b[2] == b'\\' || b[2] == b'/')
}

/// The first `N` bytes of the file at `path` and its length, when it is a
/// file that long: a format's identifying bytes, read without the rest.
#[must_use]
pub fn header<const N: usize>(path: &Path) -> Option<([u8; N], u64)> {
    use std::io::Read;
    let meta = path.metadata().ok()?;
    if !meta.is_file() {
        return None;
    }
    let mut bytes = [0; N];
    std::fs::File::open(path)
        .ok()?
        .read_exact(&mut bytes)
        .ok()?;
    Some((bytes, meta.len()))
}

/// The original a cartridge project builds from: the imported file, or the
/// one `--original game.rom=PATH` binds for this invocation.
pub struct Cartridge {
    /// The file's bytes.
    pub bytes: Vec<u8>,
    /// Where the original came from.
    pub source: PathBuf,
    /// Whether the original is bound for this invocation.
    pub selected: bool,
    /// The project's `game.rom_sha256`.
    pub pin: Option<String>,
}

/// The command's services a stage builds with.
pub trait Toolkit {
    /// Whether this build requests lifted and native execution, respectively.
    fn execution(&self) -> Result<(bool, bool), BoxError> {
        Ok((true, false))
    }

    /// The import directory of the project at `project`.
    ///
    /// # Errors
    ///
    /// The settings name no usable directory.
    fn import_dir(&self, project: &Path) -> Result<PathBuf, BoxError>;

    /// Writes `stub` to `path` unless the file already has project content;
    /// whether it wrote.
    ///
    /// # Errors
    ///
    /// The file cannot be read or written.
    fn write_stub(&self, path: &Path, stub: &str) -> std::io::Result<bool>;

    /// The project file at `path` merged with its local overrides.
    ///
    /// # Errors
    ///
    /// The file cannot be read or parsed.
    fn merged(&self, path: &Path) -> Result<toml::Table, BoxError>;

    /// The import directory of the project's `[game]` table `game`: the
    /// bound one, `game.import_dir`, or the project's own.
    ///
    /// # Errors
    ///
    /// The settings name no usable directory.
    fn import_dir_of(&self, game: Option<&toml::Table>) -> Result<PathBuf, BoxError>;

    /// The import directory of the project in the working directory.
    ///
    /// # Errors
    ///
    /// `relift.toml` cannot be read, or the settings name no usable
    /// directory.
    fn project_import_dir(&self) -> Result<PathBuf, BoxError> {
        let game = self.merged(Path::new("relift.toml"))?;
        self.import_dir_of(game.get("game").and_then(toml::Value::as_table))
    }

    /// `dir` as `relift.toml` names it: relative to the cache root when it
    /// is below it.
    ///
    /// # Errors
    ///
    /// The settings name no usable cache root.
    fn import_dir_value(&self, dir: &Path) -> Result<String, BoxError>;

    /// The original bound to `slot` with `--original` for this invocation.
    fn original(&self, slot: &str) -> Option<PathBuf>;

    /// The user-supplied system file bound to `key` for this invocation.
    fn system_file(&self, _key: &str) -> Option<PathBuf> {
        None
    }

    /// An empty self-description of this relift's version.
    fn info(&self) -> Info;

    /// Whether the build is for a cross target.
    fn cross_requested(&self) -> bool;

    /// The project's `relift.toml`, as a cartridge project reads it.
    ///
    /// # Errors
    ///
    /// The file cannot be read or parsed.
    fn manifest(&self) -> Result<toml::Table, BoxError>;

    /// The original of the `[game]` table `game`: the file `name` of the
    /// import directory (`dir`, else `game.import_dir`), or the bound one.
    ///
    /// # Errors
    ///
    /// The binding does not fit the project, or the file cannot be read.
    fn cartridge(
        &self,
        game: &toml::Value,
        name: &str,
        dir: Option<&Path>,
    ) -> Result<Cartridge, BoxError>;

    /// Checks the `normalized` image of `cartridge` against its pin; its
    /// SHA-256.
    ///
    /// # Errors
    ///
    /// The image does not match `game.rom_sha256`.
    fn verify(&self, cartridge: &Cartridge, normalized: &[u8]) -> Result<[u8; 32], BoxError>;

    /// The project's name and its build directory for this host.
    ///
    /// # Errors
    ///
    /// The settings name no usable directory.
    fn project_out(&self) -> Result<(String, PathBuf), BoxError>;

    /// Finds the tools of the build's cross target, if it has one, for the
    /// program `name` reserving `reservation` bytes at start.
    ///
    /// # Errors
    ///
    /// The target's tools are missing.
    fn prepare_cross(&mut self, name: &str, reservation: u64) -> Result<(), BoxError>;

    /// The name of the prepared cross target, `None` for this host.
    fn cross_name(&self) -> Option<&'static str>;

    /// Whether the build's host, the prepared cross target or this machine,
    /// is weakly ordered (not x86), so x86 guest code lifts x86-TSO ordered.
    fn weakly_ordered(&self) -> bool;

    /// How the program enters.
    fn entry(&self) -> Entry;

    /// The file name of the program the build links.
    fn program(&self) -> String;

    /// The game's own settings of `relift.toml`.
    ///
    /// # Errors
    ///
    /// The file cannot be read or a setting is malformed.
    fn game_settings(&self) -> Result<Vec<Setting>, BoxError>;

    /// The self-description of a game named `name` on `platform` with the
    /// game's `settings` and the input `ports`.
    fn document(&self, name: &str, platform: &str, settings: Vec<Setting>, ports: &PortSet)
    -> Info;

    /// Takes the developer's defaults of the runtime settings `runtime`
    /// from `relift.toml`.
    ///
    /// # Errors
    ///
    /// A default is malformed.
    fn take_defaults(&self, runtime: &mut [Setting]) -> Result<Vec<(String, String)>, BoxError>;

    /// Stamps the kind of program and the CPU the build needs into `info`.
    ///
    /// # Errors
    ///
    /// `relift.toml` cannot be read or the CPU setting is not valid.
    fn stamp(&self, info: &mut Info) -> Result<(), BoxError>;

    /// Writes the C file that embeds `info` into `cdir`; its path.
    ///
    /// # Errors
    ///
    /// The file cannot be written.
    fn write_info(&self, cdir: &Path, info: &Info) -> Result<PathBuf, BoxError>;

    /// Writes the Windows resources of the program into `dir`, when the
    /// host is Windows; the file the link takes.
    ///
    /// # Errors
    ///
    /// The file cannot be written.
    fn winres(
        &self,
        dir: &Path,
        title: &str,
        icon: Option<&Icon>,
    ) -> std::io::Result<Option<PathBuf>>;

    /// The settings section of the game's `settings`: the runtime settings
    /// the guest's program reads, then the game's.
    fn settings_section(&self, game: Vec<Setting>) -> relift_info::Settings;

    /// How many jobs a build runs at once.
    fn jobs(&self) -> usize;

    /// The runtime root.
    ///
    /// # Errors
    ///
    /// The runtime cannot be found or unpacked.
    fn runtime_dir(&self) -> Result<PathBuf, BoxError>;

    /// The cache root.
    ///
    /// # Errors
    ///
    /// The settings name no usable cache root.
    fn cache_root(&self) -> Result<PathBuf, BoxError>;

    /// The hash of the lifting sources of the guest `key`, which keys its
    /// lift cache, when this relift computed one for it.
    fn lift_hash(&self, key: &str) -> Option<&'static str>;

    /// The prebuilt static library the launcher handed over in the
    /// environment variable `env` for the component `component` (its slug and
    /// the library's file name) with exactly `features`, unpacked below
    /// `root`; `None` when none was handed over.
    ///
    /// # Errors
    ///
    /// The handoff does not match this relift, its target or its features,
    /// or the archive cannot be unpacked.
    fn managed_library(
        &self,
        env: &'static str,
        component: (&str, &'static str),
        features: &[&str],
        root: &Path,
    ) -> Result<Option<PathBuf>, BoxError>;

    /// Checks a dump's `id` (its title id and version) against the pin of
    /// the project table `pin` for the guest `key`.
    ///
    /// # Errors
    ///
    /// The dump is another game or version than the project pins.
    fn check_pin(&self, pin: &toml::Table, key: &str, id: (&str, u32)) -> Result<(), String>;

    /// The settings screen's fields of the runtime setting `key`.
    fn runtime_ui(&self, key: &str) -> relift_info::SettingUi;

    /// The most bytes of C per C function of the cold copy, when the build
    /// emits one.
    fn cold_piece_bytes(&self) -> Option<usize>;

    /// The icon of a `width` by `height` RGBA image.
    fn icon_from_rgba(&self, width: u32, height: u32, rgba: &[u8]) -> Option<Icon>;

    /// The hint list of `relift.toml`: module, offset and optional bank, in order.
    ///
    /// # Errors
    ///
    /// The file cannot be read or the list does not parse.
    fn code_hints(&self) -> Result<Vec<Hint>, BoxError>;

    /// Flat module names and offsets for stages without banks.
    ///
    /// # Errors
    ///
    /// The file cannot be read or a bank was supplied for a flat module.
    fn hints(&self) -> Result<Vec<(String, u64)>, BoxError> {
        self.code_hints()?
            .into_iter()
            .map(|hint| {
                if hint.bank.is_some() {
                    return Err(format!(
                        "Hint {} names a bank in a module without banks.",
                        hint.text()
                    )
                    .into());
                }
                Ok((hint.module, hint.offset))
            })
            .collect()
    }

    /// The project's bundled hook mods for `cpu`, over the code `modules`.
    ///
    /// # Errors
    ///
    /// A mod cannot be read or does not fit `cpu`.
    fn hook_mods(&self, cpu: HookCpu, modules: &[&str]) -> Result<Box<dyn HookMods>, BoxError>;

    /// `rom` with the patches `mods` applied in order, the patched image's
    /// identity (by `identity`) when there was one, and the code half of the
    /// `mods` section.
    ///
    /// # Errors
    ///
    /// A patch cannot be read or does not apply.
    fn patch_rom(
        &self,
        rom: Vec<u8>,
        mods: &[PathBuf],
        identity: RomIdentity,
        ui: &mut Ui,
    ) -> Result<(Vec<u8>, Option<Identity>, relift_info::Mods), BoxError>;

    /// Whether the build is the `wasm32-wasip1` program.
    fn wasi(&self) -> bool;

    /// Every original bound with `--original` for this invocation, by slot.
    fn originals(&self) -> std::collections::BTreeMap<String, PathBuf>;

    /// How lifted code is emitted: whether returns always go through the
    /// trampoline, whether a cold copy is emitted, and the bytes of C per
    /// shard.
    fn emit_settings(&self) -> EmitSettings;

    /// The desktop entry of the program at `program` (in its folder, its
    /// `share/applications` or the sysroot's), and whether it was found in
    /// the sysroot.
    fn desktop_entry(&self, program: &Path, sysroot: Option<&Path>) -> Option<(PathBuf, bool)>;

    /// The file a dev program logs its lifted functions that write their own
    /// code to, relative to the project.
    fn interpret_log(&self) -> &'static str;

    /// Moves the logged self-writing functions inside the `modules` (name,
    /// base, size) into `relift.toml`'s `[interpret]` table; the table's
    /// entries as guest addresses.
    ///
    /// # Errors
    ///
    /// A file cannot be read, parsed or written.
    fn interpret_update(&self, modules: &[(String, u64, u64)]) -> Result<Vec<u64>, BoxError>;

    /// The run-time code engine's static library with the CPU frontend
    /// `feature`, for this host or the cross target, built from the
    /// runtime root `rt` when no prebuilt one was handed over.
    ///
    /// # Errors
    ///
    /// The library cannot be found or built.
    fn rtcode_library(&self, rt: &Path, feature: &str) -> Result<PathBuf, BoxError>;

    /// The code map of `module` (hot entries `hot`, the `cold` functions)
    /// as C with the names `(sym, hot unit, cold unit, module name)`, and
    /// its census line.
    ///
    /// # Errors
    ///
    /// A word left a trap holds an instruction: coverage is not total.
    fn code_map_c(
        &self,
        fe: &dyn relift_guest::Frontend,
        module: &relift_guest::Module,
        code: (
            &std::collections::BTreeSet<u64>,
            &[&relift_analyze::Outline],
        ),
        names: (&str, &str, &str, &str),
    ) -> Result<(String, String), String>;

    /// The standalone command target the build is for, when it is one: the
    /// one named for this invocation, or an Android cross target's name.
    ///
    /// # Errors
    ///
    /// The cross target has no standalone command launcher.
    fn command_name(&self) -> Result<Option<String>, BoxError>;

    /// Finds the compiler and libraries of the standalone command target,
    /// when the build is for one; [`Toolkit::compile`] and
    /// [`Toolkit::program`] then build and name its program.
    ///
    /// # Errors
    ///
    /// The target is unknown or its tools are missing.
    fn prepare_command(&mut self) -> Result<(), BoxError>;

    /// Writes the runtime's license notices beside the program `exe`, when
    /// it is a Windows program, with those of the LLVM screen effects when
    /// it links them.
    ///
    /// # Errors
    ///
    /// The notices cannot be written.
    fn notices_beside(&self, exe: &Path, screenfx_llvm: bool) -> Result<(), BoxError>;

    /// Whether any original is bound with `--original` for this invocation.
    fn originals_bound(&self) -> bool;

    /// Whether this host can compile and link a `wasm32-wasip1` program.
    fn wasi_can_compile(&self) -> bool;

    /// zig, the compiler of a `wasm32-wasip1` program, when it is found.
    fn zig(&self) -> Option<PathBuf>;

    /// The shared console sources of a `wasm32-wasip1` program, below the
    /// runtime root `runtime`.
    fn wasi_console_sources(&self, runtime: &Path) -> Vec<PathBuf>;

    /// Links `inputs` and the libraries `extras` with the compiler command
    /// `cc`, working in `work`, into the module `exe`.
    ///
    /// # Errors
    ///
    /// The compile or the link fails.
    fn wasi_link(
        &self,
        cc: &mut std::process::Command,
        work: &Path,
        inputs: &[PathBuf],
        extras: &[PathBuf],
        exe: &Path,
    ) -> Result<(), BoxError>;

    /// The C that names the save of a `wasm32-wasip1` program of `guest`
    /// built from `rom`.
    fn wasi_save_marker(&self, guest: &str, rom: &[u8]) -> String;

    /// Writes the C of the game's `settings` for a `wasm32-wasip1`
    /// program into `dir`; its path.
    ///
    /// # Errors
    ///
    /// The file cannot be written.
    fn wasi_settings(&self, dir: &Path, settings: &[Setting]) -> Result<PathBuf, BoxError>;

    /// Compiles and links the `wasm32-wasip1` program of `files` (the
    /// build directory, the lifted files and the program files) with
    /// `runtime` on `host`; the module, or `None` when this host cannot run
    /// a C compiler.
    ///
    /// # Errors
    ///
    /// A tool is missing, or a compile or the link fails.
    fn compile_wasi(
        &self,
        files: (&Path, &[PathBuf], &[PathBuf]),
        host: WasiHost,
        runtime: &WasiRuntime<'_>,
    ) -> Result<Option<PathBuf>, BoxError>;

    /// The C of the game's `settings` and the developer's `defaults`.
    fn settings_c(&self, settings: &[Setting], defaults: &[(String, String)]) -> String;

    /// Compiles the lifted and program `files` with the runtime `layers`
    /// and links the program, with `dirs` the build directory and its C
    /// directory, a `release` build or not; whether it links the LLVM
    /// screen effects.
    ///
    /// # Errors
    ///
    /// A tool is missing, or a compile or the link fails.
    fn compile(
        &self,
        dirs: (&Path, &Path),
        files: (&[PathBuf], &[PathBuf]),
        layers: &Layers,
        release: bool,
        ui: &mut Ui,
    ) -> Result<bool, BoxError> {
        self.compile_with(dirs, files, layers, (None, &[]), release, ui)
    }

    /// As [`Toolkit::compile`], with `extras` an include folder of the
    /// program's files and libraries the program links, both built by the
    /// stage.
    ///
    /// # Errors
    ///
    /// A tool is missing, or a compile or the link fails.
    fn compile_with(
        &self,
        dirs: (&Path, &Path),
        files: (&[PathBuf], &[PathBuf]),
        layers: &Layers,
        extras: (Option<&Path>, &[PathBuf]),
        release: bool,
        ui: &mut Ui,
    ) -> Result<bool, BoxError>;
}

/// Imports a guest's input: the input, the sysroot with its extra files,
/// and the progress display.
pub type ImportFn =
    fn(&mut dyn Toolkit, &Path, (Option<&Path>, &[String]), &mut Ui) -> Result<(), BoxError>;

/// Validates an explicitly chosen input without relying on its filename.
pub type InputCheck = fn(&Path) -> Result<(), BoxError>;

/// Selects an alternate import stage using the input and any explicit guest key.
pub type ImportRoute = fn(&Path, Option<&str>) -> Result<Option<&'static str>, BoxError>;

/// Builds a guest's project with the mods given, as a release build or not.
pub type BuildFn = fn(&mut dyn Toolkit, &[PathBuf], bool, &mut Ui) -> Result<Built, BoxError>;

/// Builds the dev program and runs it with the arguments given; its exit
/// code.
pub type RunFn = fn(&mut dyn Toolkit, &[String], &mut Ui) -> Result<i32, BoxError>;

/// Checks the original bound for this invocation before anything is cached.
pub type CheckFn = fn(&mut dyn Toolkit) -> Result<(), BoxError>;

/// One guest's stage: what it imports, builds and runs.
pub struct Stage {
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
    /// Whether `relift build --target` names a standalone command target
    /// (a host's command line program) rather than a cross target.
    pub commands: bool,
    /// Whether the import takes a companion medium (`--disk`), which comes
    /// in the sysroot slot.
    pub companion: bool,
    /// Whether `path` is this guest's input.
    pub is_input: fn(&Path) -> bool,
    /// Imports `path` into the project in the working directory, with the
    /// sysroot when [`Stage::sysroot`].
    pub import: ImportFn,
    /// Builds the project in the working directory.
    pub build: BuildFn,
    /// Builds the dev program and runs it.
    pub run: RunFn,
    /// Checks an original bound with `--original`, for a guest that takes
    /// one.
    pub check_original: Option<CheckFn>,
    /// The runtime of the guest's `wasm32-wasip1` program, for a guest that
    /// builds one.
    pub wasi: Option<&'static WasiRuntime<'static>>,
    /// Whether the `wasm32-wasip1` program is a standalone release command
    /// rather than a cartridge with the web viewer, `--dev` and mods.
    pub wasi_command: bool,
    /// The module a stop report's target becomes a hint of, for a guest
    /// that reads hints.
    pub root_module: Option<RootModule>,
    /// How the guest takes ROM patches, for a guest that does.
    pub rom_patches: Option<RomPatches>,
    /// The runtime settings the guest's program declares beside the
    /// command's, each with the settings screen's fields the function given
    /// returns for its key.
    pub runtime_settings: Option<RuntimeSettingsFn>,
    /// The file of the project where a dev program adds the code it ran
    /// without lifted code, for a guest that learns.
    pub learned_file: Option<LearnedFileFn>,
    /// The verified size of the cartridge `rom+` hook offsets must stay
    /// below, for a guest whose hooks name ROM offsets.
    pub rom_len: Option<RomLenFn>,
    /// Checks a program bound with `--original game.program`, for a guest
    /// that takes one.
    pub program_check: Option<ProgramCheck>,
    /// The include folders a bundled mod's C compiles with, below the
    /// runtime root, for a guest whose mods are C.
    pub mod_includes: Option<&'static [&'static str]>,
    /// Imports `path` with system data from a folder (`--system-data`,
    /// `--replace-system-data`), for a guest that takes it.
    pub system_data: Option<SystemDataFn>,
}

/// Imports a guest's input with the system data of a folder: the input,
/// the folder and whether a different copy may be replaced, and the
/// progress display.
pub type SystemDataFn = fn(&mut dyn Toolkit, &Path, (&Path, bool), &mut Ui) -> Result<(), BoxError>;

/// The verified size of the project's cartridge.
pub type RomLenFn = fn(&mut dyn Toolkit) -> Result<u64, BoxError>;

/// The learned file of the project in the working directory.
pub type LearnedFileFn = fn(&mut dyn Toolkit) -> Result<PathBuf, BoxError>;

/// Lists a guest's runtime settings, with the settings screen's fields of
/// each key.
pub type RuntimeSettingsFn = fn(&dyn Fn(&str) -> relift_info::SettingUi) -> Vec<Setting>;

/// Shared screen color choice for guests that call `rl_settings_declare_monochrome`.
#[must_use]
pub fn monochrome_settings(ui: &dyn Fn(&str) -> relift_info::SettingUi) -> Vec<Setting> {
    let key = "picture.monochrome_palette";
    vec![Setting {
        key: key.into(),
        label: "Screen colors".into(),
        description: "Use the original screen tint or show the picture in black and white.".into(),
        apply: relift_info::Apply::Live,
        default: "original".into(),
        kind: relift_info::SettingKind::Enum {
            choices: ["original", "grayscale"].map(String::from).into(),
        },
        ui: ui(key),
    }]
}
