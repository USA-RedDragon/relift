//! Resolve original inputs without modifying a shared project.
use crate::platform::Files;
use relift_nds_formats::checksum::parse_sha256;
use sha2::{Digest, Sha256};
use std::io;
use std::path::{Path, PathBuf};

/// Resolve and verify a DS image for a project folder or `relift.toml`.
/// Picker paths are in the caller's file namespace, not relative to the recipe.
/// Run off the UI thread: checking the pin requires reading the whole image.
/// `None` leaves a legacy unpinned import to the CLI; an explicit selection
/// always requires a valid digest.
pub fn resolve_nds_input(
    files: &dyn Files,
    project: &Path,
    selected: Option<&Path>,
) -> io::Result<Option<PathBuf>> {
    resolve(files, project, selected).map_err(|err| match err {
        Failure::Invalid(e) | Failure::Read(e) | Failure::Missing(e) => e,
        Failure::Mismatch => io::Error::new(
            io::ErrorKind::InvalidData,
            "DS image SHA-256 does not match game.rom_sha256",
        ),
    })
}

/// Keep the reason for failure until the caller chooses a UI or I/O diagnostic.
#[derive(Debug)]
pub enum InputError {
    Invalid(io::Error),
    Read(io::Error),
    Missing(io::Error),
    Mismatch,
}

impl std::fmt::Display for InputError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Self::Invalid(e) | Self::Read(e) | Self::Missing(e) => e.fmt(f),
            Self::Mismatch => {
                f.write_str("Original input does not match the expected format or SHA-256 digest")
            }
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum InputKind {
    File,
    Directory,
}

/// One logical input, not one prompt per alternative path. Only a SHA-256
/// pin establishes byte identity. Format checks are not proof of revision.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct InputRequirement {
    pub key: String,
    pub kind: InputKind,
    pub candidates: Vec<PathBuf>,
    pub sha256: Option<[u8; 32]>,
    format: String,
    revision: Option<(usize, u8)>,
    linux_import: Option<PathBuf>,
    linux_program_sha256: Option<[u8; 32]>,
}

pub(crate) use InputError as Failure;

fn invalid(key: &str) -> InputError {
    InputError::Invalid(io::Error::new(
        io::ErrorKind::InvalidData,
        format!("Invalid or missing {key}"),
    ))
}

fn string(value: &toml::Value) -> Result<&str, InputError> {
    value
        .as_str()
        .filter(|s| !s.trim().is_empty())
        .ok_or_else(|| invalid("input path or guest"))
}

fn game_pin(game: &toml::Table, key: &str) -> Result<Option<[u8; 32]>, InputError> {
    game.get(key)
        .map(|value| {
            value
                .as_str()
                .filter(|s| s.bytes().all(|b| b.is_ascii_hexdigit()))
                .and_then(parse_sha256)
                .ok_or_else(|| invalid(&format!("SHA-256 in game.{key}")))
        })
        .transpose()
}

// Match projectfile::merged: replace arrays/scalars as units, merge tables
// recursively. Settings (notably cache-dir) come only from the shared file.
fn overlay(base: &mut toml::Table, local: toml::Table) {
    for (key, value) in local {
        match (base.get_mut(&key), value) {
            (Some(toml::Value::Table(table)), toml::Value::Table(other)) => overlay(table, other),
            (_, value) => {
                base.insert(key, value);
            }
        }
    }
}

fn document(files: &dyn Files, dir: &Path) -> Result<toml::Table, InputError> {
    let read = |path: &Path| -> Result<toml::Table, InputError> {
        if !files.safe_input(path) {
            return Err(invalid("project manifest path"));
        }
        let bytes = files.read(path).map_err(|e| {
            Failure::Read(io::Error::new(e.kind(), format!("{}: {e}", path.display())))
        })?;
        toml::from_slice(&bytes).map_err(|e| {
            Failure::Invalid(io::Error::new(
                io::ErrorKind::InvalidData,
                format!("{}: {e}", path.display()),
            ))
        })
    };
    let mut doc = read(&dir.join("relift.toml"))?;
    let path = dir.join("relift.local.toml");
    if files.safe_input(&path) && !files.is_dir(&path) {
        match read(&path) {
            Ok(mut local) => {
                local.remove("cache-dir");
                // A local path may locate the shared input. It must not replace
                // the identity the CLI checks against the shared manifest.
                if let Some(game) = local.get_mut("game").and_then(toml::Value::as_table_mut) {
                    for field in [
                        "guest",
                        "rom_sha256",
                        "program_sha256",
                        "xbe_sha256",
                        "version",
                    ] {
                        game.remove(field);
                    }
                }
                overlay(&mut doc, local);
            }
            Err(Failure::Read(e)) if e.kind() == io::ErrorKind::NotFound => (),
            Err(e) => return Err(e),
        }
    }
    if doc.contains_key("game") && doc.contains_key("library") {
        return Err(invalid("mixed game and library"));
    }
    Ok(doc)
}

// Same precedence as CLI settings and import::cache_root, without changing
// process cwd or requiring a native filesystem for staged projects.
pub(crate) fn cache_root(
    dir: &Path,
    doc: &toml::Table,
    flag: Option<&Path>,
    env: impl Fn(&str) -> Option<PathBuf>,
) -> Option<PathBuf> {
    let configured = flag
        .map(Path::to_owned)
        .or_else(|| env("RELIFT_CACHE_DIR"))
        .or_else(|| bundled(Path::new(""), doc.get("cache-dir")?.as_str()?));
    let nonempty = |p: &PathBuf| !p.as_os_str().is_empty();
    configured
        .filter(nonempty)
        .or_else(|| {
            env("XDG_CACHE_HOME")
                .filter(nonempty)
                .map(|p| p.join("relift"))
        })
        .or_else(|| {
            env("LOCALAPPDATA")
                .filter(nonempty)
                .map(|p| p.join("relift/cache"))
        })
        .or_else(|| {
            env("HOME")
                .filter(nonempty)
                .map(|p| p.join(".cache/relift"))
        })
        .map(|p| dir.join(p))
}

/// Read declarations without opening any candidate or rewriting the recipe.
/// An implicit import alone does not create a prompt.
pub fn project_inputs(
    files: &dyn Files,
    project: &Path,
) -> Result<Vec<InputRequirement>, InputError> {
    // Both web build entry points set this flag and preopen /cache.
    let cache = cfg!(target_arch = "wasm32").then(|| Path::new("/cache"));
    project_inputs_with_cache(files, project, cache)
}

pub(crate) fn declared_originals(files: &dyn Files, project: &Path) -> io::Result<Vec<PathBuf>> {
    let cache = cfg!(target_arch = "wasm32").then(|| Path::new("/cache"));
    let mut inputs = project_inputs_with_cache(files, project, cache)
        .map_err(|error| io::Error::other(error.to_string()))?;
    if files.exists(&project.join("relift.local.toml")) {
        let base: toml::Table = toml::from_slice(&files.read(&project.join("relift.toml"))?)
            .map_err(io::Error::other)?;
        inputs.extend(
            inputs_in_document(files, project, &base, cache)
                .map_err(|error| io::Error::other(error.to_string()))?,
        );
    }
    Ok(inputs
        .into_iter()
        .flat_map(|input| input.candidates.into_iter().chain(input.linux_import))
        .filter_map(|path| path.strip_prefix(project).ok().map(Path::to_owned))
        .collect())
}

