//! Browser build receipts. Picker folders are transient; only finished builds enter the library.
use crate::nds_input::declared_originals;
use crate::platform::{BuildCall, BuildInput, BuildKind, Files, StagedCli};
use crate::Entry;
use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};
use std::{
    collections::BTreeMap,
    io,
    path::{Path, PathBuf},
};

const RECORD: &str = "build/browser.json";
const SETTINGS: &str = ".relift-mods/options.json";
const ORDER: &str = ".relift-mods/bundled-order.json";
const NOTICES: &str = "licenses/runtime-NOTICES";

/// The suggested download and the stored program must share one file name.
/// Preserve the original title separately for display and the library receipt.
pub(crate) fn output_name(stem: &str) -> String {
    let mut name = String::new();
    for c in stem.chars() {
        let c = if c.is_control() || r#"/\:*?"<>|"#.contains(c) {
            '_'
        } else {
            c
        };
        if name.len() + c.len_utf8() > 255 - ".wasm".len() {
            break;
        }
        name.push(c);
    }
    name.push_str(".wasm");
    name
}

pub(crate) fn hash(bytes: &[u8]) -> String {
    Sha256::digest(bytes)
        .iter()
        .map(|b| format!("{b:02x}"))
        .collect()
}

#[derive(Serialize, Deserialize)]
pub(crate) struct Receipt {
    /// Absent in receipts predating typed builds.
    kind: Option<BuildKind>,
    #[serde(default)]
    title: String,
    guest: Option<String>,
    inputs: BTreeMap<String, String>,
    originals: BTreeMap<String, String>,
    executable: String,
    program: String,
    /// SHA-256 of the relift.wasm bytes used for this build, not a library key.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    compiler_sha256: Option<String>,
    notices: Option<String>,
    options: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    source_snapshot: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    inventory: Option<serde_json::Value>,
    /// Visible name preferences, not the final hook schedule (`after` still wins).
    #[serde(default, skip_serializing_if = "Option::is_none")]
    built_order: Option<Vec<String>>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    desired_order: Option<Vec<String>>,
    /// Older receipts point directly into build/.
    #[serde(default)]
    versioned: bool,
}

impl Receipt {
    fn unambiguous_project(&self) -> bool {
        self.inputs.contains_key("relift.toml")
            && self.inputs.keys().all(|path| {
                !path.contains(['\\', ':', '\0'])
                    && path.split('/').all(|part| !matches!(part, "" | "." | ".."))
            })
    }

    /// Resolve only exact file bindings. A directory has no single input hash;
    /// neither a matching leaf nor a matching digest elsewhere is an original.
    fn original_digest(&self, slot: &str) -> Option<&str> {
        match (self.guest.as_deref()?, slot) {
            ("nds" | "gb" | "gba" | "sms" | "n64" | "genesis", "game.rom")
            | ("n64", "game.disk")
            | ("linux", "game.program")
            | ("ps1", "game.disc") => {}
            _ => return None,
        }
        let path = self.originals.get(slot)?;
        if path == "relift.toml" {
            return None;
        }
        self.inputs.get(path).map(String::as_str)
    }

    fn display_title(&self, files: &dyn Files, id: &str) -> String {
        if !self.title.trim().is_empty() {
            return self.title.clone();
        }
        self.inputs
            .get("relift.toml")
            .and_then(|digest| matching_recipe(files, id, digest))
            .and_then(|bytes| {
                let doc: toml::Table = toml::from_slice(&bytes).ok()?;
                let title = doc.get("game")?.get("title")?.as_str()?.trim();
                (!title.is_empty()).then(|| title.to_owned())
            })
            .unwrap_or_else(|| {
                self.executable
                    .strip_suffix(".wasm")
                    .filter(|stem| !stem.trim().is_empty())
                    .unwrap_or(id)
                    .to_owned()
            })
    }
}

type ProjectFiles = Vec<(String, Vec<u8>)>;

type InputHashes = BTreeMap<String, String>;

fn input_hashes(entries: &ProjectFiles) -> InputHashes {
    entries
        .iter()
        .map(|(name, bytes)| (name.clone(), hash(bytes)))
        .collect()
}

fn input_id(inputs: &InputHashes) -> String {
    hash(&serde_json::to_vec(inputs).expect("string map"))
}

fn is_original(name: &str, originals: &[PathBuf]) -> bool {
    originals
        .iter()
        .any(|path| Path::new(name).starts_with(path))
}

pub(crate) struct Pending {
    inventory: Result<Option<serde_json::Value>, String>,
    root: PathBuf,
    replacing: Option<PathBuf>,
    receipt: Receipt,
    options: Option<Vec<u8>>,
    source_files: ProjectFiles,
}

/// Verified data for export. Only `open` produces a runnable `Game`.
pub(crate) struct Stored {
    pub kind: BuildKind,
    pub executable: String,
    pub title: String,
    pub program: Vec<u8>,
    pub notices: Option<Vec<u8>>,
    pub options: Option<Vec<u8>>,
}

pub(crate) struct Game {
    pub title: String,
    pub program: Vec<u8>,
    pub notices: Option<Vec<u8>>,
    pub options: Option<Vec<u8>>,
}

fn bundled_game(kind: BuildKind, guest: Option<&str>) -> bool {
    kind == BuildKind::Game && guest.is_some_and(StagedCli::supports_bundled)
}

fn inventory(call: &BuildCall) -> Result<Option<serde_json::Value>, String> {
    let BuildInput::Project(entries) = &call.input else {
        return Ok(None);
    };
    let Some((_, bytes)) = entries.iter().find(|(p, _)| p == "relift.toml") else {
        return Ok(None);
    };
    if !bundled_game(call.kind, call.guest.as_deref()) {
        return Ok(None);
    }
    recipe_inventory(bytes)
}

fn recipe_inventory(bytes: &[u8]) -> Result<Option<serde_json::Value>, String> {
    let mut doc: serde_json::Value = toml::from_slice(bytes).map_err(|e| e.to_string())?;
    let bundled = &doc["mods"]["bundled"];
    if bundled.is_null() || bundled.as_array().is_some_and(Vec::is_empty) {
        return Ok(None);
    }
    if let Some(table) = doc.as_object_mut() {
        table.remove("settings");
    }
    crate::platform::bundled_inventory(&doc).map(Some)
}

/// Keep readable legacy folders when the receipt belongs to this exact input.
/// Before the first build a small marker reserves the folder across retries.
pub(crate) fn raw_folder(
    files: &dyn Files,
    library: &Path,
    stem: &str,
    source: &Path,
) -> io::Result<String> {
    let name = source
        .file_name()
        .ok_or(io::ErrorKind::InvalidInput)?
        .to_string_lossy();
    let digest = files.snapshot(source)?.digest().to_owned();
    let inputs = BTreeMap::from([(name.into_owned(), digest)]);
    let key = hash(&serde_json::to_vec(&inputs)?);
    let fallback = format!("raw-{key}");
    for id in [stem, &fallback] {
        let root = library.join(id);
        let owner = root.join("build/raw-input");
        if files.exists(&root.join(RECORD)) {
            let receipt: Receipt = serde_json::from_slice(&files.read(&root.join(RECORD))?)?;
            if receipt.inputs == inputs {
                return Ok(id.into());
            }
        } else if files.exists(&owner) {
            if files.read(&owner)? == key.as_bytes() {
                return Ok(id.into());
            }
        } else if !files.exists(&root) {
            files.write(&owner, key.as_bytes())?;
            return Ok(id.into());
        }
    }
    Err(io::Error::other(
        "This project folder belongs to another input.",
    ))
}

/// Do not publish a replacement file under a previously reviewed identity.
pub(crate) fn check_raw_owner(
    files: &dyn Files,
    root: &Path,
    name: &str,
    bytes: &crate::platform::FileBytes,
) -> io::Result<()> {
    let inputs = BTreeMap::from([(name.to_owned(), bytes.digest().to_owned())]);
    let owner = root.join("build/raw-input");
    let matches = if files.exists(&root.join(RECORD)) {
        let receipt: Receipt = serde_json::from_slice(&files.read(&root.join(RECORD))?)?;
        receipt.inputs == inputs
    } else {
        !files.exists(&owner)
            || files.read(&owner)? == hash(&serde_json::to_vec(&inputs)?).as_bytes()
    };
    if !matches {
        return Err(io::Error::other(
            "The selected input changed. Select it again.",
        ));
    }
    Ok(())
}

pub(crate) fn valid_compiler_sha256(digest: &str) -> bool {
    digest.len() == 64
        && digest
            .bytes()
            .all(|b| matches!(b, b'0'..=b'9' | b'a'..=b'f'))
}

pub(crate) fn compiler_sha256(files: &dyn Files, id: &str) -> io::Result<Option<String>> {
    Ok(read(files, id)?
        .1
        .compiler_sha256
        .filter(|digest| valid_compiler_sha256(digest)))
}

/// Replay an explicit preference only when the new picker describes the
/// same visible mods. Original game identity is checked by `replacement`.
pub(crate) fn replacement_order(
    files: &dyn Files,
    id: &str,
    call: &BuildCall,
) -> io::Result<Option<Vec<String>>> {
    let (_, previous) = read(files, id)?;
    if previous.guest != call.guest {
        return Ok(None);
    }
    let Some(order) = previous
        .desired_order
        .or(previous.built_order)
        .filter(|names| !names.is_empty())
    else {
        return Ok(None);
    };
    let Some(next) = inventory(call).map_err(io::Error::other)? else {
        return Ok(None);
    };
    let Some(old) = previous.inventory else {
        return Ok(None);
    };
    let visible = |value| -> io::Result<Vec<String>> {
        let (mods, _) = crate::options::inventory(&serde_json::to_vec(&value)?)?;
        let mut names = mods.into_iter().map(|m| m.name).collect::<Vec<_>>();
        names.sort();
        Ok(names)
    };
    Ok((visible(old)? == visible(next)?).then_some(order))
}

