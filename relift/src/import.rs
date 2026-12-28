//! `relift import`: extract a dump into the project's import directory and
//! write a `relift.toml` stub.

use std::path::{Path, PathBuf};

use relift_manifest::{Game, ModuleRef};
use relift_progress::{Line, Metrics, Paint, bytes, count, duration, noun};
use relift_switch_formats::import::{Event, Options, import_with};
use relift_switch_formats::nup::UpdateSelect;

use crate::settings::Settings;
use crate::ui::Ui;

mod snapshot;

/// The error type of a subcommand.
pub type BoxError = Box<dyn std::error::Error + Send + Sync>;

/// The cache root: the `cache-dir` setting, or the user cache directory.
///
/// # Errors
///
/// No setting and no home or cache directory in the environment.
pub fn cache_root(settings: &Settings) -> Result<PathBuf, BoxError> {
    if !settings.cache_dir.as_os_str().is_empty() {
        return Ok(settings.cache_dir.clone());
    }
    if let Some(x) = std::env::var_os("XDG_CACHE_HOME").filter(|v| !v.is_empty()) {
        return Ok(PathBuf::from(x).join("relift"));
    }
    if let Some(l) = std::env::var_os("LOCALAPPDATA").filter(|v| !v.is_empty()) {
        return Ok(PathBuf::from(l).join("relift").join("cache"));
    }
    if let Some(h) = std::env::var_os("HOME").filter(|v| !v.is_empty()) {
        return Ok(PathBuf::from(h).join(".cache").join("relift"));
    }
    Err("no cache directory: set cache-dir".into())
}

/// The import directory as `relift.toml` names it: relative to the cache
/// root, so the manifest reads the same wherever the cache lives.
///
/// # Errors
///
/// As [`cache_root`].
/// Checks the dump `game` was read from against the `[game]` pin of the
/// project file `manifest`, if it has one.
fn check_pin_of(manifest: &Path, game: &Game) -> Result<(), BoxError> {
    let text = match std::fs::read_to_string(manifest) {
        Ok(text) => text,
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => return Ok(()),
        Err(e) => return Err(e.into()),
    };
    let pin: toml::Table = text
        .parse()
        .map_err(|e| format!("{}: {e}", manifest.display()))?;
    let modules: Vec<(String, String)> = game
        .modules
        .iter()
        .map(|m| (m.name.clone(), m.build_id.clone()))
        .collect();
    crate::projectfile::check_pin(
        &pin,
        &game.guest,
        &crate::projectfile::DumpId {
            title_id: &game.title_id,
            version: game.version,
            modules: &modules,
        },
    )
    .map_err(Into::into)
}

/// The import directory a project's `[game]` table (`relift.toml` merged
/// with the local file) names with `import_dir`, else the one derived from
/// the project folder ([`import_dir`]).
///
/// # Errors
///
/// As [`import_dir`].
pub fn import_dir_of(settings: &Settings, game: Option<&toml::Table>) -> Result<PathBuf, BoxError> {
    if let Some(dir) = crate::cli::originals().get("game.import_dir") {
        return Ok(snapshot::current(dir.clone())?);
    }
    let out = match game
        .and_then(|g| g.get("import_dir"))
        .and_then(|d| d.as_str())
    {
        Some(d) if Path::new(d).is_absolute() => PathBuf::from(d),
        Some(d) => cache_root(settings)?.join(d),
        None => import_dir(settings, Path::new("."))?,
    };
    Ok(snapshot::current(out)?)
}

/// The path and table hash of `dump` for `relift.toml`, when it is a
/// `.nup` that opens; `None` for any other dump.
fn dump_identity(dump: &Path) -> Option<(String, String)> {
    let nup = crate::info::open_nup(dump)?;
    let path = std::fs::canonicalize(dump).ok()?;
    let toc: String = nup
        .superblock()
        .toc_sha256
        .iter()
        .map(|b| format!("{b:02x}"))
        .collect();
    Some((path.to_str()?.to_string(), toc))
}

pub fn import_dir_value(settings: &Settings, dir: &Path) -> Result<String, BoxError> {
    let root = cache_root(settings)?;
    Ok(match dir.strip_prefix(&root) {
        Ok(rel) => rel.to_string_lossy().replace('\\', "/"),
        Err(_) => dir.display().to_string(),
    })
}