/// As [`project_inputs`], with the command's explicit `--cache-dir`, if any.
pub fn project_inputs_with_cache(
    files: &dyn Files,
    project: &Path,
    cache_dir: Option<&Path>,
) -> Result<Vec<InputRequirement>, InputError> {
    let dir = crate::inspect::project_dir(files, project);
    let doc = document(files, dir)?;
    inputs_in_document(files, dir, &doc, cache_dir)
}

fn inputs_in_document(
    files: &dyn Files,
    dir: &Path,
    doc: &toml::Table,
    cache_dir: Option<&Path>,
) -> Result<Vec<InputRequirement>, InputError> {
    if let Some(lib) = doc.get("library") {
        let mut out = Vec::new();
        if let Some(libs) = lib.as_array() {
            if libs.is_empty() {
                return Err(invalid("library"));
            }
            for (i, entry) in libs.iter().enumerate() {
                library_inputs(dir, entry, &format!("library[{i}]"), &mut out)?;
            }
        } else {
            library_inputs(dir, lib, "library", &mut out)?;
        }
        return Ok(out);
    }
    let game = doc
        .get("game")
        .and_then(toml::Value::as_table)
        .ok_or_else(|| invalid("game"))?;
    let guest = game
        .get("guest")
        .map(string)
        .transpose()?
        .unwrap_or("switch");
    let cache = cache_root(dir, doc, cache_dir, |k| {
        std::env::var_os(k).map(PathBuf::from)
    });
    game_inputs(dir, game, guest, cache.as_deref(), files)
}

// A recipe names files in its own tree. Outside paths are hints for the
// picker, not permission to inspect a host file or another browser upload.
fn bundled(dir: &Path, name: &str) -> Option<PathBuf> {
    let path = Path::new(name);
    if name.contains(['\\', ':', '\0'])
        || path.components().any(|part| {
            !matches!(
                part,
                std::path::Component::Normal(_) | std::path::Component::CurDir
            )
        })
    {
        return None;
    }
    Some(dir.join(path))
}

fn library_inputs(
    dir: &Path,
    lib: &toml::Value,
    prefix: &str,
    out: &mut Vec<InputRequirement>,
) -> Result<(), InputError> {
    let guest = string(lib.get("guest").ok_or_else(|| invalid("library.guest"))?)?;
    let mut add = |key: &str, value: &toml::Value, format: &str| -> Result<(), InputError> {
        out.push(InputRequirement {
            key: format!("{prefix}.{key}"),
            kind: InputKind::File,
            candidates: bundled(dir, string(value)?).into_iter().collect(),
            sha256: None,
            format: format.into(),
            revision: None,
            linux_import: None,
            linux_program_sha256: None,
        });
        Ok(())
    };
    add(
        "root",
        lib.get("root").ok_or_else(|| invalid("library.root"))?,
        guest,
    )?;
    let namespace = string(
        lib.get("namespace")
            .ok_or_else(|| invalid("library.namespace"))?,
    )?;
    add(
        "abi",
        lib.get("abi").ok_or_else(|| invalid("library.abi"))?,
        &format!("abi:{namespace}"),
    )?;
    if let Some(peers) = lib.get("peers") {
        for (i, peer) in peers
            .as_array()
            .ok_or_else(|| invalid("library.peers"))?
            .iter()
            .enumerate()
        {
            add(&format!("peers[{i}]"), peer, guest)?;
        }
    }
    if let Some(roots) = lib.get("trust-roots") {
        add("trust-roots", roots, "data")?;
    }
    Ok(())
}

/// The slots of a project: its cartridge and, for a Nintendo 64 title that
/// carries a 64DD disk, the disk. A disk-only title has no cartridge slot.
fn game_inputs(
    dir: &Path,
    game: &toml::Table,
    guest: &str,
    cache: Option<&Path>,
    files: &dyn Files,
) -> Result<Vec<InputRequirement>, InputError> {
    if guest != "n64" || !game.contains_key("disk_sha256") {
        return cartridge_inputs(dir, game, guest, cache, files);
    }
    let pin = game["disk_sha256"]
        .as_str()
        .filter(|s| s.bytes().all(|b| b.is_ascii_hexdigit()))
        .and_then(parse_sha256)
        .ok_or_else(|| invalid("SHA-256 in game.disk_sha256"))?;
    let mut candidates: Vec<_> = game
        .get("import_dir")
        .map(string)
        .transpose()?
        .and_then(|name| bundled(dir, name))
        .into_iter()
        .map(|import| import.join("disk.n64dd"))
        .collect();
    if let Some(disk) = game.get("disk").map(string).transpose()? {
        candidates.extend(bundled(dir, disk));
    }
    let disk = InputRequirement {
        key: "game.disk".into(),
        kind: InputKind::File,
        candidates,
        sha256: Some(pin),
        format: "data".into(),
        revision: None,
        linux_import: None,
        linux_program_sha256: None,
    };
    let mut more = Vec::new();
    if let Some(list) = game.get("disks") {
        let list = list
            .as_array()
            .ok_or_else(|| invalid("game.disks array of { path, sha256 } tables"))?;
        for (i, entry) in list.iter().enumerate() {
            let n = i + 2;
            let pin = entry
                .get("sha256")
                .and_then(toml::Value::as_str)
                .filter(|s| s.bytes().all(|b| b.is_ascii_hexdigit()))
                .and_then(parse_sha256)
                .ok_or_else(|| invalid("SHA-256 in game.disks"))?;
            let mut candidates: Vec<_> = game
                .get("import_dir")
                .map(string)
                .transpose()?
                .and_then(|name| bundled(dir, name))
                .into_iter()
                .map(|import| import.join(format!("disk{n}.n64dd")))
                .collect();
            if let Some(path) = entry.get("path").and_then(toml::Value::as_str) {
                candidates.extend(bundled(dir, path));
            }
            more.push(InputRequirement {
                key: format!("game.disk{n}"),
                kind: InputKind::File,
                candidates,
                sha256: Some(pin),
                format: "data".into(),
                revision: None,
                linux_import: None,
                linux_program_sha256: None,
            });
        }
    }
    let mut inputs = if game.contains_key("rom_sha256") {
        cartridge_inputs(dir, game, guest, cache, files)?
    } else {
        Vec::new()
    };
    inputs.push(disk);
    inputs.extend(more);
    Ok(inputs)
}