fn replay_switch_options(
    old: &serde_json::Value,
    next: &serde_json::Value,
    saved: &[u8],
    staged: Option<&[u8]>,
) -> io::Result<Option<Vec<u8>>> {
    let (old_mods, _) = crate::options::inventory(&serde_json::to_vec(old)?)?;
    let (next_mods, switches) = crate::options::inventory(&serde_json::to_vec(next)?)?;
    let visible_switches = |mods: Vec<crate::options::Bundled>| {
        mods.into_iter()
            .map(|m| (m.name, (m.key, m.on)))
            .collect::<BTreeMap<_, _>>()
    };
    if visible_switches(old_mods) != visible_switches(next_mods) {
        return Ok(None);
    }
    let bundled = |inventory: &serde_json::Value| {
        inventory["bundled"]
            .as_array()
            .ok_or(io::ErrorKind::InvalidData)
            .map(|rows| {
                rows.iter()
                    .filter_map(|row| row["key"].as_str().map(str::to_owned))
                    .collect::<std::collections::BTreeSet<_>>()
            })
    };
    let old_keys = bundled(old)?;
    let next_keys = bundled(next)?;
    let saved: BTreeMap<String, serde_json::Value> = serde_json::from_slice(saved)?;
    let mut options: BTreeMap<String, serde_json::Value> =
        serde_json::from_slice(staged.unwrap_or(b"{}"))?;
    for key in old_keys.intersection(&next_keys) {
        if let Some(value) = saved.get(key) {
            options.insert(key.clone(), value.clone());
        } else {
            options.remove(key);
        }
    }
    let options = serde_json::to_vec(&options)?;
    crate::options::validate_options(&switches, Some(&options))?;
    Ok(Some(options))
}

impl Pending {
    /// Capture the real picker snapshot first; only its publication destination
    /// comes from the selected library entry. Call before enqueueing the build.
    pub(crate) fn replacement(
        files: &dyn Files,
        project: &Path,
        title: &str,
        call: &BuildCall,
        id: &str,
    ) -> io::Result<Self> {
        let mismatch =
            || io::Error::other("Select the same original game used by this library build.");
        let BuildInput::Project(entries) = &call.input else {
            return Err(mismatch());
        };
        let (build, previous) = read(files, id)?;
        if !previous.versioned
            || previous.kind != Some(BuildKind::Game)
            || call.kind != BuildKind::Game
            || previous.guest != call.guest
            || previous.originals.is_empty()
            || previous.originals.len() != call.originals.len()
            || !previous.unambiguous_project()
            || project.starts_with("library")
            || !project
                .components()
                .all(|c| matches!(c, std::path::Component::Normal(_)))
        {
            return Err(mismatch());
        }
        let mut pending = Self::capture(files, project, title, call);
        let staged = &pending.receipt;
        // A duplicate path would have been silently collapsed by collect().
        if entries.len() != staged.inputs.len() || !staged.unambiguous_project() {
            return Err(mismatch());
        }
        for slot in previous.originals.keys() {
            let expected = previous.original_digest(slot).ok_or_else(mismatch)?;
            if staged.original_digest(slot) != Some(expected) {
                return Err(mismatch());
            }
        }
        let (stored, _) = restore_at(files, id, &build, &previous)?;
        if stored.kind != BuildKind::Game {
            return Err(mismatch());
        }
        if let (Some(old), Ok(Some(next)), Some(options)) =
            (&previous.inventory, &pending.inventory, stored.options)
        {
            if old == next {
                pending.options = Some(options);
                pending.receipt.options = previous.options;
            } else if let Some(options) =
                replay_switch_options(old, next, &options, pending.options.as_deref())?
            {
                pending.receipt.options = Some(hash(&options));
                pending.options = Some(options);
            }
        }
        pending.root = Path::new("library").join(id);
        pending.replacing = Some(build);
        Ok(pending)
    }

    pub fn capture(files: &dyn Files, project: &Path, title: &str, call: &BuildCall) -> Self {
        let inputs = match &call.input {
            BuildInput::Raw { name, bytes, .. } => {
                BTreeMap::from([(name.clone(), bytes.digest().to_owned())])
            }
            BuildInput::Project(entries) => input_hashes(entries),
        };
        let source_files: ProjectFiles = match &call.input {
            BuildInput::Project(entries) => declared_originals(files, project)
                .map(|mut excluded| {
                    excluded.extend(call.originals.values().map(PathBuf::from));
                    entries
                        .iter()
                        .filter(|(name, _)| !is_original(name, &excluded))
                        .cloned()
                        .collect()
                })
                .unwrap_or_default(),
            BuildInput::Raw { .. } => Vec::new(),
        };
        let source_snapshot = (!source_files.is_empty()).then(|| {
            let sources = source_files
                .iter()
                .map(|(name, _)| (name.clone(), inputs[name].clone()))
                .collect();
            input_id(&sources)
        });
        let root = if project.parent() == Some(Path::new("library")) {
            project.to_owned()
        } else {
            Path::new("library").join(input_id(&inputs))
        };
        let inventory = inventory(call);
        // Bundled-only games also use this file for settings without mod switches.
        let options = if matches!(inventory, Ok(Some(_)))
            || (call.kind == BuildKind::Game
                && call.guest.as_deref().is_some_and(crate::mods::bundled_only))
        {
            files.read(&project.join(SETTINGS)).ok()
        } else {
            None
        };
        Self {
            root,
            replacing: None,
            receipt: Receipt {
                kind: Some(call.kind),
                inventory: None,
                built_order: match &call.input {
                    BuildInput::Project(entries) if matches!(inventory, Ok(Some(_))) => entries
                        .iter()
                        .find(|(name, _)| name == ORDER)
                        .map(|(_, bytes)| {
                            serde_json::from_slice::<Vec<String>>(bytes).unwrap_or_default()
                        }),
                    _ => None,
                },
                desired_order: None,
                title: title.to_owned(),
                guest: call.guest.clone(),
                inputs,
                originals: call.originals.clone(),
                executable: String::new(),
                program: String::new(),
                compiler_sha256: None,
                notices: None,
                options: options.as_deref().map(hash),
                source_snapshot,
                versioned: true,
            },
            inventory,
            options,
            source_files,
        }
    }

    pub fn set_compiler(&mut self, digest: String) -> io::Result<()> {
        if !valid_compiler_sha256(&digest) {
            return Err(io::Error::other(
                "Missing or invalid browser compiler digest.",
            ));
        }
        self.receipt.compiler_sha256 = Some(digest);
        Ok(())
    }

    pub fn publish(
        &mut self,
        files: &dyn Files,
        output: &Path,
        program: &[u8],
        notices: Option<&[u8]>,
    ) -> io::Result<std::sync::mpsc::Receiver<io::Result<PathBuf>>> {
        if let Some(expected) = &self.replacing {
            let current = self
                .root
                .join("build")
                .join(hash(&files.read(&self.root.join(RECORD))?));
            if &current != expected {
                return Err(io::Error::other("Library build changed. Review it again."));
            }
        }
        self.receipt.inventory = self.inventory.clone().map_err(io::Error::other)?;
        self.receipt.executable = output
            .file_name()
            .ok_or(io::ErrorKind::InvalidInput)?
            .to_string_lossy()
            .into_owned();
        self.receipt.program = hash(program);
        self.receipt.notices = notices.map(hash);
        // OPFS only swaps one file atomically at close. Isolate every payload
        // (including sidecars) until browser.json selects this generation.
        let record = serde_json::to_vec(&self.receipt)?;
        let build = self.root.join("build").join(hash(&record));
        let path = build.join(&self.receipt.executable);
        let mut changes = Vec::new();
        if let Some(snapshot) = &self.receipt.source_snapshot {
            let root = self.root.join("backup").join(snapshot);
            changes.extend(
                std::mem::take(&mut self.source_files)
                    .into_iter()
                    .map(|(name, bytes)| (root.join(name), Some(bytes))),
            );
        }
        if let Some(bytes) = notices {
            changes.push((build.join(NOTICES), Some(bytes.to_vec())));
        }
        if let Some(bytes) = &self.options {
            changes.push((build.join("options.json"), Some(bytes.clone())));
        }
        changes.push((path.clone(), Some(program.to_vec())));
        changes.push((self.root.join(RECORD), Some(record)));
        let (tx, rx) = std::sync::mpsc::channel();
        files.commit(
            changes,
            Box::new(move |result| {
                let _ = tx.send(result.map(|()| path));
            }),
        );
        Ok(rx)
    }
}

pub(crate) struct SavedMods {
    pub guest: String,
    pub catalog: Vec<crate::options::Bundled>,
    /// Empty if only an old order digest survives. Otherwise the visible
    /// preference submitted to the compiler, not its resolved hook schedule.
    pub built_order: Vec<String>,
    pub desired_order: Vec<String>,
    pub switches: std::sync::Arc<[crate::options::Switch]>,
    pub options: Option<Vec<u8>>,
}

fn mod_build(files: &dyn Files, id: &str) -> io::Result<Option<(Receipt, Stored, SavedMods)>> {
    let (build, receipt) = read(files, id)?;
    if receipt.inventory.is_none()
        || !bundled_game(
            receipt.kind.unwrap_or(BuildKind::Game),
            receipt.guest.as_deref(),
        )
    {
        return Ok(None);
    }
    let (stored, mods) = restore_at(files, id, &build, &receipt)?;
    Ok(mods
        .filter(|_| stored.kind == BuildKind::Game)
        .map(|mods| (receipt, stored, mods)))
}

pub(crate) fn saved_mods(files: &dyn Files, id: &str) -> io::Result<Option<SavedMods>> {
    Ok(mod_build(files, id)?.map(|(_, _, mods)| mods))
}

/// Publish both edits as one generation. Changing preferences never changes
/// the recorded compiler inputs or claims the running program was rebuilt.
pub(crate) fn save_mods_with_order(
    files: &dyn Files,
    id: &str,
    options: &[u8],
    order: &[String],
) -> io::Result<std::sync::mpsc::Receiver<io::Result<PathBuf>>> {
    update_mods(files, id, Some(options), Some(order))
}

/// Order-only edit: preserve settings bytes exactly, including hidden switches.
pub(crate) fn save_order(
    files: &dyn Files,
    id: &str,
    order: &[String],
) -> io::Result<std::sync::mpsc::Receiver<io::Result<PathBuf>>> {
    update_mods(files, id, None, Some(order))
}

/// Replace only mod switches (a JSON object of booleans); `{}` resets all
/// switches to their defaults without discarding unrelated settings. The
/// returned path becomes current only after the store acknowledges the receipt.
pub(crate) fn save_mods(
    files: &dyn Files,
    id: &str,
    options: &[u8],
) -> io::Result<std::sync::mpsc::Receiver<io::Result<PathBuf>>> {
    update_mods(files, id, Some(options), None)
}