pub(crate) fn cache_project_name(project: &Path) -> std::io::Result<Option<String>> {
    Ok(crate::paths::canonical(project)?
        .file_name()
        .map(|name| name.to_string_lossy().into_owned()))
}

/// Resolve the cache slot for a canonical project. The first project with a
/// basename keeps the legacy layout; colliding names use a distinct path slot.
/// Readers such as the resource probe do not claim a slot.
pub(crate) fn project_cache_slot(
    cache: &Path,
    project: &Path,
    name: &str,
    claim: bool,
) -> Result<PathBuf, BoxError> {
    let legacy = Path::new("projects").join(name);
    if cfg!(target_os = "wasi") {
        return Ok(legacy);
    }
    let project = crate::paths::canonical(project)?;
    let canonical = project.as_os_str().as_encoded_bytes();
    let origins = cache.join("project-origins");
    let marker = origins.join(name);
    let _guard = if claim {
        std::fs::create_dir_all(&origins)?;
        let guard = relift_cache::lock_file(&cache.join(".project-origins.lock"))?;
        guard.lock()?;
        Some(guard)
    } else {
        None
    };
    let previous = match std::fs::read(&marker) {
        Ok(bytes) => Some(bytes),
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => None,
        Err(e) if !claim && e.kind() == std::io::ErrorKind::NotADirectory => return Ok(legacy),
        Err(e) => return Err(e.into()),
    };
    if !claim && previous.is_none() {
        return Ok(legacy);
    }
    let root = crate::paths::canonical(cache)?;
    let root = root.as_os_str().as_encoded_bytes();
    let recipe = std::fs::read(project.join(crate::projectfile::FILE))
        .ok()
        .map(|bytes| relift_switch_formats::sha256(&bytes));
    if let Some(bytes) = previous {
        let mut fields = bytes.splitn(3, |&b| b == 0);
        let owner = fields.next().unwrap_or_default();
        if owner != canonical {
            let collision = Path::new("project-collisions").join(relift_switch_formats::hex(
                &relift_switch_formats::sha256(canonical),
            ));
            let moved_cache = fields.next().is_some_and(|old| old != root);
            let same_recipe = recipe.is_some() && fields.next() == recipe.as_ref().map(|r| &r[..]);
            let moved_project = || {
                std::str::from_utf8(owner)
                    .is_ok_and(|old| matches!(Path::new(old).try_exists(), Ok(false)))
            };
            if !same_recipe
                || cache.join(&collision).try_exists()?
                || !(moved_cache || moved_project())
            {
                return Ok(collision);
            }
        }
    }
    if claim {
        let mut bytes = [canonical, &[0], root, &[0]].concat();
        if let Some(digest) = recipe {
            bytes.extend_from_slice(&digest);
        }
        relift_cache::write_if_changed(&marker, &bytes)?;
    }
    Ok(legacy)
}

/// The import directory of the project in `project`.
///
/// # Errors
///
/// As [`cache_root`], or the project directory has no name.
pub fn import_dir(settings: &Settings, project: &Path) -> Result<PathBuf, BoxError> {
    let name = cache_project_name(project)?.ok_or("the project directory has no name")?;
    let cache = cache_root(settings)?;
    let slot = project_cache_slot(&cache, project, &name, true)?;
    Ok(cache.join(slot).join("import"))
}

pub struct Source<'a> {
    pub path: &'a Path,
    pub guest: Option<&'a str>,
    pub disk: Option<&'a Path>,
}

/// Console system files supplied as part of import.
pub struct SystemData<'a> {
    pub directory: &'a Path,
    pub replace: bool,
}