fn cartridge_inputs(
    dir: &Path,
    game: &toml::Table,
    guest: &str,
    cache: Option<&Path>,
    files: &dyn Files,
) -> Result<Vec<InputRequirement>, InputError> {
    // Only the CLI consumers of import_dir_of use cache-relative paths.
    // Other manifests store an absolute import or a path relative to cwd.
    let cached_import = matches!(
        guest,
        "gb" | "switch" | "gc" | "wasm" | "ps1" | "ps3" | "segacd" | "xbox"
    );
    let import_name = game.get("import_dir").map(string).transpose()?;
    let local_import = import_name.and_then(|name| bundled(dir, name));
    let import = if cached_import {
        import_name.and_then(|name| bundled(cache?, name))
    } else {
        local_import.clone()
    };
    let (key, names): (&str, &[&str]) = match guest {
        "nds" => ("rom", &["rom.nds"]),
        "gb" => ("rom", &["rom.gb"]),
        "gba" => ("rom", &["rom.gba"]),
        "n64" => ("rom", &["rom.z64"]),
        "pokemini" => ("rom", &["rom.min"]),
        "sms" | "ngp" | "vb" | "odyssey2" | "channelf" | "supervision" | "c64" | "pce"
        | "vectrex" | "genesis" => ("rom", &["rom.bin"]),
        "orbis" | "vita" => ("rom", &["eboot.bin"]),
        "java" => ("rom", &["suite.jar"]),
        "3ds" => ("rom", &["program.3dsx", "program.cxi"]),
        "ps3" => ("program", &["EBOOT.ELF"]),
        "ios" => {
            let mut input = import_directory(guest, local_import);
            input.sha256 = game_pin(game, "program_sha256")?;
            return Ok(vec![input]);
        }
        "linux" | "macos" => ("program", &["program"]),
        "segacd" => {
            return Ok(vec![InputRequirement {
                key: "game.disc".into(),
                kind: InputKind::File,
                candidates: game
                    .get("disc")
                    .map(string)
                    .transpose()?
                    .and_then(|source| bundled(dir, source))
                    .into_iter()
                    .collect(),
                sha256: None,
                format: guest.into(),
                revision: None,
                linux_import: None,
                linux_program_sha256: None,
            }]);
        }
        "ps1" if game.contains_key("disc") => {
            return Ok(vec![InputRequirement {
                key: "game.disc".into(),
                kind: InputKind::File,
                candidates: bundled(dir, string(&game["disc"])?).into_iter().collect(),
                sha256: None,
                format: guest.into(),
                revision: None,
                linux_import: None,
                linux_program_sha256: None,
            }]);
        }
        "windows" | "switch" | "gc" | "wasm" | "ps1" | "xbox" => {
            let mut input = import_directory(guest, import);
            if guest == "xbox" {
                input.sha256 = game_pin(game, "xbe_sha256")?;
            }
            if import_name.is_none() && input.sha256.is_none() {
                return Ok(Vec::new());
            }
            input.candidates.extend(local_import);
            return Ok(vec![input]);
        }
        _ => return Err(invalid("game.guest")),
    };
    let cached = names[0];
    let format = if matches!(
        guest,
        "ngp"
            | "vb"
            | "odyssey2"
            | "channelf"
            | "3ds"
            | "ps3"
            | "orbis"
            | "supervision"
            | "c64"
            | "pokemini"
            | "pce"
            | "vectrex"
            | "java"
            | "vita"
    ) {
        "data"
    } else {
        guest
    };
    let sha256 = game_pin(game, &format!("{key}_sha256"))?;
    let original = game.get(key).map(string).transpose()?;
    // An absolute executable path names the guest's filesystem, not the host's.
    // Keep the slot even when there is no safe automatic candidate.
    let declared = original.is_some();
    let original = original.and_then(|name| bundled(dir, name));
    let import_only = files.reviews_originals() && key == "rom" && sha256.is_none();
    // The GB CLI derives a default only if import_dir was omitted. Never
    // substitute that default for a rejected explicit path without a pin.
    let import = import.or_else(|| {
        if guest != "gb" || (import_only && import_name.is_some()) {
            return None;
        }
        Some(
            cache?
                .join("projects")
                .join(dir.file_name()?)
                .join("import"),
        )
    });
    if !declared && sha256.is_none() && import_name.is_none() {
        // A bare GB recipe still builds from the default cache. Review that
        // copy silently, without introducing a picker for an absent import.
        if !import_only
            || !import.as_ref().is_some_and(|dir| {
                let path = dir.join(cached);
                files.safe_input(&path) && !files.is_dir(&path) && files.len(&path).is_ok()
            })
        {
            return Ok(Vec::new());
        }
    }
    let revision = match guest {
        "gb" => Some(0x14c),
        "gba" => Some(0xbc),
        "nds" => Some(0x1e),
        "n64" => Some(0x3f),
        _ => None,
    }
    .zip(game.get("version"))
    .map(|(offset, value)| {
        let version = value
            .as_integer()
            .and_then(|n| u8::try_from(n).ok())
            .ok_or_else(|| invalid("game.version"))?;
        Ok::<_, InputError>((offset, version))
    })
    .transpose()?;
    let mut candidates: Vec<_> = import
        .into_iter()
        .flat_map(|p| names.iter().map(move |name| p.join(name)))
        .collect();
    // Without a pin the native CLI cannot accept --original. It reads only
    // the import copy; game.rom is source metadata, not a fallback.
    if !import_only {
        if let Some(original) = original {
            candidates.push(original);
        } else if cached_import {
            if let Some(local) = &local_import {
                candidates.extend(names.iter().map(|name| local.join(name)));
            }
        }
    }
    let mut inputs = vec![InputRequirement {
        key: format!("game.{key}"),
        kind: InputKind::File,
        candidates,
        sha256,
        format: format.into(),
        revision,
        linux_import: local_import.clone().filter(|_| guest == "linux"),
        linux_program_sha256: None,
    }];
    if guest == "macos" {
        inputs.push(import_directory(guest, local_import));
    }
    Ok(inputs)
}

fn import_directory(guest: &str, candidate: Option<PathBuf>) -> InputRequirement {
    InputRequirement {
        key: "game.import_dir".into(),
        kind: InputKind::Directory,
        candidates: candidate.into_iter().collect(),
        sha256: None,
        format: guest.into(),
        revision: None,
        linux_import: None,
        linux_program_sha256: None,
    }
}

fn input_error(e: io::Error) -> InputError {
    match e.kind() {
        io::ErrorKind::NotFound => Failure::Missing(e),
        _ => Failure::Read(e),
    }
}

/// Resolve a slot on the verification worker or at build time. The program
/// actually chosen determines whether a Linux import is needed, not the
/// presence of a stale import_dir or PT_DYNAMIC alone (static PIE).
pub(crate) fn resolve_slot(
    files: &dyn Files,
    inputs: &mut Vec<InputRequirement>,
    index: usize,
    selected: Option<&Path>,
) -> Result<PathBuf, InputError> {
    let input = &inputs[index];
    let path = input.resolve(files, selected)?;
    if input.is_linux_program() {
        let candidate = input.linux_import.clone();
        let bytes = files.read(&path).map_err(input_error)?;
        inputs.truncate(1);
        if needs_modules(&bytes) {
            let mut directory = import_directory("linux", candidate);
            // Reject stale automatic imports here so the picker can recover.
            // This is an association check, not a recipe pin on the directory.
            directory.linux_program_sha256 = Some(Sha256::digest(&bytes).into());
            inputs.push(directory);
        }
    }
    Ok(path)
}