fn update_mods(
    files: &dyn Files,
    id: &str,
    options: Option<&[u8]>,
    order: Option<&[String]>,
) -> io::Result<std::sync::mpsc::Receiver<io::Result<PathBuf>>> {
    let (mut receipt, stored, mods) = mod_build(files, id)?
        .ok_or_else(|| io::Error::other("No saved bundled mods for this game."))?;
    if let Some(order) = order {
        let mut actual = order.to_vec();
        actual.sort();
        let mut expected = mods.desired_order;
        expected.sort();
        if actual != expected {
            return Err(io::Error::new(
                io::ErrorKind::InvalidInput,
                "Expected every visible bundled mod exactly once.",
            ));
        }
        receipt.desired_order = Some(order.to_vec());
    }
    let options = if let Some(options) = options {
        let choices: BTreeMap<String, bool> = serde_json::from_slice(options)?;
        let inventory = receipt
            .inventory
            .as_ref()
            .ok_or(io::ErrorKind::InvalidData)?;
        let bundled = inventory["bundled"]
            .as_array()
            .ok_or(io::ErrorKind::InvalidData)?;
        let mut settings: BTreeMap<String, serde_json::Value> =
            serde_json::from_slice(stored.options.as_deref().unwrap_or(b"{}"))?;
        // Tuning keys can also start with `mod.`. The inventory includes hidden switches.
        let is_switch =
            |key: &str| key.starts_with("mod.") && bundled.iter().any(|row| row["key"] == key);
        settings.retain(|key, _| !is_switch(key));
        for (key, enabled) in choices {
            if !is_switch(&key) {
                return Err(io::Error::new(
                    io::ErrorKind::InvalidInput,
                    format!("Unknown bundled mod: {key}"),
                ));
            }
            settings.insert(key, enabled.into());
        }
        let options = serde_json::to_vec(&settings)?;
        crate::options::validate_options(&mods.switches, Some(&options))?;
        Some(options)
    } else {
        stored.options
    };
    receipt.options = options.as_deref().map(hash);
    receipt.versioned = true;
    Pending {
        inventory: Ok(receipt.inventory.take()),
        root: Path::new("library").join(id),
        replacing: None,
        receipt,
        options,
        source_files: Vec::new(),
    }
    .publish(
        files,
        Path::new(&stored.executable),
        &stored.program,
        stored.notices.as_deref(),
    )
}

/// Both flat and versioned executables live under `library/<id>/build/`.
pub(crate) fn published_root(output: &Path) -> Option<&Path> {
    if !output.file_name()?.to_str()?.ends_with(".wasm") {
        return None;
    }
    let dir = output.parent()?;
    let build = if dir.file_name()? == "build" {
        dir
    } else {
        dir.parent()?
    };
    let root = build.parent()?;
    (build.ends_with("build")
        && root.parent()? == Path::new("library")
        && root.file_name().is_some())
    .then_some(root)
}

fn read(files: &dyn Files, id: &str) -> io::Result<(PathBuf, Receipt)> {
    let root = Path::new("library").join(id);
    if root.parent() != Some(Path::new("library")) || root.file_name() != Some(id.as_ref()) {
        return Err(io::ErrorKind::InvalidInput.into());
    }
    let record = files.read(&root.join(RECORD))?;
    let receipt: Receipt = serde_json::from_slice(&record)?;
    if Path::new(&receipt.executable).file_name() != Some(receipt.executable.as_ref())
        || !receipt.executable.ends_with(".wasm")
    {
        return Err(io::ErrorKind::InvalidData.into());
    }
    let mut build = root.join("build");
    if receipt.versioned {
        // The exact receipt bytes select the payload, including legacy receipts.
        build.push(hash(&record));
    }
    Ok((build, receipt))
}

pub(crate) fn project_title(files: &dyn Files, project: &Path) -> Option<String> {
    if project.parent() == Some(Path::new("library")) {
        let id = project.file_name()?.to_str()?;
        if let Ok((_, receipt)) = read(files, id) {
            return Some(receipt.display_title(files, id));
        }
    }
    crate::inspect_in(files, project).ok()?.title()
}

pub(crate) struct Backup {
    pub entries: ProjectFiles,
    pub game: Option<Vec<u8>>,
}

fn backup_entries(root: &Path, entries: ProjectFiles) -> ProjectFiles {
    entries
        .into_iter()
        .map(|(name, bytes)| (root.join(name).to_string_lossy().into_owned(), bytes))
        .collect()
}

fn published_backup(
    files: &dyn Files,
    id: &str,
    build: &Path,
    receipt: &Receipt,
    working: Option<ProjectFiles>,
) -> io::Result<Backup> {
    let root = Path::new("library").join(id);
    let (stored, _) = restore_at(files, id, build, receipt)?;
    let sources = if let Some(entries) = working {
        entries
    } else if let Some(snapshot) = &receipt.source_snapshot {
        if !valid_compiler_sha256(snapshot) {
            return Err(io::ErrorKind::InvalidData.into());
        }
        let BuildInput::Project(entries) =
            BuildInput::project(files, &root.join("backup").join(snapshot))?
        else {
            unreachable!()
        };
        if input_id(&input_hashes(&entries)) != *snapshot {
            return Err(io::Error::other(
                "Stored project does not match its receipt.",
            ));
        }
        entries
    } else {
        Vec::new()
    };
    let mut entries = backup_entries(&root.join("project"), sources);
    if receipt.source_snapshot.is_none() && !receipt.inputs.contains_key("relift.toml") {
        let path = root.join("relift.toml");
        if let Ok(bytes) = files.read(&path) {
            entries.push((path.to_string_lossy().into_owned(), bytes));
        }
    }
    let record = root.join(RECORD);
    entries.push((record.to_string_lossy().into_owned(), files.read(&record)?));
    let mut built = vec![(stored.executable, stored.program.clone())];
    if let Some(bytes) = stored.notices {
        built.push((NOTICES.into(), bytes));
    }
    if let Some(bytes) = stored.options {
        built.push(("options.json".into(), bytes));
    }
    entries.extend(backup_entries(build, built));
    Ok(Backup {
        entries,
        game: (stored.kind == BuildKind::Game).then_some(stored.program),
    })
}

pub(crate) fn backup(
    files: &dyn Files,
    project: &Path,
    picked: &BTreeMap<String, PathBuf>,
) -> io::Result<Backup> {
    let in_library = project.parent() == Some(Path::new("library"));
    if in_library && files.exists(&project.join(RECORD)) {
        let id = project
            .file_name()
            .and_then(|name| name.to_str())
            .ok_or(io::ErrorKind::InvalidInput)?;
        let (build, receipt) = read(files, id)?;
        return published_backup(files, id, &build, &receipt, None);
    }
    let mut input = BuildInput::project(files, project)?;
    let mut excluded = declared_originals(files, project).or_else(|error| {
        if in_library
            && files.read(&project.join("relift.toml")).is_ok_and(|bytes| {
                toml::from_slice::<toml::Table>(&bytes)
                    .is_ok_and(|doc| !doc.contains_key("game") && !doc.contains_key("library"))
            })
        {
            Ok(Vec::new())
        } else {
            Err(error)
        }
    })?;
    excluded.extend(
        picked
            .values()
            .filter_map(|path| path.strip_prefix(project).ok())
            .map(Path::to_owned),
    );
    let matching = crate::backend::resolve_project_originals(files, Some(project), picked)
        .ok()
        .and_then(|resolved| {
            input
                .stage_originals(files, project, &resolved, picked)
                .ok()
        });
    let BuildInput::Project(mut sources) = input else {
        unreachable!()
    };
    let matching = matching.and_then(|originals| {
        excluded.extend(originals.values().map(PathBuf::from));
        let inputs = input_hashes(&sources);
        let id = input_id(&inputs);
        let (build, receipt) = read(files, &id).ok()?;
        (receipt.inputs == inputs && receipt.originals == originals).then_some((id, build, receipt))
    });
    sources.retain(|(name, _)| !is_original(name, &excluded));
    if let Some((id, build, receipt)) = matching {
        return published_backup(files, &id, &build, &receipt, Some(sources));
    }
    Ok(Backup {
        entries: backup_entries(project, sources),
        game: None,
    })
}

pub(crate) fn runtime_guest(files: &dyn Files, id: &str) -> io::Result<Option<String>> {
    let (build, receipt) = read(files, id)?;
    if !files.exists(&build.join(&receipt.executable)) {
        return Err(io::ErrorKind::NotFound.into());
    }
    Ok(receipt.guest)
}

pub(crate) fn entries(files: &dyn Files) -> Vec<Entry> {
    scan(files, |_, _, _| {})
}

pub(crate) fn scan(files: &dyn Files, mut visit: impl FnMut(&str, &Path, String)) -> Vec<Entry> {
    files
        .list(Path::new("library"))
        .unwrap_or_default()
        .into_iter()
        .filter_map(|id| {
            let (build, r) = read(files, &id).ok()?;
            let path = build.join(&r.executable);
            files.exists(&path).then(|| {
                let title = r.display_title(files, &id);
                visit(&id, &path, r.program);
                Entry {
                    id,
                    title,
                    detail: format!("{} · WebAssembly", r.guest.unwrap_or_default()),
                }
            })
        })
        .collect()
}

/// Old receipts name the recipe by digest, not picker path.
fn matching_recipe(files: &dyn Files, id: &str, expected: &str) -> Option<Vec<u8>> {
    let matching = |root: PathBuf| {
        files
            .read(&root.join("relift.toml"))
            .ok()
            .filter(|bytes| hash(bytes) == expected)
    };
    let input = Path::new("input");
    matching(Path::new("library").join(id))
        .or_else(|| matching(input.to_owned()))
        .or_else(|| {
            files
                .list(input)
                .ok()?
                .into_iter()
                .map(|name| input.join(name))
                .find_map(matching)
        })
}

fn legacy_inventory(
    files: &dyn Files,
    id: &str,
    expected: Option<&str>,
    options: Option<&[u8]>,
) -> io::Result<Option<serde_json::Value>> {
    if let Some(bytes) = expected.and_then(|digest| matching_recipe(files, id, digest)) {
        if let Some(inventory) = recipe_inventory(&bytes).map_err(io::Error::other)? {
            return Ok(Some(inventory));
        }
    }
    // Without a recipe, old stock builds and default-only builds look identical.
    if let Some(bytes) = options {
        match serde_json::from_slice::<BTreeMap<String, serde_json::Value>>(bytes) {
            Ok(map) if map.keys().any(|key| key.starts_with("mod.")) => {
                return Err(io::Error::other(if expected.is_some() {
                    "Select the original relift.toml and retry to verify saved mods, or rebuild the project."
                } else {
                    "This build lacks a relift.toml digest. Rebuild the project to verify saved mods."
                }));
            }
            Err(error) if expected.is_some() => return Err(error.into()),
            _ => {}
        }
    }
    Ok(None)
}