/// Run the import of the decrypted `dump` (a `.nup` or a dump directory)
/// for the project in the working directory, with the update `update`
/// names (a version or `base`; the newest by default). Shows each stage's
/// files and bytes as they are extracted, then a summary.
///
/// # Errors
///
/// Settings, format or write errors, or an encrypted dump, each as one
/// line.
pub fn run(
    settings: &Settings,
    Source {
        path: dump,
        guest,
        disk,
    }: Source<'_>,
    update: Option<&str>,
    program: Option<&str>,
    system_data: Option<SystemData<'_>>,
    (sysroot, extra): (Option<&Path>, &[String]),
    ui: &mut Ui,
) -> Result<(), BoxError> {
    let genesis_slot = relift_sms_stage::genesis_slot(dump)?;
    let guest = match (genesis_slot, guest) {
        (true, None | Some("genesis")) => {
            crate::guests::by_key("sms").ok_or("SMS stage missing")?
        }
        (true, Some(_)) => {
            return Err("Genesis /M3 board metadata does not match the selected guest".into());
        }
        (false, None) => crate::guests::of_input(dump),
        (false, Some(key)) => {
            let guest =
                crate::guests::by_key(key).ok_or_else(|| format!("unknown guest `{key}`"))?;
            if !guest.is_input(dump) {
                return Err(format!("source does not match guest `{key}`").into());
            }
            guest
        }
    };
    if disk.is_some() && !guest.companion {
        return Err("--disk is for a cartridge ROM whose title also uses a disk".into());
    }
    let sysroot = disk.or(sysroot);
    if sysroot.is_some() && disk.is_none() && !guest.sysroot {
        return Err("--sysroot is for a dynamically linked Linux program".into());
    }
    if system_data.as_ref().is_some_and(|data| data.replace) && !guest.takes_system_data() {
        return Err("--replace-system-data is only for Wii DSP coefficient tables".into());
    }
    if let Some(whole) = guest.whole() {
        return (whole.import)(settings, dump, (update, program), system_data, ui);
    }
    let what = guest.input;
    if program.is_some() || (system_data.is_some() && !guest.takes_system_data()) {
        let has = what
            .strip_suffix(" ROM")
            .or_else(|| what.strip_suffix(" image"))
            .unwrap_or(what);
        return Err(format!(
            "--system-data and --program are for Switch dumps; {has} has no system fonts"
        )
        .into());
    }
    if update.is_some() {
        return Err(format!("--update is for Switch dumps; {what} has no updates").into());
    }
    if let Some(data) = system_data {
        return guest.import_system_data(settings, dump, &data, ui);
    }
    if genesis_slot {
        return crate::toolkit::import(
            &relift_sms_stage::GENESIS_SLOT,
            settings,
            dump,
            (sysroot, extra),
            ui,
        );
    }
    guest.import(settings, dump, (sysroot, extra), ui)
}