// Format validation beyond the launcher's magic check belongs to the CLI.
// A parse error is not evidence that the user needs to pick a directory.
fn needs_modules(bytes: &[u8]) -> bool {
    relift_objfile::elf::parse(bytes).is_ok_and(|elf| {
        elf.interpreter.is_some() || elf.dynamic.as_ref().is_some_and(|d| !d.needed.is_empty())
    })
}

impl InputRequirement {
    /// Limit synchronous inspection to a small prefix. Incomplete ELF files
    /// need a full check on the worker before bypassing the input picker.
    pub(crate) fn available(&self, files: &dyn Files) -> bool {
        if self.sha256.is_some() {
            return false;
        }
        let Ok(path) = self.resolve(files, None) else {
            return false;
        };
        if !self.is_linux_program() {
            return true;
        }
        const LIMIT: usize = 64 * 1024;
        files.len(&path).is_ok_and(|size| {
            size <= LIMIT as u64
                && files
                    .read_at(&path, 0, LIMIT)
                    .is_ok_and(|bytes| bytes.len() as u64 == size && !needs_modules(&bytes))
        })
    }

    fn is_linux_program(&self) -> bool {
        self.key == "game.program" && self.format == "linux"
    }

    /// Run on a worker. A picker result is authoritative, never a hint.
    pub fn resolve(
        &self,
        files: &dyn Files,
        selected: Option<&Path>,
    ) -> Result<PathBuf, InputError> {
        if let Some(path) = selected {
            if self.key == "game.rom" && self.sha256.is_none() {
                return Err(invalid("SHA-256 in game.rom_sha256"));
            }
            self.check(files, path)?;
            return Ok(path.to_owned());
        }
        let mut error = Failure::Missing(io::Error::new(
            io::ErrorKind::NotFound,
            format!("Missing {}", self.key),
        ));
        // A declared file inside a bundle wins over a machine-local cache;
        // the latter cannot be staged by a browser without a separate pick.
        for path in self.candidates.iter().rev() {
            if !files.safe_input(path) {
                continue;
            }
            match self.check(files, path) {
                Ok(()) => return Ok(path.clone()),
                Err(Failure::Missing(_)) => (),
                Err(e) => error = e,
            }
        }
        Err(error)
    }

    fn check(&self, files: &dyn Files, path: &Path) -> Result<(), InputError> {
        if files.is_dir(path) {
            if self.kind != InputKind::Directory {
                return Err(Failure::Mismatch);
            }
            let markers: &[&str] = match self.format.as_str() {
                "windows" => &["modules.txt"],
                "linux" => &["modules.toml", "program"],
                "macos" => &["macos.toml", "dyld", "featureflags.shm"],
                "ios" => &["ios.toml", "program", "dyld", "featureflags.shm"],
                "gc" => &["main.dol"],
                "wasm" => &["module.wasm"],
                "ps1" => &["boot.exe"],
                "xbox" => &["default.xbe"],
                _ => &["modules.toml"],
            };
            for marker in markers {
                let file = path.join(marker);
                if !files.safe_input(&file) || files.is_dir(&file) {
                    return Err(Failure::Mismatch);
                }
                files.len(&file).map_err(input_error)?;
            }
            if let Some(expected) = self.linux_program_sha256 {
                verify(files, &path.join("program"), expected, "linux")?;
            }
            if self.format == "ios" {
                if let Some(expected) = self.sha256 {
                    verify(files, &path.join("program"), expected, "ios")?;
                }
                check_ios_bundle(files, path)?;
            }
            if self.format == "xbox" {
                let xbe = path.join("default.xbe");
                if let Some(expected) = self.sha256 {
                    verify(files, &xbe, expected, "xbox")?;
                } else if files.read_at(&xbe, 0, 4).map_err(input_error)? != b"XBEH" {
                    return Err(Failure::Mismatch);
                }
            }
            if self.format == "windows" {
                let bytes = files.read(&path.join("modules.txt")).map_err(input_error)?;
                let list = std::str::from_utf8(&bytes).map_err(|_| Failure::Mismatch)?;
                if list.is_empty() {
                    return Err(Failure::Mismatch);
                }
                for name in list.lines() {
                    if Path::new(name).file_name() != Some(std::ffi::OsStr::new(name))
                        || name.contains(['/', '\\'])
                    {
                        return Err(Failure::Mismatch);
                    }
                    let module = path.join(name);
                    if !files.safe_input(&module)
                        || files.read_at(&module, 0, 2).map_err(input_error)? != b"MZ"
                    {
                        return Err(Failure::Mismatch);
                    }
                }
            }
            return Ok(());
        }
        files.len(path).map_err(input_error)?;
        if self.kind != InputKind::File {
            return Err(Failure::Mismatch);
        }
        if let Some((mut offset, expected)) = self.revision {
            if self.format == "n64" {
                offset ^= match files.read_at(path, 0, 4).map_err(input_error)?.as_slice() {
                    [0x37, 0x80, 0x40, 0x12] => 1,
                    [0x40, 0x12, 0x37, 0x80] => 3,
                    _ => 0,
                };
            }
            if files.read_at(path, offset as u64, 1).map_err(input_error)? != [expected] {
                return Err(Failure::Mismatch);
            }
        }
        if let Some(pin) = self.sha256 {
            return verify(files, path, pin, &self.format);
        }
        let valid = match self.format.as_str() {
            "linux" => files.read_at(path, 0, 4).map_err(input_error)? == b"\x7fELF",
            "windows" => files.read_at(path, 0, 2).map_err(input_error)? == b"MZ",
            abi if abi.starts_with("abi:") => toml::from_slice::<toml::Table>(
                &files.read(path).map_err(input_error)?,
            )
            .is_ok_and(|t| {
                t.get("exports")
                    .and_then(toml::Value::as_table)
                    .is_some_and(|exports| {
                        !exports.is_empty()
                            && exports
                                .values()
                                .all(|sig| sig.as_str().is_some_and(|s| !s.trim().is_empty()))
                    })
                    && t.get("namespace").and_then(toml::Value::as_str) == abi.strip_prefix("abi:")
            }),
            "data" | "ps1" | "segacd" => files.len(path).map_err(input_error)? > 0,
            guest => {
                crate::inspect_in(files, path)
                    .map_err(input_error)?
                    .detected
                    == Some(guest)
            }
        };
        if valid {
            Ok(())
        } else {
            Err(Failure::Mismatch)
        }
    }
}