/// The run worker calls `_start`. Check only the Wasm export directory; a
/// matching string in a name, custom or data section isn't an entry point.
fn exports_start(mut sections: &[u8]) -> Option<bool> {
    fn size(bytes: &mut &[u8]) -> Option<usize> {
        let mut value = 0usize;
        for shift in (0..32).step_by(7) {
            let byte = *bytes.split_off_first()?;
            if shift == 28 && byte > 15 {
                return None;
            }
            value |= usize::from(byte & 0x7f) << shift;
            if byte < 128 {
                return Some(value);
            }
        }
        None
    }
    while let Some(&id) = sections.split_off_first() {
        let len = size(&mut sections)?;
        let mut body = sections.split_off(..len)?;
        if id != 7 {
            continue;
        }
        for _ in 0..size(&mut body)? {
            let len = size(&mut body)?;
            let name = body.split_off(..len)?;
            let kind = *body.split_off_first()?;
            size(&mut body)?; // external index
            if kind == 0 && name == b"_start" {
                return Some(true);
            }
        }
        break;
    }
    Some(false)
}

pub(crate) fn open(files: &dyn Files, id: &str) -> io::Result<Game> {
    let stored = restore(files, id)?;
    if stored.kind != BuildKind::Game {
        return Err(io::Error::other(format!(
            "{} is a library, not a game.",
            stored.executable
        )));
    }
    Ok(Game {
        title: stored.title,
        program: stored.program,
        notices: stored.notices,
        options: stored.options,
    })
}

pub(crate) fn restore(files: &dyn Files, id: &str) -> io::Result<Stored> {
    let (build, r) = read(files, id)?;
    Ok(restore_at(files, id, &build, &r)?.0)
}

fn restore_at(
    files: &dyn Files,
    id: &str,
    build: &Path,
    r: &Receipt,
) -> io::Result<(Stored, Option<SavedMods>)> {
    let title = r.display_title(files, id);
    let verified = |path: &str, expected: &String| -> io::Result<Vec<u8>> {
        let bytes = files.read(&build.join(path))?;
        if hash(&bytes) != *expected {
            return Err(io::Error::other("Stored build does not match its receipt."));
        }
        Ok(bytes)
    };
    let options = r
        .options
        .as_ref()
        .map(|h| verified("options.json", h))
        .transpose()?;
    let legacy;
    let inventory = match &r.inventory {
        Some(inventory) => Some(inventory),
        None if bundled_game(r.kind.unwrap_or(BuildKind::Game), r.guest.as_deref()) => {
            legacy = legacy_inventory(
                files,
                id,
                r.inputs.get("relift.toml").map(String::as_str),
                options.as_deref(),
            )?;
            legacy.as_ref()
        }
        None => None,
    };
    let mods = if let Some(inventory) = inventory {
        let (mut catalog, switches) = crate::options::inventory(&serde_json::to_vec(inventory)?)?;
        let names = |mods: &[crate::options::Bundled]| {
            mods.iter().map(|m| m.name.clone()).collect::<Vec<_>>()
        };
        crate::options::apply_order(&mut catalog, r.built_order.as_deref().unwrap_or_default());
        let built_order = if r.built_order.is_none() && r.inputs.contains_key(ORDER) {
            Vec::new()
        } else {
            names(&catalog)
        };
        if let Some(order) = &r.desired_order {
            crate::options::apply_order(&mut catalog, order);
        }
        let desired_order = names(&catalog);
        crate::options::validate_options(&switches, options.as_deref())?;
        Some(SavedMods {
            guest: r.guest.clone().unwrap_or_default(),
            catalog,
            built_order,
            desired_order,
            switches,
            options: options.clone(),
        })
    } else {
        None
    };
    // Both [library] and [[library]] builds recorded the original input slots
    // before receipts gained a kind. Never use the guest or filename as a hint.
    let library_slots = r
        .originals
        .keys()
        .any(|slot| slot.starts_with("library.") || slot.starts_with("library["));
    let program = verified(&r.executable, &r.program)?;
    // Slotless legacy records and even a stale game tag must not send a
    // reactor to the run worker. Keep the verified bytes available to export.
    let non_command = program
        .strip_prefix(b"\0asm\x01\0\0\0")
        .is_some_and(|sections| exports_start(sections) != Some(true));
    let kind = if library_slots || non_command {
        BuildKind::Library
    } else {
        r.kind.unwrap_or(BuildKind::Game)
    };
    let stored = Stored {
        kind,
        title,
        program,
        executable: r.executable.clone(),
        notices: r
            .notices
            .as_ref()
            .map(|h| verified(NOTICES, h))
            .transpose()?,
        options,
    };
    Ok((stored, mods))
}
#[cfg(test)]
mod tests {
    use super::*;
    use crate::platform::{DurableFiles, MemFiles, Store};
    use std::sync::{Arc, Mutex};

    #[test]
    fn manage_only_accepts_library_build_outputs() {
        assert_eq!(
            published_root(Path::new("library/pad/build/pad.wasm")),
            Some(Path::new("library/pad"))
        );
        for path in [
            "input/project-1/build/pad.wasm",
            "library/build/pad.wasm",
            "library/../build/pad.wasm",
            "library/pad/build/../pad.wasm",
            "library/pad/build/browser.json",
        ] {
            assert_eq!(published_root(Path::new(path)), None, "{path}");
        }
    }

    #[derive(Default)]
    struct Diskless {
        bytes: Mutex<BTreeMap<PathBuf, Vec<u8>>>,
        fail_at: Mutex<Option<&'static str>>,
    }
    impl Diskless {
        fn reopen(self: &Arc<Self>) -> DurableFiles {
            let files = DurableFiles::new(MemFiles::default(), self.clone(), ["library"]);
            for (path, bytes) in self.bytes.lock().unwrap().iter() {
                assert!(path.starts_with("library"));
                files.restore(path, bytes);
            }
            files
        }
    }
    impl Store for Diskless {
        fn commit(
            &self,
            changes: &[crate::platform::FileChange],
            done: crate::platform::CommitDone,
        ) {
            for (path, bytes) in changes {
                // Earlier writes have closed and will survive a reload.
                if self
                    .fail_at
                    .lock()
                    .unwrap()
                    .is_some_and(|name| path.ends_with(name))
                {
                    return done(Err(io::Error::other("QuotaExceededError")));
                }
                match bytes {
                    Some(bytes) => self.put(path, bytes),
                    None => self.delete(path),
                }
            }
            done(Ok(()));
        }
        fn put(&self, path: &Path, bytes: &[u8]) {
            self.bytes
                .lock()
                .unwrap()
                .insert(path.to_owned(), bytes.to_vec());
        }
        fn delete(&self, path: &Path) {
            self.bytes.lock().unwrap().remove(path);
        }
    }
    // A WASI reactor exporting _initialize, but not _start.
    const REACTOR: &[u8] = b"\0asm\x01\0\0\0\x01\x04\x01\x60\0\0\x03\x02\x01\0\x07\x0f\x01\x0b_initialize\0\0\x0a\x04\x01\x02\0\x0b";

    #[test]
    fn restart_keeps_a_library_discoverable_but_not_playable() {
        let store = Arc::new(Diskless::default());
        let root = Path::new("library/demo");
        let call = BuildCall {
            kind: crate::platform::BuildKind::Library,
            input: BuildInput::Project(vec![("relift.toml".into(), b"[library]".to_vec())]),
            guest: Some("linux".into()),
            originals: BTreeMap::new(),
            jobs: 1,
        };
        let path = Pending::capture(&store.reopen(), root, "Demo", &call)
            .publish(
                &store.reopen(),
                Path::new("demo.wasm"),
                REACTOR,
                Some(b"license"),
            )
            .unwrap()
            .try_recv()
            .unwrap()
            .unwrap();
        let cold = store.reopen();
        let record: serde_json::Value =
            serde_json::from_slice(&cold.read(&root.join(RECORD)).unwrap()).unwrap();
        assert_eq!(record["kind"], "library");
        assert_eq!(entries(&cold)[0].id, "demo");
        assert!(open(&cold, "demo").is_err());
        let stored = restore(&cold, "demo").unwrap();
        assert_eq!(stored.kind, BuildKind::Library);
        assert_eq!(stored.executable, "demo.wasm");
        assert_eq!(stored.program, REACTOR);
        assert_eq!(stored.notices.unwrap(), b"license");
        assert_eq!(cold.read(&path).unwrap(), REACTOR);
    }

    #[test]
    fn legacy_library_slots_survive_restart_without_rewriting_receipts() {
        for (slot, versioned) in [("library.root", true), ("library[0].abi", false)] {
            let files = MemFiles::default();
            let build = Path::new("library/demo/build");
            let receipt = build.join("browser.json");
            let record = serde_json::to_vec(&serde_json::json!({
                "guest": "linux", "originals": { (slot): "demo" },
                "inputs": { "demo": hash(b"input") }, "versioned": versioned,
                "executable": "demo.wasm", "program": hash(REACTOR),
            }))
            .unwrap();
            files.write(&receipt, &record).unwrap();
            let dir = if versioned {
                build.join(hash(&record))
            } else {
                build.to_owned()
            };
            let path = dir.join("demo.wasm");
            files.write(&path, REACTOR).unwrap();
            assert!(open(&files, "demo").is_err());
            assert_eq!(restore(&files, "demo").unwrap().kind, BuildKind::Library);
            assert_eq!(files.read(&receipt).unwrap(), record);
            files.write(&path, b"corrupt").unwrap();
            assert!(restore(&files, "demo").is_err());
        }
    }

    #[test]
    fn slotless_receipts_require_a_command_export_to_launch_wasm() {
        // Same guest, same path, same original slots. The game must still run.
        let command = b"\0asm\x01\0\0\0\x01\x04\x01\x60\0\0\x03\x02\x01\0\x07\x0a\x01\x06_start\0\0\x0a\x04\x01\x02\0\x0b";
        let files = MemFiles::default();
        let build = Path::new("library/demo/build");
        let save = Path::new("relift-data/demo/save");
        files.write(save, b"progress").unwrap();
        for (bytes, playable) in [(command.as_slice(), true), (REACTOR, false)] {
            let mut record = serde_json::json!({
                "guest": "linux", "originals": {}, "inputs": {},
                "executable": "demo.wasm", "program": hash(bytes),
            });
            files.write(&build.join("demo.wasm"), bytes).unwrap();
            for explicit in [false, true] {
                if explicit {
                    record["kind"] = "game".into();
                }
                files
                    .write(
                        &build.join("browser.json"),
                        &serde_json::to_vec(&record).unwrap(),
                    )
                    .unwrap();
                assert_eq!(open(&files, "demo").is_ok(), playable);
                assert_eq!(restore(&files, "demo").unwrap().program, bytes);
                assert_eq!(files.read(save).unwrap(), b"progress");
            }
        }
    }