/// `relift import` of the decrypted `dump` (a `.nup` or a dump directory)
/// with `--update`, `--program` and `--system-data`.
///
/// # Errors
///
/// Settings, format or write errors, or an encrypted dump, each as one
/// line.
pub(crate) fn import_dump(
    settings: &Settings,
    dump: &Path,
    (update, program): (Option<&str>, Option<&str>),
    system_data: Option<SystemData<'_>>,
    ui: &mut Ui,
) -> Result<(), BoxError> {
    let opts = Options {
        update: match update {
            Some(u) => UpdateSelect::parse(u)?,
            None => UpdateSelect::Newest,
        },
        program: program
            .map(|p| u64::from_str_radix(p.trim_start_matches("0x"), 16))
            .transpose()
            .map_err(|e| format!("--program: not a hex title id ({e})"))?,
    };
    let project = Path::new(".");
    let out = import_dir(settings, project)?;
    let snapshot = snapshot::Stage::new(&cache_root(settings)?)?;
    let title = format!("relift import: {}", dump.display());
    let mut titled = false;
    let rows = [ui.row("exefs"), ui.row("romfs"), ui.row("dlc")];
    let mut stage = Stage::default();
    let report = import_with(dump, snapshot.path(), &opts, &mut |event| match event {
        Event::Begin {
            stage: name,
            files,
            bytes,
        } => {
            let (row, label) = match name {
                "exefs" => (rows[0], "exefs"),
                "romfs" => (rows[1], "romfs"),
                _ => (rows[2], name),
            };
            if !titled {
                titled = true;
                ui.title(&title);
            }
            stage = Stage {
                row,
                total_files: files,
                total_bytes: bytes,
                ..Stage::default()
            };
            ui.begin(row, "extract");
            stage.update(ui, label);
        }
        Event::Chunk(n) => {
            stage.bytes += n;
            stage.update(ui, "");
        }
        Event::File => {
            stage.files += 1;
            stage.update(ui, "");
        }
        Event::End => {
            let mut text = format!("{}, {}", noun(stage.files, "file"), bytes(stage.bytes));
            if let Some(l) = &stage.label {
                text = format!("{l}: {text}");
            }
            ui.done(stage.row, Line::new().text(text));
        }
    })
    .map_err(|err| match err {
        relift_switch_formats::Error::Format(message) if dump.is_file() => {
            relift_switch_formats::Error::Format(format!(
                "{message}; other inputs include cartridge ROMs and unencrypted GameCube discs (ISO, GCM, RVZ, WIA, GCZ, CISO, WBFS, TGC); for Wii, use a decrypted extraction or RVZ/WIA; extract encrypted images with your own tool"
            ))
        }
        other => other,
    })?;
    let game = Game {
        guest: "switch".into(),
        title_id: format!("{:016x}", report.program_id),
        version: report.version,
        dump: dump_identity(dump),
        modules: report
            .modules
            .iter()
            .map(|m| ModuleRef {
                name: m.name.clone(),
                build_id: m.build_id.clone(),
            })
            .collect(),
    };
    check_pin_of(&project.join(crate::projectfile::FILE), &game)?;
    let fonts = match system_data {
        Some(sd) => {
            let (found, missing) = crate::switch::fonts::import(
                sd.directory,
                &snapshot.path().join(crate::switch::fonts::DIR),
            )?;
            let names = |v: &[relift_switch_formats::bfttf::FontType]| {
                v.iter().map(|t| t.name()).collect::<Vec<_>>().join(", ")
            };
            if !missing.is_empty() {
                ui.note(&Line::new().paint(Paint::Yellow, "warning").text(format!(
                    ": --system-data: no {} font in {}",
                    names(&missing),
                    sd.directory.display()
                )));
            }
            format!(", {} system font(s) ({})", found.len(), names(&found))
        }
        None => {
            let previous = snapshot::current(out.clone())?.join(crate::switch::fonts::DIR);
            if previous.is_dir() {
                relift_cache::sync_tree(
                    &previous,
                    &snapshot.path().join(crate::switch::fonts::DIR),
                    &|_| true,
                )?;
            }
            String::new()
        }
    };
    let manifest = project.join("relift.toml");
    let local = game.to_local_toml();
    relift_cache::write_if_changed(
        &snapshot.path().join(crate::info::IMPORT_SOURCE),
        local.as_deref().unwrap_or_default().as_bytes(),
    )?;
    let mut wrote_manifest = false;
    let out = snapshot.publish(&out, |first| {
        check_pin_of(&manifest, &game).map_err(std::io::Error::other)?;
        if first {
            crate::projectfile::write_local(project, local.as_deref())?;
        }
        wrote_manifest = crate::projectfile::write_stub(&manifest, &game.to_toml())?;
        Ok(())
    })?;
    ui.summary(&Line::new().paint(Paint::Green, "imported").text(format!(
        " title {:016x} v{}, {}, {}, {} DLC{}, {} written into {}{}, {}",
        report.program_id,
        report.version,
        noun(report.modules.len() as u64, "module"),
        noun(report.romfs_files as u64, "romfs file"),
        report.dlc.len(),
        fonts,
        noun(report.written as u64, "file"),
        out.display(),
        if wrote_manifest {
            "; wrote relift.toml"
        } else {
            ""
        },
        duration(ui.elapsed()),
    )));
    Ok(())
}

/// The running totals of the import stage in progress.
#[derive(Default)]
struct Stage {
    row: usize,
    total_files: Option<u64>,
    total_bytes: Option<u64>,
    files: u64,
    bytes: u64,
    label: Option<String>,
}

impl Stage {
    fn update(&mut self, ui: &mut Ui, label: &str) {
        if !label.is_empty() {
            self.label = label.strip_prefix("dlc/").map(str::to_string);
        }
        let files = match self.total_files {
            Some(t) => format!("{}/{} files", count(self.files), count(t)),
            None => format!("{} files", count(self.files)),
        };
        ui.update(
            self.row,
            Metrics {
                done: self.bytes,
                total: self.total_bytes,
                bytes: true,
                note: Some(match &self.label {
                    Some(l) => format!("{l}  {files}"),
                    None => files,
                }),
                elapsed: true,
                ..Metrics::default()
            },
        );
    }
}