pub(crate) fn resolve(
    files: &dyn Files,
    project: &Path,
    selected: Option<&Path>,
) -> Result<Option<PathBuf>, Failure> {
    let dir = crate::inspect::project_dir(files, project);
    let doc = document(files, dir)?;
    let game = doc
        .get("game")
        .and_then(toml::Value::as_table)
        .filter(|g| g.get("guest").and_then(toml::Value::as_str) == Some("nds"))
        .ok_or_else(|| invalid("Nintendo DS project"))?;
    if !game.contains_key("rom_sha256") {
        return if selected.is_none() {
            Ok(None)
        } else {
            Err(invalid("SHA-256 in game.rom_sha256"))
        };
    }
    game_inputs(dir, game, "nds", None, files)?
        .first()
        .ok_or_else(|| invalid("SHA-256 in game.rom_sha256"))?
        .resolve(files, selected)
        .map(Some)
}

fn check_ios_bundle(files: &dyn Files, import: &Path) -> Result<(), Failure> {
    let manifest = files.read(&import.join("ios.toml")).map_err(input_error)?;
    let doc: toml::Table = toml::from_slice(&manifest).map_err(|_| Failure::Mismatch)?;
    if let Some(embedded) = doc.get("embedded") {
        let bundle = import.join("bundle");
        for image in embedded.as_array().ok_or(Failure::Mismatch)? {
            let path = image.get("path").and_then(toml::Value::as_str);
            let file = path
                .and_then(|p| bundled(&bundle, p))
                .ok_or(Failure::Mismatch)?;
            if !files.safe_input(&file) || files.is_dir(&file) {
                return Err(Failure::Mismatch);
            }
            files.len(&file).map_err(input_error)?;
        }
    }
    Ok(())
}