    #[test]
    fn bundled_switches_survive_the_picker_with_defaults_and_overrides() {
        for guest in ["gb", "gba", "nds", "n64"] {
            let store = Arc::new(Diskless::default());
            let project = Path::new("input/game");
            let recipe =
                format!("[game]\nguest='{guest}'\n[[mods.bundled]]\nname='speed'\ndefault=true\n");
            let call = BuildCall {
                kind: BuildKind::Game,
                input: BuildInput::Project(vec![("relift.toml".into(), recipe.into_bytes())]),
                guest: Some(guest.into()),
                originals: BTreeMap::new(),
                jobs: 1,
            };
            for saved in [
                None,
                Some(r#"{"mod.speed":false}"#),
                Some(r#"{"mod.speed":true}"#),
                None,
            ] {
                let files = store.reopen();
                if let Some(json) = saved {
                    files
                        .write(&project.join(SETTINGS), json.as_bytes())
                        .unwrap();
                }
                Pending::capture(&files, project, "Game", &call)
                    .publish(&files, Path::new("game.wasm"), b"program", None)
                    .unwrap()
                    .try_recv()
                    .unwrap()
                    .unwrap();
                drop(files);
                let cold = store.reopen();
                let id = &entries(&cold)[0].id;
                let inventory = read(&cold, id)
                    .unwrap()
                    .1
                    .inventory
                    .expect("saved inventory");
                assert_eq!(inventory["guest"], guest);
                assert_eq!(inventory["settings"][0]["key"], "mod.speed");
                assert_eq!(inventory["settings"][0]["default"], true);
                let restored = restore(&cold, id).unwrap();
                assert_eq!(restored.options.as_deref(), saved.map(str::as_bytes));
            }
        }
    }

    #[test]
    fn stale_options_do_not_enable_mods_for_other_builds() {
        let files = MemFiles::default();
        let project = Path::new("input/game");
        files
            .write(&project.join(SETTINGS), br#"{"mod.speed":true}"#)
            .unwrap();
        let bundled = "[[mods.bundled]]\nname='speed'";
        for (kind, guest, mods) in [
            (BuildKind::Game, "gb", ""),
            (BuildKind::Game, "gb", "[mods]\nbundled=[]"),
            (BuildKind::Game, "sms", bundled),
            (BuildKind::Game, "switch", bundled),
            (BuildKind::Library, "nds", bundled),
        ] {
            let recipe = format!("[game]\nguest='{guest}'\n{mods}");
            let call = BuildCall {
                kind,
                input: BuildInput::Project(vec![("relift.toml".into(), recipe.into_bytes())]),
                guest: Some(guest.into()),
                originals: BTreeMap::new(),
                jobs: 1,
            };
            let pending = Pending::capture(&files, project, "Game", &call);
            assert!(pending.inventory.unwrap().is_none());
            assert!(pending.options.is_none());
        }
    }

    #[test]
    fn stored_launch_checks_the_published_inventory_after_restart() {
        let store = Arc::new(Diskless::default());
        let files = store.reopen();
        let project = Path::new("input/game");
        let call = BuildCall {
            kind: crate::platform::BuildKind::Game,
            input: BuildInput::Project(vec![("relift.toml".into(), RECIPE.to_vec())]),
            guest: Some("nds".into()),
            originals: BTreeMap::new(),
            jobs: 1,
        };
        for (saved, reason) in [
            (None, Some("requires mod.base")),
            (
                Some(r#"{"mod.base":true,"mod.other":true}"#),
                Some("conflicts with mod.addon"),
            ),
            (Some(r#"{"mod.base":true}"#), None),
        ] {
            if let Some(json) = saved {
                files
                    .write(&project.join(SETTINGS), json.as_bytes())
                    .unwrap();
            }
            Pending::capture(&files, project, "Game", &call)
                .publish(&files, Path::new("game.wasm"), b"program", None)
                .unwrap()
                .try_recv()
                .unwrap()
                .unwrap();
            let cold = store.reopen();
            let game = open(&cold, &entries(&cold)[0].id);
            if let Some(reason) = reason {
                assert!(game
                    .err()
                    .expect("invalid launch")
                    .to_string()
                    .contains(reason));
            } else {
                assert_eq!(game.unwrap().options.as_deref(), saved.map(str::as_bytes));
            }
        }
    }

    fn pixels(path: &str, rom: &[u8], palette: &[u8]) -> BuildCall {
        let manifest = format!(
            "[game]\nguest='nds'\nrom='{path}'\nrom_sha256='{}'\n",
            hash(rom)
        );
        BuildCall {
            kind: BuildKind::Game,
            guest: Some("nds".into()),
            input: BuildInput::Project(vec![
                ("relift.toml".into(), manifest.into_bytes()),
                (path.into(), rom.to_vec()),
                (".relift-originals-0/0/pixels.nds".into(), b"abc".to_vec()),
                ("c/palette.c".into(), palette.to_vec()),
            ]),
            originals: BTreeMap::from([("game.rom".into(), path.into())]),
            jobs: 1,
        }
    }

    fn publish_pixels(files: &dyn Files, pending: &mut Pending, program: &[u8]) -> PathBuf {
        pending
            .publish(files, Path::new("Pixels.wasm"), program, None)
            .unwrap()
            .try_recv()
            .unwrap()
            .unwrap()
    }

    fn pixels_library(files: &dyn Files) -> String {
        let call = pixels("pixels.nds", b"abc", b"blue");
        let mut pending = Pending::capture(files, Path::new("input/first"), "Pixels", &call);
        publish_pixels(files, &mut pending, b"old");
        entries(files).remove(0).id
    }

    #[test]
    fn an_n64_disk_original_is_a_file_binding() {
        let files = MemFiles::default();
        let manifest = format!(
            "[game]\nguest='n64'\ndisk='image.n64dd'\ndisk_sha256='{}'\n",
            hash(b"disk")
        );
        let call = BuildCall {
            kind: BuildKind::Game,
            guest: Some("n64".into()),
            input: BuildInput::Project(vec![
                ("relift.toml".into(), manifest.into_bytes()),
                ("image.n64dd".into(), b"disk".to_vec()),
            ]),
            originals: BTreeMap::from([("game.disk".into(), "image.n64dd".into())]),
            jobs: 1,
        };
        let pending = Pending::capture(&files, Path::new("input/disk"), "Disk", &call);
        assert_eq!(
            pending.receipt.original_digest("game.disk"),
            Some(hash(b"disk").as_str())
        );
        assert_eq!(pending.receipt.original_digest("game.other"), None);
    }

    #[test]
    fn replacement_uses_selected_entry_and_staged_settings() {
        let store = Arc::new(Diskless::default());
        let files = store.reopen();
        let id = pixels_library(&files);
        let root = Path::new("library").join(&id);
        let project = Path::new("input/second");
        let save = PathBuf::from(format!("relift_save_v1_nds_{}", hash(b"abc")))
            .join("relift/save/cart.sav");
        files.write(&save, b"progress").unwrap();
        files.write(&root.join(SETTINGS), b"old options").unwrap();
        files.write(&project.join(SETTINGS), b"{}").unwrap();
        let call = pixels("renamed.nds", b"abc", b"green");
        let fresh = Pending::capture(&files, project, "Pixels", &call);
        assert_ne!(fresh.root, root);
        let mut pending = Pending::replacement(&files, project, "Pixels", &call, &id).unwrap();
        files.remove(project).unwrap();
        assert_eq!(open(&files, &id).unwrap().program, b"old");
        let output = publish_pixels(&files, &mut pending, b"new");
        assert_eq!(published_root(&output), Some(root.as_path()));
        assert_eq!(files.read(&save).unwrap(), b"progress");
        let files = store.reopen();
        assert_eq!(entries(&files).len(), 1);
        let game = open(&files, &id).unwrap();
        assert_eq!(game.program, b"new");
        assert_eq!(game.options.unwrap(), b"{}");
        assert_eq!(
            read(&files, &id).unwrap().1.original_digest("game.rom"),
            Some(hash(b"abc").as_str())
        );
    }

    #[test]
    fn replacement_refuses_new_pin_with_same_name_and_old_decoy() {
        let files = MemFiles::default();
        let id = pixels_library(&files);
        let changed = pixels("pixels.nds", b"xyz", b"green");
        assert!(
            Pending::replacement(&files, Path::new("input/new"), "Pixels", &changed, &id).is_err()
        );
        assert_eq!(open(&files, &id).unwrap().program, b"old");
    }

    #[test]
    fn replacement_rejects_duplicate_staged_paths_before_hash_map_collapse() {
        let files = MemFiles::default();
        let id = pixels_library(&files);
        let mut call = pixels("pixels.nds", b"xyz", b"green");
        let BuildInput::Project(inputs) = &mut call.input else {
            unreachable!()
        };
        inputs.push(("pixels.nds".into(), b"abc".to_vec()));
        assert!(
            Pending::replacement(&files, Path::new("input/new"), "Pixels", &call, &id).is_err()
        );
    }

    #[test]
    fn replacement_rechecks_the_selected_receipt_before_publish() {
        let files = MemFiles::default();
        let id = pixels_library(&files);
        let call = pixels("pixels.nds", b"abc", b"green");
        let make =
            || Pending::replacement(&files, Path::new("input/new"), "Pixels", &call, &id).unwrap();
        let mut stale = make();
        publish_pixels(&files, &mut make(), b"newer");
        assert!(stale
            .publish(&files, Path::new("Pixels.wasm"), b"stale", None)
            .is_err());
        assert_eq!(open(&files, &id).unwrap().program, b"newer");
    }

    #[test]
    fn replacement_rejects_unknown_or_ambiguous_bindings() {
        for (guest, slot, path) in [
            ("nds", "game.import_dir", "pixels.nds"),
            ("nds", "game.rom", "../pixels.nds"),
            ("nds", "game.rom", "folder//pixels.nds"),
            ("nds", "game.rom", "./pixels.nds"),
            ("", "game.rom", "pixels.nds"),
            ("nds", "library.root", "pixels.nds"),
        ] {
            let files = MemFiles::default();
            let mut call = pixels(path, b"abc", b"green");
            call.guest = Some(guest.into());
            call.originals = BTreeMap::from([(slot.into(), path.into())]);
            let project = Path::new("input/new");
            publish_pixels(
                &files,
                &mut Pending::capture(&files, project, "Pixels", &call),
                b"old",
            );
            let id = entries(&files).remove(0).id;
            assert!(
                Pending::replacement(&files, project, "Pixels", &call, &id).is_err(),
                "{guest} {slot} {path}"
            );
        }
    }

    #[test]
    fn compiler_identity_only_exposes_canonical_digests() {
        let files = MemFiles::default();
        let id = pixels_library(&files);
        assert_eq!(compiler_sha256(&files, &id).unwrap(), None);
        let record = Path::new("library").join(&id).join(RECORD);
        let (_, mut receipt) = read(&files, &id).unwrap();
        for value in ["bad".to_owned(), "A".repeat(64), hash(b"compiler")] {
            receipt.compiler_sha256 = Some(value.clone());
            files
                .write(&record, &serde_json::to_vec(&receipt).unwrap())
                .unwrap();
            assert_eq!(
                compiler_sha256(&files, &id).unwrap(),
                (value == hash(b"compiler")).then_some(value)
            );
        }
    }

    #[test]
    fn replacement_refuses_library_as_staged_settings_source() {
        let files = MemFiles::default();
        let id = pixels_library(&files);
        let call = pixels("pixels.nds", b"abc", b"green");
        let target = Path::new("library").join(&id);
        assert!(Pending::replacement(&files, &target, "Pixels", &call, &id).is_err());
    }

    #[test]
    fn replacement_rejects_a_second_spelling_of_the_same_input() {
        let files = MemFiles::default();
        let id = pixels_library(&files);
        let mut call = pixels("pixels.nds", b"abc", b"green");
        let BuildInput::Project(inputs) = &mut call.input else {
            unreachable!()
        };
        inputs.push(("./pixels.nds".into(), b"xyz".to_vec()));
        assert!(
            Pending::replacement(&files, Path::new("input/new"), "Pixels", &call, &id).is_err()
        );
    }

    #[test]
    fn replacement_requires_a_complete_bound_game() {
        let files = MemFiles::default();
        let id = pixels_library(&files);
        let project = Path::new("input/new");
        let make = || pixels("pixels.nds", b"abc", b"green");
        let reject =
            |call| assert!(Pending::replacement(&files, project, "Pixels", &call, &id).is_err());
        let mut call = make();
        call.kind = BuildKind::Library;
        reject(call);
        let mut call = make();
        call.guest = Some("gba".into());
        reject(call);
        let mut call = make();
        call.originals.clear();
        reject(call);
        let mut call = make();
        call.originals.insert("game.rom".into(), "missing".into());
        reject(call);
        let mut call = make();
        call.originals
            .insert("game.disc".into(), "pixels.nds".into());
        reject(call);
        assert_eq!(open(&files, &id).unwrap().program, b"old");
    }

    #[test]
    fn restart() {
        let store = Arc::new(Diskless::default());
        let files = DurableFiles::new(MemFiles::default(), store.clone(), ["library"]);
        let project = Path::new("input/chosen");
        files.write(&project.join(SETTINGS), b"{}").unwrap();
        let call = BuildCall {
            kind: crate::platform::BuildKind::Game,
            input: BuildInput::Project(vec![("rom".into(), b"rom".to_vec())]),
            guest: Some("nds".into()),
            originals: BTreeMap::from([("game.rom".into(), "rom".into())]),
            jobs: 1,
        };
        let mut pending = Pending::capture(&files, project, "Chosen", &call);
        files.write(&project.join(SETTINGS), b"changed").unwrap();
        let path = pending
            .publish(
                &files,
                Path::new("input/chosen/build/chosen.wasm"),
                b"\0asm built",
                Some(b"notice"),
            )
            .unwrap()
            .try_recv()
            .unwrap()
            .unwrap();
        drop(files);
        let files = store.reopen();
        let rows = entries(&files);
        assert_eq!(rows.len(), 1, "No saved Library entry after picker dropped");
        let id = &rows[0].id;
        let (_, receipt) = read(&files, id).unwrap();
        assert_eq!(receipt.inputs[&receipt.originals["game.rom"]], hash(b"rom"));
        let game = open(&files, id).unwrap();
        assert_eq!(game.title, "Chosen");
        assert_eq!(game.program, b"\0asm built");
        assert_eq!(game.options.unwrap(), b"{}");
        assert_eq!(game.notices.unwrap(), b"notice");
        files.write(&path, b"other").unwrap();
        assert!(open(&files, id).is_err());
        assert!(open(&files, "../input/chosen").is_err());
    }

    fn saved_game(guest: &str) -> (Arc<Diskless>, String) {
        saved_game_with_mods(guest, "[[mods.bundled]]\nname='speed'\ndefault=true", None)
    }

    fn saved_game_with_mods(
        guest: &str,
        mods: &str,
        options: Option<&[u8]>,
    ) -> (Arc<Diskless>, String) {
        let store = Arc::new(Diskless::default());
        let files = store.reopen();
        let recipe = format!("[game]\nguest='{guest}'\n{mods}\n");
        let call = BuildCall {
            kind: BuildKind::Game,
            input: BuildInput::Project(vec![("relift.toml".into(), recipe.into_bytes())]),
            guest: Some(guest.into()),
            originals: BTreeMap::new(),
            jobs: 1,
        };
        let project = Path::new("input/game");
        if let Some(bytes) = options {
            files.write(&project.join(SETTINGS), bytes).unwrap();
        }
        Pending::capture(&files, project, "Game", &call)
            .publish(&files, Path::new("game.wasm"), b"program", Some(b"license"))
            .unwrap()
            .try_recv()
            .unwrap()
            .unwrap();
        (store, entries(&files).remove(0).id)
    }

    const PAIR: &str = "[[mods.bundled]]\nname='first'\n[[mods.bundled]]\nname='second'";

    #[test]
    fn saved_order_does_not_guess_legacy_hash_only_build_preferences() {
        let (store, id) = saved_game_with_mods("nds", PAIR, None);
        let path = Path::new("library").join(&id).join(RECORD);
        let mut disk = store.bytes.lock().unwrap();
        let old = disk[&path].clone();
        let mut receipt: serde_json::Value = serde_json::from_slice(&old).unwrap();
        receipt["inputs"][".relift-mods/bundled-order.json"] =
            hash(br#"["second","first"]"#).into();
        let record = serde_json::to_vec(&receipt).unwrap();
        let build = path.parent().unwrap();
        for file in ["game.wasm", NOTICES] {
            let bytes = disk[&build.join(hash(&old)).join(file)].clone();
            disk.insert(build.join(hash(&record)).join(file), bytes);
        }
        disk.insert(path, record);
        drop(disk);
        let mods = saved_mods(&store.reopen(), &id).unwrap().unwrap();
        assert!(mods.built_order.is_empty());
        assert_eq!(mods.desired_order, ["first", "second"]);
        save_order(&store.reopen(), &id, &["second".into(), "first".into()])
            .unwrap()
            .try_recv()
            .unwrap()
            .unwrap();
        let mods = saved_mods(&store.reopen(), &id).unwrap().unwrap();
        assert_eq!(mods.catalog[0].name, "second");
        assert!(mods.built_order.is_empty());
    }

    #[test]
    fn saved_order_is_atomic_with_switches_and_independent_of_built_order() {
        let (store, id) = saved_game_with_mods("nds", PAIR, Some(br#"{"sound":7}"#));
        let files = store.reopen();
        let save = Path::new("relift-data/game/save");
        files.write(save, b"progress").unwrap();
        let reverse = ["second".to_owned(), "first".to_owned()];
        let original = ["first".to_owned(), "second".to_owned()];
        let on = br#"{"mod.first":true}"#;
        save_mods_with_order(&files, &id, on, &reverse)
            .unwrap()
            .try_recv()
            .unwrap()
            .unwrap();
        let check = |files: &dyn Files| {
            let mods = saved_mods(files, &id).unwrap().unwrap();
            assert_eq!(mods.desired_order, reverse);
            assert_eq!(mods.built_order, original);
            let game = open(files, &id).unwrap();
            assert_eq!(game.options.unwrap(), br#"{"mod.first":true,"sound":7}"#);
            assert_eq!(game.program, b"program");
            assert_eq!(game.notices.unwrap(), b"license");
        };
        check(&store.reopen());
        let before = store.bytes.lock().unwrap().clone();
        for bad in [
            vec![],
            vec!["first".into()],
            vec!["first".into(), "first".into()],
            vec!["second".into(), "missing".into()],
        ] {
            assert!(save_order(&files, &id, &bad).is_err());
            assert_eq!(*store.bytes.lock().unwrap(), before);
        }
        *store.fail_at.lock().unwrap() = Some("browser.json");
        assert!(save_mods_with_order(&files, &id, b"{}", &original)
            .unwrap()
            .try_recv()
            .unwrap()
            .is_err());
        check(&files);
        check(&store.reopen());
        assert_eq!(files.read(save).unwrap(), b"progress");
        *store.fail_at.lock().unwrap() = None;
        save_mods(&files, &id, b"{}")
            .unwrap()
            .try_recv()
            .unwrap()
            .unwrap();
        assert_eq!(
            saved_mods(&store.reopen(), &id)
                .unwrap()
                .unwrap()
                .desired_order,
            reverse
        );
        save_order(&files, &id, &original)
            .unwrap()
            .try_recv()
            .unwrap()
            .unwrap();
        let mods = saved_mods(&store.reopen(), &id).unwrap().unwrap();
        assert_eq!(mods.desired_order, original);
        assert_eq!(mods.options.unwrap(), br#"{"sound":7}"#);
    }

    #[test]
    fn saved_order_only_becomes_built_after_replacement_publication() {
        let store = Arc::new(Diskless::default());
        let files = store.reopen();
        let project = Path::new("input/game");
        let recipe = format!("[game]\nguest='nds'\n{PAIR}");
        let mut call = BuildCall {
            kind: BuildKind::Game,
            input: BuildInput::Project(vec![
                ("relift.toml".into(), recipe.into_bytes()),
                ("game.nds".into(), b"rom".to_vec()),
            ]),
            guest: Some("nds".into()),
            originals: [("game.rom".into(), "game.nds".into())].into(),
            jobs: 1,
        };
        let output = Path::new("demo.wasm");
        Pending::capture(&files, project, "Game", &call)
            .publish(&files, output, b"first build", None)
            .unwrap()
            .try_recv()
            .unwrap()
            .unwrap();
        let id = entries(&files).remove(0).id;
        assert!(replacement_order(&files, &id, &call).unwrap().is_none());
        let reverse = vec!["second".to_owned(), "first".to_owned()];
        let on = br#"{"mod.first":true}"#;
        save_mods_with_order(&files, &id, on, &reverse)
            .unwrap()
            .try_recv()
            .unwrap()
            .unwrap();
        let order = replacement_order(&files, &id, &call).unwrap();
        assert_eq!(order.as_ref(), Some(&reverse));
        let BuildInput::Project(entries) = &mut call.input else {
            unreachable!()
        };
        entries.push((
            ".relift-mods/bundled-order.json".into(),
            serde_json::to_vec(&reverse).unwrap(),
        ));
        let mut pending = Pending::replacement(&files, project, "Game", &call, &id).unwrap();
        *store.fail_at.lock().unwrap() = Some("browser.json");
        assert!(pending
            .publish(&files, output, b"new", None)
            .unwrap()
            .try_recv()
            .unwrap()
            .is_err());
        let old = saved_mods(&store.reopen(), &id).unwrap().unwrap();
        assert_ne!(old.built_order, old.desired_order);
        assert_eq!(old.options.unwrap(), on);
        *store.fail_at.lock().unwrap() = None;
        pending
            .publish(&files, output, b"new", None)
            .unwrap()
            .try_recv()
            .unwrap()
            .unwrap();
        let new = saved_mods(&store.reopen(), &id).unwrap().unwrap();
        assert_eq!(new.built_order, reverse);
        assert_eq!(new.desired_order, reverse);
        assert_eq!(new.options.unwrap(), on);
    }

    const REVERSE: [&str; 2] = ["second", "first"];
    const SECOND_DISABLED: &[u8] = br#"{"mod.second":false}"#;

    fn replacement_switch_fixture(
        extra_mods: &str,
        options: &[u8],
    ) -> (MemFiles, String, BuildCall) {
        let files = MemFiles::default();
        let project = Path::new("input/game");
        let mut call = pixels("pixels.nds", b"abc", b"blue");
        let BuildInput::Project(inputs) = &mut call.input else {
            unreachable!()
        };
        inputs[0]
            .1
            .extend_from_slice(format!("{PAIR}\ndefault=true\n{extra_mods}").as_bytes());
        publish_pixels(
            &files,
            &mut Pending::capture(&files, project, "Game", &call),
            b"old",
        );
        let id = entries(&files).remove(0).id;
        let reverse = REVERSE.map(str::to_owned);
        save_mods_with_order(&files, &id, options, &reverse)
            .unwrap()
            .try_recv()
            .unwrap()
            .unwrap();
        (files, id, call)
    }

    fn replacement_preserves_saved_switches(bundled_change: &str) {
        let (files, id, mut call) = replacement_switch_fixture("", SECOND_DISABLED);
        let BuildInput::Project(inputs) = &mut call.input else {
            unreachable!()
        };
        inputs[0].1.extend_from_slice(bundled_change.as_bytes());
        let reverse = REVERSE.map(str::to_owned);
        assert_eq!(
            replacement_order(&files, &id, &call).unwrap(),
            Some(reverse.to_vec())
        );
        let BuildInput::Project(inputs) = &mut call.input else {
            unreachable!()
        };
        inputs.push((ORDER.into(), serde_json::to_vec(&reverse).unwrap()));
        let mut pending =
            Pending::replacement(&files, Path::new("input/game"), "Game", &call, &id).unwrap();
        publish_pixels(&files, &mut pending, b"new");
        let mods = saved_mods(&files, &id).unwrap().unwrap();
        assert_eq!(mods.built_order, reverse);
        assert_eq!(mods.options.as_deref(), Some(SECOND_DISABLED));
        assert_eq!(open(&files, &id).unwrap().options.unwrap(), SECOND_DISABLED);
    }

    #[test]
    fn replacement_preserves_saved_switches_after_a_label_change() {
        replacement_preserves_saved_switches("label='Updated title'\n");
    }

    #[test]
    fn replacement_preserves_saved_switches_after_a_hidden_addition() {
        replacement_preserves_saved_switches("[[mods.bundled]]\nname='third'\nhidden=true\n");
    }

    #[test]
    fn replacement_drops_removed_hidden_switches_but_keeps_picker_tuning() {
        let extra = "[[mods.bundled]]\nname='third'\nhidden=true\n";
        let (files, id, mut call) =
            replacement_switch_fixture(extra, br#"{"mod.second":false,"mod.third":true}"#);
        let BuildInput::Project(inputs) = &mut call.input else {
            unreachable!()
        };
        let recipe = &mut inputs[0].1;
        recipe.truncate(recipe.len() - extra.len());
        let project = Path::new("input/game");
        files
            .write(
                &project.join(SETTINGS),
                br#"{"mod.second":true,"mod.tuning":4}"#,
            )
            .unwrap();
        let mut pending = Pending::replacement(&files, project, "Game", &call, &id).unwrap();
        publish_pixels(&files, &mut pending, b"new");
        assert_eq!(
            open(&files, &id).unwrap().options.unwrap(),
            br#"{"mod.second":false,"mod.tuning":4}"#
        );
    }

    #[test]
    fn replacement_rejects_a_hidden_dependency_that_would_reset_a_saved_switch() {
        let (files, id, mut call) = replacement_switch_fixture("", SECOND_DISABLED);
        let BuildInput::Project(inputs) = &mut call.input else {
            unreachable!()
        };
        inputs[0].1.extend_from_slice(
            b"[[mods.bundled]]\nname='third'\nhidden=true\ndefault=true\nrequires=['second']\n",
        );
        let project = Path::new("input/game");
        let error = Pending::replacement(&files, project, "Game", &call, &id)
            .err()
            .expect("incompatible saved switches");
        assert!(error.to_string().contains("mod.third requires mod.second"));
        let old = open(&files, &id).unwrap();
        assert_eq!(old.program, b"old");
        assert_eq!(old.options.unwrap(), SECOND_DISABLED);
    }

    #[test]
    fn saved_mods_replace_overrides_without_the_picker() {
        for guest in ["gb", "gba", "nds", "n64"] {
            let (store, id) = saved_game(guest);
            let files = store.reopen();
            let initial = saved_mods(&files, &id).unwrap().unwrap();
            assert!(initial.catalog[0].on);
            assert_eq!(initial.switches.len(), 1);
            assert!(initial.options.is_none());
            for json in [r#"{"mod.speed":false}"#, "{}", r#"{"mod.speed":false}"#] {
                let files = store.reopen();
                let path = save_mods(&files, &id, json.as_bytes())
                    .unwrap()
                    .try_recv()
                    .unwrap()
                    .unwrap();
                let cold = store.reopen();
                assert_eq!(cold.read(&path).unwrap(), b"program");
                assert_eq!(entries(&cold).remove(0).id, id);
                let saved = saved_mods(&cold, &id).unwrap().unwrap();
                assert_eq!(saved.options.unwrap(), json.as_bytes());
                let game = open(&cold, &id).unwrap();
                assert_eq!(game.options.unwrap(), json.as_bytes());
                assert_eq!(game.title, "Game");
                assert_eq!(game.notices.unwrap(), b"license");
            }
        }
    }

    #[test]
    fn saved_mods_reject_unknown_or_invalid_switches_before_commit() {
        let (store, id) = saved_game_with_mods(
            "gb",
            "[[mods.bundled]]\nname='speed'",
            Some(br#"{"mod.speed.level":2,"mod.old":true}"#),
        );
        let files = store.reopen();
        let before = store.bytes.lock().unwrap().clone();
        for json in [
            r#"{"mod.speed.level":true}"#,
            r#"{"mod.old":false}"#,
            r#"{"mod.other":false}"#,
            r#"{"speed":true}"#,
            r#"{"mod.speed":"false"}"#,
            r#"{"mod.speed":0}"#,
            "[]",
            "null",
        ] {
            assert!(save_mods(&files, &id, json.as_bytes()).is_err(), "{json}");
            assert_eq!(*store.bytes.lock().unwrap(), before);
        }
    }

    #[test]
    fn saved_mods_replace_only_inventory_switches_including_hidden_ones() {
        let (store, id) = saved_game_with_mods(
            "nds",
            r#"[[mods.bundled]]
               name='speed'
               default=true
               [[mods.bundled]]
               name='helper'
               hidden=true"#,
            Some(br#"{"sound":42,"mod.speed.level":2,"mod.old":true,"mod.helper":true}"#),
        );
        for mut choices in [
            serde_json::json!({"mod.speed":false}),
            serde_json::json!({"mod.helper":true}),
            serde_json::json!({}),
        ] {
            save_mods(&store.reopen(), &id, &serde_json::to_vec(&choices).unwrap())
                .unwrap()
                .try_recv()
                .unwrap()
                .unwrap();
            choices["sound"] = 42.into();
            choices["mod.speed.level"] = 2.into();
            choices["mod.old"] = true.into();
            let saved = open(&store.reopen(), &id).unwrap().options.unwrap();
            assert_eq!(
                serde_json::from_slice::<serde_json::Value>(&saved).unwrap(),
                choices
            );
        }
    }

    #[test]
    fn saved_mods_receipt_failure_preserves_last_acknowledged_selection() {
        let (store, id) = saved_game("nds");
        let files = store.reopen();
        let off = br#"{"mod.speed":false}"#;
        save_mods(&files, &id, off)
            .unwrap()
            .try_recv()
            .unwrap()
            .unwrap();
        let save = Path::new("relift-data/demo/save");
        files.write(save, b"progress").unwrap();
        *store.fail_at.lock().unwrap() = Some("browser.json");
        let error = save_mods(&files, &id, b"{}")
            .unwrap()
            .try_recv()
            .unwrap()
            .unwrap_err();
        assert_eq!(error.to_string(), "QuotaExceededError");
        assert_eq!(files.read(save).unwrap(), b"progress");
        assert_eq!(open(&files, &id).unwrap().options.unwrap(), off);
        assert_eq!(open(&store.reopen(), &id).unwrap().options.unwrap(), off);
    }

    fn failed_replacement(fail_at: &'static str) {
        let store = Arc::new(Diskless::default());
        let files = DurableFiles::new(MemFiles::default(), store.clone(), ["library"]);
        let project = Path::new("input/game");
        let call = BuildCall {
            kind: crate::platform::BuildKind::Game,
            input: BuildInput::Project(vec![("rom".into(), b"rom".to_vec())]),
            guest: Some("nds".into()),
            originals: BTreeMap::new(),
            jobs: 1,
        };
        let save = |options: &[u8], program: &[u8], notices: Option<&[u8]>| {
            files.write(&project.join(SETTINGS), options).unwrap();
            Pending::capture(&files, project, "Game", &call)
                .publish(&files, Path::new("game.wasm"), program, notices)
                .unwrap()
                .try_recv()
                .unwrap()
        };
        save(b"old", b"old program", Some(b"old notice")).unwrap();
        let id = entries(&files).remove(0).id;
        *store.fail_at.lock().unwrap() = Some(fail_at);
        let err = save(b"new", b"new program", None).unwrap_err();
        assert_eq!(err.to_string(), "QuotaExceededError");
        drop(files);
        let cold = store.reopen();
        assert_eq!(entries(&cold).len(), 1);
        let old = open(&cold, &id).unwrap();
        assert_eq!(old.title, "Game");
        assert_eq!(old.program, b"old program");
        assert_eq!(old.options.unwrap(), b"old");
        assert_eq!(old.notices.unwrap(), b"old notice");
    }

    #[test]
    fn program_quota_failure_preserves_previous_build() {
        failed_replacement("game.wasm");
    }

    #[test]
    fn receipt_quota_failure_preserves_previous_build() {
        failed_replacement("browser.json");
    }

    const RECIPE: &[u8] = br#"[game]
        guest='nds'
        [[mods.bundled]]
        name='base'
        [[mods.bundled]]
        name='addon'
        default=true
        requires=['base']
        [[mods.bundled]]
        name='other'
        exclusive=['addon']
    "#;

    fn legacy(versioned: bool, recipe: Option<&[u8]>, saved: Option<&[u8]>) -> MemFiles {
        legacy_with_title(versioned, recipe, saved, Some("Legacy"))
    }

    fn legacy_with_title(
        versioned: bool,
        recipe: Option<&[u8]>,
        saved: Option<&[u8]>,
        title: Option<&str>,
    ) -> MemFiles {
        let files = MemFiles::default();
        let mut build = PathBuf::from("library/legacy/build");
        let mut record = serde_json::json!({
            "guest":"nds", "originals":{},
            "inputs":{"cart.nds":hash(b"rom")},
            "executable":"game.wasm", "program":hash(b"wasm"),
            "notices":hash(b"notice"), "options":saved.map(hash),
        });
        if let Some(title) = title {
            record["title"] = title.into();
        }
        if let Some(recipe) = recipe {
            record["inputs"]["relift.toml"] = hash(recipe).into();
        }
        if versioned {
            record["versioned"] = true.into();
        }
        let bytes = serde_json::to_vec(&record).unwrap();
        files.write(&build.join("browser.json"), &bytes).unwrap();
        if versioned {
            build.push(hash(&bytes));
        }
        files.write(&build.join("game.wasm"), b"wasm").unwrap();
        files.write(&build.join(NOTICES), b"notice").unwrap();
        if let Some(saved) = saved {
            files.write(&build.join("options.json"), saved).unwrap();
        }
        files
    }

    #[test]
    fn missing_legacy_title_recovers_from_the_matching_recipe_without_writes() {
        let recipe = b"[game]\nguest='nds'\ntitle='  Lake Circuit 1.2  '\n";
        let files = legacy_with_title(true, Some(recipe), Some(b"{}"), None);
        files
            .write(
                Path::new("library/legacy/relift.toml"),
                b"[game]\nguest='nds'\ntitle='Wrong title'\n",
            )
            .unwrap();
        files
            .write(Path::new("input/project-2/relift.toml"), recipe)
            .unwrap();
        let build = Path::new("library/legacy/build");
        let receipt = build.join("browser.json");
        let original = files.read(&receipt).unwrap();
        let payload = build.join(hash(&original));
        let save_root = format!("relift_save_v1_nds_{}", hash(b"rom"));
        let save = Path::new(&save_root).join("relift/save/cart.sav");
        files.write(&save, b"existing save").unwrap();
        let generations = files.list(build).unwrap();
        let rows = entries(&files);
        assert_eq!(rows.len(), 1, "missing title hid the saved build");
        assert_eq!(rows[0].id, "legacy");
        assert_eq!(rows[0].title, "Lake Circuit 1.2");
        let game = open(&files, &rows[0].id).unwrap();
        assert_eq!(game.title, rows[0].title);
        assert_eq!(game.program, b"wasm");
        assert_eq!(game.notices.unwrap(), b"notice");
        assert_eq!(game.options.unwrap(), b"{}");
        assert_eq!(files.read(&receipt).unwrap(), original);
        assert_eq!(files.read(&payload.join("game.wasm")).unwrap(), b"wasm");
        assert_eq!(files.list(build).unwrap(), generations);
        assert_eq!(files.read(&save).unwrap(), b"existing save");
    }

    #[test]
    fn blank_legacy_title_falls_back_to_the_executable_not_an_unmatched_recipe() {
        let recipe = b"[game]\nguest='nds'\ntitle='Missing here'\n";
        for blank in ["", " \t\n"] {
            let files = legacy_with_title(false, Some(recipe), None, Some(blank));
            files
                .write(
                    Path::new("input/project-1/relift.toml"),
                    b"[game]\nguest='nds'\ntitle='Unrelated'\n",
                )
                .unwrap();
            assert_eq!(entries(&files)[0].title, "game");
            assert_eq!(open(&files, "legacy").unwrap().title, "game");
        }
    }

    #[test]
    fn legacy_gb_restore_checks_the_matching_recipes_default_switches() {
        let recipe = std::str::from_utf8(RECIPE)
            .unwrap()
            .replace("'nds'", "'gb'");
        let files = legacy(false, Some(recipe.as_bytes()), None);
        let path = Path::new("library/legacy/build/browser.json");
        let mut receipt: Receipt = serde_json::from_slice(&files.read(path).unwrap()).unwrap();
        receipt.guest = Some("gb".into());
        files
            .write(path, &serde_json::to_vec(&receipt).unwrap())
            .unwrap();
        files
            .write(Path::new("library/legacy/relift.toml"), recipe.as_bytes())
            .unwrap();
        assert!(restore(&files, "legacy")
            .err()
            .expect("invalid defaults")
            .to_string()
            .contains("requires mod.base"));
    }

    #[test]
    fn legacy_checks_saved_switches_and_defaults_against_the_original_recipe() {
        for versioned in [false, true] {
            for (saved, reason) in [
                (
                    Some(r#"{"mod.base":false,"mod.addon":true}"#),
                    Some("requires mod.base"),
                ),
                (
                    Some(r#"{"mod.base":true,"mod.other":true}"#),
                    Some("conflicts with mod.addon"),
                ),
                (None, Some("requires mod.base")),
                (Some(r#"{"mod.base":true}"#), None),
            ] {
                let files = legacy(versioned, Some(RECIPE), saved.map(str::as_bytes));
                let path = Path::new("library/legacy/build/browser.json");
                let record = files.read(path).unwrap();
                files
                    .write(Path::new("library/legacy/relift.toml"), RECIPE)
                    .unwrap();
                let result = open(&files, "legacy");
                if let Some(reason) = reason {
                    assert!(result
                        .err()
                        .expect("invalid selection")
                        .to_string()
                        .contains(reason));
                } else {
                    let game = result.unwrap();
                    assert_eq!(game.options.as_deref(), saved.map(str::as_bytes));
                    assert_eq!(game.program, b"wasm");
                    assert_eq!(game.notices.unwrap(), b"notice");
                }
                assert_eq!(files.read(path).unwrap(), record);
            }
        }
    }

    #[test]
    fn legacy_overrides_need_matching_manifest_even_when_a_different_project_is_present() {
        let saved = br#"{"mod.base":true}"#;
        for versioned in [false, true] {
            let files = legacy(versioned, Some(RECIPE), Some(saved));
            let missing = || {
                assert!(open(&files, "legacy")
                    .err()
                    .expect("unverified selection")
                    .to_string()
                    .contains("relift.toml"))
            };
            missing();
            files
                .write(
                    Path::new("library/legacy/relift.toml"),
                    b"[game]\nguest='nds'",
                )
                .unwrap();
            files
                .write(Path::new("input/project-1/relift.toml"), b"not toml")
                .unwrap();
            missing();
            files
                .write(Path::new("input/project-2/relift.toml"), RECIPE)
                .unwrap();
            assert_eq!(open(&files, "legacy").unwrap().options.unwrap(), saved);
            let (build, _) = read(&files, "legacy").unwrap();
            files.write(&build.join("options.json"), b"{}").unwrap();
            assert!(open(&files, "legacy")
                .err()
                .unwrap()
                .to_string()
                .contains("receipt"));
            let no_digest = legacy(versioned, None, Some(saved));
            no_digest
                .write(Path::new("library/legacy/relift.toml"), RECIPE)
                .unwrap();
            assert!(open(&no_digest, "legacy").is_err());
        }
    }

    #[test]
    fn stock_and_raw_still_open_without_the_picker() {
        let stock: &[u8] = b"[game]\nguest='nds'";
        for versioned in [false, true] {
            for recipe in [None, Some(stock)] {
                for saved in [
                    None,
                    Some(b"{}".as_slice()),
                    Some(br#"{"volume":3}"#.as_slice()),
                ] {
                    let files = legacy(versioned, recipe, saved);
                    assert_eq!(open(&files, "legacy").unwrap().options.as_deref(), saved);
                    files
                        .write(Path::new("input/project-1/relift.toml"), RECIPE)
                        .unwrap();
                    assert_eq!(open(&files, "legacy").unwrap().options.as_deref(), saved);
                }
            }
        }
    }

    #[test]
    fn legacy_flat_build_still_opens() {
        let files = MemFiles::default();
        let build = Path::new("library/legacy/build");
        let record = serde_json::json!({
            "title": "Legacy", "guest": "nds", "inputs": {}, "originals": {},
            "executable": "game.wasm", "program": hash(b"wasm"),
            "notices": hash(b"notice"), "options": hash(b"{}"),
        });
        files
            .write(
                &build.join("browser.json"),
                &serde_json::to_vec(&record).unwrap(),
            )
            .unwrap();
        files.write(&build.join("game.wasm"), b"wasm").unwrap();
        files
            .write(&build.join("licenses/runtime-NOTICES"), b"notice")
            .unwrap();
        files.write(&build.join("options.json"), b"{}").unwrap();
        assert_eq!(entries(&files)[0].id, "legacy");
        let game = open(&files, "legacy").unwrap();
        assert_eq!(game.program, b"wasm");
        assert_eq!(game.notices.unwrap(), b"notice");
        assert_eq!(game.options.unwrap(), b"{}");
    }
}