fn verify(files: &dyn Files, path: &Path, expected: [u8; 32], guest: &str) -> Result<(), Failure> {
    let size = files.len(path).map_err(input_error)?;
    let mut hash = Sha256::new();
    // Match the importer: SMS skips a copier header and N64 hashes big-endian words.
    let mut offset = if guest == "sms" && size % 0x4000 == 512 {
        512
    } else {
        0
    };
    let word = if guest == "n64" {
        match files.read_at(path, 0, 4).map_err(input_error)?.as_slice() {
            [0x37, 0x80, 0x40, 0x12] => 2,
            [0x40, 0x12, 0x37, 0x80] => 4,
            _ => 1,
        }
    } else {
        1
    };
    if size % word as u64 != 0 {
        return Err(Failure::Mismatch);
    }
    while offset < size {
        let mut bytes = files
            .read_at(path, offset, (size - offset).min(1 << 20) as usize)
            .map_err(input_error)?;
        if bytes.is_empty() {
            return Err(Failure::Read(io::ErrorKind::UnexpectedEof.into()));
        }
        if word > 1 {
            while bytes.len() % word != 0 {
                let extra = files
                    .read_at(path, offset + bytes.len() as u64, word - bytes.len() % word)
                    .map_err(input_error)?;
                if extra.is_empty() {
                    return Err(Failure::Read(io::ErrorKind::UnexpectedEof.into()));
                }
                bytes.extend(extra);
            }
            for chunk in bytes.chunks_exact_mut(word) {
                chunk.reverse();
            }
        }
        hash.update(&bytes);
        offset += bytes.len() as u64;
    }
    if files.len(path).map_err(input_error)? != size
        || <[u8; 32]>::from(hash.finalize()) != expected
    {
        return Err(Failure::Mismatch);
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::platform::MemFiles;
    use relift_nds_formats::checksum::{hex, sha256};

    #[test]
    fn backup_original_paths_include_the_recipe_and_its_local_override() {
        let files = MemFiles::default();
        let project = Path::new("input/project");
        files
            .write(
                &project.join("relift.toml"),
                b"[game]\nguest='nds'\nrom='base/cart.nds'\n",
            )
            .unwrap();
        files
            .write(
                &project.join("relift.local.toml"),
                b"[game]\nrom='local/cart.nds'\n",
            )
            .unwrap();
        let paths = declared_originals(&files, project)
            .unwrap()
            .into_iter()
            .collect::<std::collections::BTreeSet<_>>();
        assert_eq!(
            paths,
            ["base/cart.nds".into(), "local/cart.nds".into()].into()
        );
    }

    #[test]
    fn original_input_diagnostics_preserve_the_reason() {
        for make in [InputError::Invalid, InputError::Read, InputError::Missing] {
            let reason = "cannot read relift.toml";
            assert_eq!(make(io::Error::other(reason)).to_string(), reason);
        }
        let mismatch = InputError::Mismatch.to_string();
        assert!(mismatch.contains("format"));
        assert!(mismatch.contains("SHA-256"));
    }

    #[test]
    fn nds_existing_import_and_picker_resolve_in_their_own_folders() {
        let files = MemFiles::default();
        let manifest = Path::new("shared/project/relift.toml");
        let cached = Path::new("shared/project/cache/rom.nds");
        let picked = Path::new("uploads/game.nds");
        let image = vec![7; (1 << 20) + 1];
        let recipe = format!(
            "[game]\nguest='nds'\nrom='stale.nds'\nimport_dir='cache'\nrom_sha256='{}'\n",
            hex(&sha256(&image))
        );
        files.write(manifest, recipe.as_bytes()).unwrap();
        files.write(cached, &image).unwrap();
        files.write(picked, &image).unwrap();
        let resolve = |picked| resolve_nds_input(&files, manifest, picked).map(Option::unwrap);
        assert_eq!(resolve(None).unwrap(), cached);
        files.remove(cached).unwrap();
        assert_eq!(resolve(None).unwrap_err().kind(), io::ErrorKind::NotFound);
        assert_eq!(resolve(Some(picked)).unwrap(), picked);
        let mut modified = image.clone();
        *modified.last_mut().unwrap() = 0;
        files.write(cached, &modified).unwrap();
        assert_eq!(
            resolve(None).unwrap_err().kind(),
            io::ErrorKind::InvalidData
        );
        assert_eq!(resolve(Some(picked)).unwrap(), picked);
        assert_eq!(files.read(manifest).unwrap(), recipe.as_bytes());
        assert_eq!(files.read(picked).unwrap(), image);
        assert_eq!(files.read(cached).unwrap(), modified);
    }

    #[test]
    fn ios_project_uses_the_pinned_program_and_imported_closure() {
        let files = MemFiles::default();
        let manifest = Path::new("p/relift.toml");
        let program = Path::new("p/import/program");
        let pin = crate::web_library::hash(b"extracted Mach-O");
        let recipe = format!(
            "[game]\nguest='ios'\nprogram='/private/App.app/App'\nimport_dir='import'\nprogram_sha256='{pin}'"
        );
        files.write(manifest, recipe.as_bytes()).unwrap();
        let source = crate::inspect_in(&files, manifest).unwrap();
        assert!(source.is_project);
        assert_eq!(source.detected, Some("ios"));
        assert_eq!(crate::inspect::guest_name("ios"), "iOS");
        files.write(program, b"unrelated bytes").unwrap();
        files
            .write(Path::new("p/import/rom.bin"), b"extracted Mach-O")
            .unwrap();
        let inputs = project_inputs(&files, manifest).unwrap();
        let [input] = inputs.as_slice() else {
            panic!("expected only the stage's imported closure");
        };
        assert_eq!(input.key, "game.import_dir");
        assert_eq!(input.kind, InputKind::Directory);
        for name in ["dyld", "featureflags.shm"] {
            files
                .write(&Path::new("p/import").join(name), b"data")
                .unwrap();
        }
        let closure = Path::new("p/import/ios.toml");
        files
            .write(closure, b"[[embedded]]\npath='Frameworks/Test'\nbias=0")
            .unwrap();
        assert!(input.resolve(&files, None).is_err());
        files
            .write(Path::new("p/import/bundle/Frameworks/Test"), b"data")
            .unwrap();
        assert!(input.resolve(&files, None).is_err());
        files.write(program, b"extracted Mach-O").unwrap();
        assert_eq!(input.resolve(&files, None).unwrap(), Path::new("p/import"));
        files
            .write(closure, b"[[embedded]]\npath='../outside'")
            .unwrap();
        assert!(matches!(
            input.resolve(&files, None),
            Err(InputError::Mismatch)
        ));
        files
            .write(closure, b"[[embedded]]\npath='Frameworks/Test'\nbias=0")
            .unwrap();

        files
            .write(
                manifest,
                recipe.replace("'import'", "'/external/import'").as_bytes(),
            )
            .unwrap();
        let inputs = project_inputs(&files, manifest).unwrap();
        assert!(inputs[0].candidates.is_empty());
        assert_eq!(
            inputs[0]
                .resolve(&files, Some(Path::new("p/import")))
                .unwrap(),
            Path::new("p/import")
        );
    }

    #[test]
    fn macos_program_requires_the_imported_loader_and_metadata() {
        let files = MemFiles::default();
        let manifest = Path::new("p/relift.toml");
        files
            .write(
                manifest,
                b"[game]\nguest='macos'\nprogram='/tool'\nimport_dir='/external'",
            )
            .unwrap();
        let inputs = project_inputs(&files, manifest).unwrap();
        assert_eq!(inputs.len(), 2);
        assert_eq!(inputs[0].key, "game.program");
        let deps = &inputs[1];
        assert_eq!(deps.key, "game.import_dir");
        assert_eq!(deps.kind, InputKind::Directory);
        assert!(deps.candidates.is_empty());
        let picked = Path::new("uploads/import");
        for name in ["macos.toml", "dyld", "featureflags.shm"] {
            assert!(deps.resolve(&files, Some(picked)).is_err());
            files.write(&picked.join(name), b"data").unwrap();
        }
        assert_eq!(deps.resolve(&files, Some(picked)).unwrap(), picked);
    }

    #[test]
    fn guest_absolute_program_does_not_probe_the_host() {
        let files = MemFiles::default();
        let manifest = Path::new("p/relift.toml");
        files
            .write(manifest, b"[game]\nguest='linux'\nprogram='/usr/bin/tool'")
            .unwrap();
        let reqs = project_inputs(&files, manifest).unwrap();
        assert_eq!(reqs[0].key, "game.program");
        assert!(reqs[0].candidates.is_empty());
    }

    #[test]
    fn pinned_cartridge_and_application_check_the_selected_file_not_the_name() {
        for (guest, field, cached) in [("gba", "rom", "rom.gba"), ("linux", "program", "program")] {
            let files = MemFiles::default();
            let dir = Path::new("shared");
            let recipe = format!(
                "[game]\nguest='{guest}'\nimport_dir='cache'\n{field}='old'\n{field}_sha256='{}'\n",
                hex(&sha256(b"correct"))
            );
            files
                .write(&dir.join("relift.toml"), recipe.as_bytes())
                .unwrap();
            let requirements = project_inputs(&files, dir).unwrap();
            let req = &requirements[0];
            assert_eq!(req.key, format!("game.{field}"));
            assert!(matches!(
                req.resolve(&files, None),
                Err(InputError::Missing(_))
            ));
            let imported = dir.join("cache").join(cached);
            files.write(&imported, b"correct").unwrap();
            assert_eq!(req.resolve(&files, None).unwrap(), imported);
            let picked = Path::new("uploads/renamed");
            files.write(picked, b"wrong").unwrap();
            assert!(matches!(
                req.resolve(&files, Some(picked)),
                Err(InputError::Mismatch)
            ));
            files.write(picked, b"correct").unwrap();
            assert_eq!(req.resolve(&files, Some(picked)).unwrap(), picked);
        }
    }

    #[test]
    fn unpinned_library_inputs_are_independent_and_not_hash_verified() {
        let files = MemFiles::default();
        let manifest = Path::new("p/relift.toml");
        files.write(manifest, b"[library]\nguest='windows'\nnamespace='app'\nroot='a.dll'\nabi='a.toml'\npeers=['b.dll']").unwrap();
        let req = project_inputs(&files, manifest).unwrap();
        assert_eq!(
            req.iter().map(|i| i.key.as_str()).collect::<Vec<_>>(),
            ["library.root", "library.abi", "library.peers[0]"]
        );
        assert!(req.iter().all(|r| r.sha256.is_none()));
        let picked = Path::new("uploads/a.dll");
        files.write(picked, b"not a DLL").unwrap();
        assert!(matches!(
            req[0].resolve(&files, Some(picked)),
            Err(InputError::Mismatch)
        ));
        files.write(picked, b"MZexample").unwrap();
        assert_eq!(req[0].resolve(&files, Some(picked)).unwrap(), picked);
        assert!(matches!(
            req[1].resolve(&files, None),
            Err(InputError::Missing(_))
        ));
    }

    #[test]
    fn declared_import_folder_is_not_an_arbitrary_file_or_an_implicit_import() {
        let files = MemFiles::default();
        let manifest = Path::new("p/relift.toml");
        files.write(manifest, b"[game]\nguest='windows'").unwrap();
        assert!(project_inputs(&files, manifest).unwrap().is_empty());
        files
            .write(manifest, b"[game]\nguest='windows'\nimport_dir='bin'")
            .unwrap();
        let req = project_inputs(&files, manifest).unwrap();
        assert_eq!(req[0].kind, InputKind::Directory);
        assert!(matches!(
            req[0].resolve(&files, Some(manifest)),
            Err(InputError::Mismatch)
        ));
        files
            .write(Path::new("picked/modules.txt"), b"a.exe\n")
            .unwrap();
        assert!(req[0].resolve(&files, Some(Path::new("picked"))).is_err());
        files
            .write(Path::new("picked/a.exe"), b"MZexample")
            .unwrap();
        assert_eq!(
            req[0].resolve(&files, Some(Path::new("picked"))).unwrap(),
            Path::new("picked")
        );
    }

    #[test]
    fn a_disk_title_declares_its_disk_and_a_disk_only_title_nothing_else() {
        let files = MemFiles::default();
        let manifest = Path::new("p/relift.toml");
        let disk = vec![9u8; 64];
        let pin = hex(&sha256(&disk));
        let rom = hex(&sha256(&[1, 2, 3, 4]));
        files
            .write(
                manifest,
                format!("[game]\nguest='n64'\nimport_dir='import'\ndisk_sha256='{pin}'").as_bytes(),
            )
            .unwrap();
        let only = project_inputs(&files, manifest).unwrap();
        assert_eq!(only.len(), 1);
        assert_eq!(only[0].key, "game.disk");
        assert_eq!(only[0].sha256, Some(sha256(&disk)));
        assert_eq!(only[0].candidates, [Path::new("p/import/disk.n64dd")]);
        files.write(Path::new("picked.n64dd"), &disk).unwrap();
        assert_eq!(
            only[0]
                .resolve(&files, Some(Path::new("picked.n64dd")))
                .unwrap(),
            Path::new("picked.n64dd")
        );
        files.write(Path::new("other.n64dd"), &[8u8; 64]).unwrap();
        assert!(
            only[0]
                .resolve(&files, Some(Path::new("other.n64dd")))
                .is_err()
        );
        files
            .write(
                manifest,
                format!(
                    "[game]\nguest='n64'\nimport_dir='import'\nrom_sha256='{rom}'\ndisk_sha256='{pin}'"
                )
                .as_bytes(),
            )
            .unwrap();
        let keys: Vec<_> = project_inputs(&files, manifest)
            .unwrap()
            .into_iter()
            .map(|i| i.key)
            .collect();
        assert_eq!(keys, ["game.rom", "game.disk"]);
        let second = vec![7u8; 64];
        let pin2 = hex(&sha256(&second));
        files
            .write(
                manifest,
                format!(
                    "[game]\nguest='n64'\nimport_dir='import'\ndisk_sha256='{pin}'\ndisks=[{{path='two.ndd',sha256='{pin2}'}}]"
                )
                .as_bytes(),
            )
            .unwrap();
        let both = project_inputs(&files, manifest).unwrap();
        let keys: Vec<_> = both.iter().map(|i| i.key.as_str()).collect();
        assert_eq!(keys, ["game.disk", "game.disk2"]);
        assert_eq!(both[1].sha256, Some(sha256(&second)));
        assert_eq!(both[1].candidates[0], Path::new("p/import/disk2.n64dd"));
    }

    #[test]
    fn normalized_cartridge_hashes_match_imported_content() {
        let files = MemFiles::default();
        let manifest = Path::new("p/relift.toml");
        let selected = Path::new("upload");
        for (guest, raw, normalized) in [
            ("sms", vec![7; 512 + 0x4000], vec![7; 0x4000]),
            (
                "n64",
                vec![0x37, 0x80, 0x40, 0x12],
                vec![0x80, 0x37, 0x12, 0x40],
            ),
        ] {
            files
                .write(
                    manifest,
                    format!(
                        "[game]\nguest='{guest}'\nrom_sha256='{}'",
                        hex(&sha256(&normalized))
                    )
                    .as_bytes(),
                )
                .unwrap();
            files.write(selected, &raw).unwrap();
            assert_eq!(
                project_inputs(&files, manifest).unwrap()[0]
                    .resolve(&files, Some(selected))
                    .unwrap(),
                selected
            );
        }
    }

    #[test]
    fn local_overlay_uses_cli_cache_and_keeps_shared_pin_and_settings() {
        let files = MemFiles::default();
        let manifest = Path::new("p/relift.toml");
        let local = Path::new("p/relift.local.toml");
        let recipe = format!(
            "cache-dir='project'\n[game]\nguest='gb'\nimport_dir='old'\nrom='source'\nrom_sha256='{}'\n[mods]\norder=['one']",
            hex(&sha256(b"correct"))
        );
        let overlay = b"cache-dir='ignored'\n[game]\nimport_dir='local'";
        files.write(manifest, recipe.as_bytes()).unwrap();
        files.write(local, overlay).unwrap();
        let req = project_inputs_with_cache(&files, manifest, Some(Path::new("flag"))).unwrap();
        let cached = Path::new("p/flag/local/rom.gb");
        assert_eq!(
            req[0].candidates,
            [cached.to_owned(), PathBuf::from("p/source")]
        );
        files.write(cached, b"correct").unwrap();
        assert_eq!(req[0].resolve(&files, None).unwrap(), cached);
        assert!(matches!(
            req[0].resolve(&files, Some(local)),
            Err(InputError::Mismatch)
        ));
        assert_eq!(files.read(manifest).unwrap(), recipe.as_bytes());
        assert_eq!(files.read(local).unwrap(), overlay);
    }

    #[test]
    fn implicit_cache_is_an_alternative_not_a_new_prompt() {
        let files = MemFiles::default();
        let manifest = Path::new("p/relift.toml");
        let read =
            || project_inputs_with_cache(&files, manifest, Some(Path::new("cache"))).unwrap();
        files.write(manifest, b"[game]\nguest='gb'").unwrap();
        assert!(read().is_empty());
        files
            .write(manifest, b"[game]\nguest='gb'\nrom='source'")
            .unwrap();
        let req = read();
        assert_eq!(
            req[0].candidates[0],
            Path::new("p/cache/projects/p/import/rom.gb")
        );
        assert!(matches!(
            req[0].resolve(&files, None),
            Err(InputError::Missing(_))
        ));
        files
            .write(manifest, b"[game]\nguest='nds'\nimport_dir='missing'")
            .unwrap();
        assert!(matches!(
            read()[0].resolve(&files, None),
            Err(InputError::Missing(_))
        ));
        assert!(resolve_nds_input(&files, manifest, None).unwrap().is_none());
    }

    #[test]
    fn merged_library_and_game_are_rejected_before_collecting_inputs() {
        let files = MemFiles::default();
        let manifest = Path::new("p/relift.toml");
        let local = Path::new("p/relift.local.toml");
        files
            .write(
                manifest,
                b"[[library]]\nguest='linux'\nnamespace='one'\nroot='one.so'\nabi='api'",
            )
            .unwrap();
        files.write(local, b"[game]\nguest='gb'").unwrap();
        assert!(matches!(
            project_inputs(&files, manifest),
            Err(InputError::Invalid(_))
        ));
        files.write(local, b"[bad").unwrap();
        assert!(matches!(
            project_inputs(&files, manifest),
            Err(InputError::Invalid(_))
        ));
    }

    #[test]
    fn settings_come_from_flags_environment_then_shared_file_not_sidecar() {
        let dir = Path::new("p");
        let files = MemFiles::default();
        files
            .write(&dir.join("relift.toml"), b"cache-dir='shared'")
            .unwrap();
        files
            .write(&dir.join("relift.local.toml"), b"cache-dir='sidecar'")
            .unwrap();
        let doc = document(&files, dir).unwrap();
        let env = |k: &str| Some(PathBuf::from(k));
        assert_eq!(
            cache_root(dir, &doc, None, |_| None).unwrap(),
            Path::new("p/shared")
        );
        assert_eq!(
            cache_root(dir, &doc, None, env).unwrap(),
            Path::new("p/RELIFT_CACHE_DIR")
        );
        assert_eq!(
            cache_root(dir, &doc, Some(Path::new("flag")), env).unwrap(),
            Path::new("p/flag")
        );
        assert_eq!(
            cache_root(dir, &doc, Some(Path::new("")), env).unwrap(),
            Path::new("p/XDG_CACHE_HOME/relift")
        );
    }

    #[test]
    fn read_and_syntax_errors_identify_the_manifest() {
        let files = MemFiles::default();
        let dir = Path::new("p");
        assert!(
            matches!(project_inputs(&files, dir), Err(InputError::Read(e)) if e.kind() == io::ErrorKind::NotFound && e.to_string().contains("relift.toml"))
        );
        files.write(&dir.join("relift.toml"), b"[game]").unwrap();
        files.write(&dir.join("relift.local.toml"), b"[").unwrap();
        assert!(
            matches!(project_inputs(&files, dir), Err(InputError::Invalid(e)) if e.to_string().contains("relift.local.toml"))
        );
    }

    fn registered_guests() -> Vec<String> {
        let root = Path::new(env!("CARGO_MANIFEST_DIR")).join("..");
        let table = std::fs::read_to_string(root.join("relift/src/guests.rs")).unwrap();
        let mut keys = Vec::new();
        for line in table.lines().map(str::trim) {
            if let Some(name) = line
                .strip_prefix("Guest::stage(&relift_")
                .or_else(|| line.strip_prefix("..Guest::stage(&relift_"))
                .and_then(|rest| rest.split("_stage::").next())
            {
                let lib = root.join(format!("guests/{name}/stage/src/lib.rs"));
                let source = std::fs::read_to_string(&lib).unwrap();
                let key = source
                    .lines()
                    .find_map(|l| l.trim().strip_prefix("key: \""))
                    .and_then(|l| l.split('"').next())
                    .unwrap();
                keys.push(key.to_owned());
            } else if let Some(key) = line
                .strip_prefix("key: \"")
                .and_then(|l| l.split('"').next())
            {
                keys.push(key.to_owned());
            }
        }
        keys
    }

    #[test]
    fn every_registered_guest_has_a_launcher_input() {
        let guests = registered_guests();
        assert!(guests.len() > 12, "{guests:?}");
        for guest in guests {
            let files = MemFiles::default();
            let manifest = Path::new("p/relift.toml");
            files
                .write(
                    manifest,
                    format!("[game]\nguest='{guest}'\nimport_dir='import'").as_bytes(),
                )
                .unwrap();
            let inputs =
                project_inputs(&files, manifest).unwrap_or_else(|e| panic!("{guest}: {e}"));
            assert!(!inputs.is_empty(), "{guest}");
        }
    }

    #[test]
    fn new_cartridge_guests_resolve_their_imported_rom() {
        for (guest, name) in [
            ("ngp", "rom.bin"),
            ("vb", "rom.bin"),
            ("odyssey2", "rom.bin"),
            ("channelf", "rom.bin"),
            ("3ds", "program.3dsx"),
            ("3ds", "program.cxi"),
            ("orbis", "eboot.bin"),
            ("supervision", "rom.bin"),
            ("c64", "rom.bin"),
            ("pokemini", "rom.min"),
            ("pce", "rom.bin"),
            ("vectrex", "rom.bin"),
            ("java", "suite.jar"),
            ("vita", "eboot.bin"),
        ] {
            let files = MemFiles::default();
            let dir = Path::new("p");
            files
                .write(
                    &dir.join("relift.toml"),
                    format!(
                        "[game]\nguest='{guest}'\nimport_dir='import'\nrom_sha256='{}'",
                        hex(&sha256(b"image"))
                    )
                    .as_bytes(),
                )
                .unwrap();
            let inputs = project_inputs(&files, dir).unwrap();
            assert_eq!(inputs.len(), 1);
            assert_eq!(inputs[0].key, "game.rom");
            let imported = dir.join("import").join(name);
            files.write(&imported, b"image").unwrap();
            assert_eq!(inputs[0].resolve(&files, None).unwrap(), imported);
            let picked = Path::new("uploads/other");
            files.write(picked, b"changed").unwrap();
            assert!(inputs[0].resolve(&files, Some(picked)).is_err());
            files.write(picked, b"image").unwrap();
            assert_eq!(inputs[0].resolve(&files, Some(picked)).unwrap(), picked);
        }
    }

    #[test]
    fn vectrex_cartridge_original_is_independent_of_optional_system_rom() {
        let files = MemFiles::default();
        let project = Path::new("p");
        let imported = project.join("import/rom.bin");
        let image = b"cartridge fixture";
        files.write(&imported, image).unwrap();
        for bios in [
            "",
            "bios='firmware.bin'\n",
            "bios='firmware.bin'\nbios_sha256='unused'\n",
        ] {
            files
                .write(
                    &project.join("relift.toml"),
                    format!(
                        "[game]\nguest='vectrex'\nimport_dir='import'\nrom_sha256='{}'\n{bios}",
                        hex(&sha256(image))
                    )
                    .as_bytes(),
                )
                .unwrap();
            let inputs = project_inputs(&files, project).unwrap();
            let [rom] = inputs.as_slice() else {
                panic!("expected just the cartridge original")
            };
            assert_eq!(rom.format, "data");
            assert_eq!(rom.key, "game.rom");
            assert_eq!(rom.resolve(&files, None).unwrap(), imported);
        }
    }

    #[test]
    fn xbox_original_is_the_import_directory_with_its_pinned_xbe() {
        let files = MemFiles::default();
        let manifest = Path::new("p/relift.toml");
        let image = b"XBEH fixture";
        files
            .write(
                manifest,
                format!(
                    "[game]\nguest='xbox'\nimport_dir='projects/xbox/import'\nxbe_sha256='{}'",
                    hex(&sha256(image))
                )
                .as_bytes(),
            )
            .unwrap();
        let inputs = project_inputs_with_cache(&files, manifest, Some(Path::new("cache"))).unwrap();
        let [input] = inputs.as_slice() else {
            panic!("expected one Xbox original input");
        };
        assert_eq!(input.key, "game.import_dir");
        assert_eq!(input.kind, InputKind::Directory);
        assert_eq!(input.sha256, Some(sha256(image)));

        let cached = Path::new("p/cache/projects/xbox/import");
        let xbe = cached.join("default.xbe");
        files.write(&xbe, image).unwrap();
        assert_eq!(input.resolve(&files, None).unwrap(), cached);
        assert!(input.resolve(&files, Some(&xbe)).is_err());

        let picked = Path::new("uploads/import");
        files.write(&picked.join("other.xbe"), image).unwrap();
        assert!(input.resolve(&files, Some(picked)).is_err());
        files
            .write(&picked.join("default.xbe"), b"XBEH wrong")
            .unwrap();
        assert!(matches!(
            input.resolve(&files, Some(picked)),
            Err(InputError::Mismatch)
        ));
        files.write(&picked.join("default.xbe"), image).unwrap();
        assert_eq!(input.resolve(&files, Some(picked)).unwrap(), picked);
    }
}
