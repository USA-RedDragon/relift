//! Compare the last successful build, never a draft, with the current inputs.
mod raw;

use crate::mods::{self, Row};
use serde::{Deserialize, Serialize};
use std::{
    collections::BTreeMap,
    fs, io,
    path::{Path, PathBuf},
};

const FILE: &str = ".relift-built.json";
const QUICK_LIMIT: u64 = 32 << 20;

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
struct Stamp {
    path: PathBuf,
    size: u64,
    modified: Option<std::time::SystemTime>,
    hash: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    imported: Option<ImportedCode>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
enum ImportedCode {
    Review(String),
    V1(String),
}

// Only the periodic scan reuses work. Never carry a cached digest into a
// build. Bound both retention and the delay on coarse timestamp filesystems.
#[derive(Clone, Default)]
pub(crate) struct OriginalScan {
    // A routing hint, not a reviewed stamp. Match the actual receipt, since
    // another build may publish to the same project before the next tick.
    changed_dump: Option<Stamp>,
    files: BTreeMap<PathBuf, CachedDigest>,
}

#[derive(Clone)]
struct CachedDigest {
    version: FileVersion,
    hash: String,
    checked: web_time::Instant,
}

#[derive(PartialEq, Eq, Clone, Serialize)]
struct FileVersion {
    len: u64,
    modified: Option<std::time::SystemTime>,
    #[cfg(unix)]
    unix: (u64, u64, i64, i64),
}

impl FileVersion {
    fn read(path: &Path) -> io::Result<Self> {
        #[cfg(unix)]
        use std::os::unix::fs::MetadataExt;
        let meta = path.metadata()?;
        Ok(Self {
            len: meta.len(),
            modified: meta.modified().ok(),
            #[cfg(unix)]
            unix: (meta.dev(), meta.ino(), meta.ctime(), meta.ctime_nsec()),
        })
    }
}

impl OriginalScan {
    fn complete(&mut self, now: &mut Stamp) -> io::Result<()> {
        if now.size <= QUICK_LIMIT || now.hash.is_some() || !now.path.is_file() {
            return Ok(());
        }
        let version = FileVersion::read(&now.path)?;
        if let Some(cached) = self.files.get(&now.path) {
            if version == cached.version && cached.checked.elapsed().as_secs() < 60 {
                now.hash = Some(cached.hash.clone());
                return Ok(());
            }
        }
        now.complete_original()?;
        if let Some(hash) = &now.hash {
            if version == FileVersion::read(&now.path)? {
                self.files.insert(
                    now.path.clone(),
                    CachedDigest {
                        version,
                        hash: hash.clone(),
                        checked: web_time::Instant::now(),
                    },
                );
            }
        }
        Ok(())
    }
}

impl Stamp {
    fn same_original(&self, old: &Self) -> bool {
        // Only a regular file's digest covers the entire original. Directories
        // may hash just exefs.
        self.path == old.path
            && self.size == old.size
            && self.hash == old.hash
            && (self.modified == old.modified || (self.hash.is_some() && self.path.is_file()))
    }

    fn complete_original(&mut self) -> io::Result<()> {
        if self.hash.is_none() && self.size > QUICK_LIMIT && self.path.metadata()?.is_file() {
            self.hash = Some(mods::digest(&self.path.canonicalize()?, None)?);
        }
        Ok(())
    }

    fn original_matches(
        &self,
        project: &Path,
        guest: &str,
        slot: &str,
        scan: &mut OriginalScan,
    ) -> io::Result<bool> {
        if crate::original_inventory::scoped(guest, slot) {
            // Existing receipts without a scoped baseline need one rebuild.
            let review = matches!(self.imported, Some(ImportedCode::Review(_)));
            return match Self::original(project, guest, slot, &self.path, review) {
                Ok(now) => Ok(now.imported == self.imported),
                // Only a missing root means the original is offline. A missing
                // member of a present import is a broken build input.
                Err(e) if e.kind() == io::ErrorKind::NotFound && self.path.try_exists()? => {
                    Err(io::Error::new(io::ErrorKind::InvalidData, e))
                }
                Err(e) => Err(e),
            };
        }
        let mut now = Self::new(&self.path)?;
        // A large review draft or legacy receipt only records metadata. Keep
        // that strict comparison until a build establishes a byte baseline.
        if self.hash.is_some() && self.size == now.size {
            scan.complete(&mut now)?;
        }
        Ok(now.same_original(self))
    }

    fn original(
        project: &Path,
        guest: &str,
        slot: &str,
        path: &Path,
        review: bool,
    ) -> io::Result<Self> {
        let collect = || {
            use crate::original_inventory::{inventory, inventory_with};
            let files = if review {
                inventory_with(project, guest, slot, path, |file| {
                    Ok(crate::toolchain::hex(&serde_json::to_vec(
                        &FileVersion::read(file)?,
                    )?))
                })?
            } else {
                inventory(project, guest, slot, path)?
            };
            let Some(files) = files else {
                return Self::new(path);
            };
            let id = crate::toolchain::hex(&serde_json::to_vec(&files)?);
            Ok(Self {
                path: std::path::absolute(path)?,
                size: 0,
                modified: None,
                hash: None,
                imported: Some(if review {
                    ImportedCode::Review(id)
                } else {
                    ImportedCode::V1(id)
                }),
            })
        };
        collect()
            .map_err(|e| io::Error::new(e.kind(), format!("Original unavailable: {slot}: {e}")))
    }

    fn new(path: &Path) -> io::Result<Self> {
        let meta = path.metadata()?;
        let hash = if meta.is_dir() {
            ["exefs", "base/exefs"]
                .into_iter()
                .map(|d| path.join(d))
                .find(|p| p.is_dir())
                .map(|d| mods::digest(&d, None))
                .transpose()?
        } else if meta.len() <= QUICK_LIMIT {
            Some(mods::digest(&path.canonicalize()?, None)?)
        } else {
            None
        };
        Ok(Self {
            path: std::path::absolute(path)?,
            size: meta.len(),
            modified: meta.modified().ok(),
            hash,
            imported: None,
        })
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
pub(crate) struct ResourceChoices {
    pub budget_bytes: u64,
    pub cpu_limit: u32,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub(crate) struct BuildSettings {
    pub targets: Vec<String>,
    pub development: bool,
    pub appimage: Option<bool>,
    pub resources: ResourceChoices,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Inputs {
    pub(crate) guest: String,
    #[serde(skip)]
    pub(crate) reviewed_files: bool,
    game: Option<Stamp>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    game_content: Option<String>,
    #[serde(default, skip_serializing_if = "BTreeMap::is_empty")]
    originals: BTreeMap<String, Stamp>,
    pub(crate) runtime: Option<String>,
    pub(crate) rows: Vec<Row>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub(crate) settings: Option<BuildSettings>,
}

impl Inputs {
    pub(crate) fn bound_rom(&self) -> Option<(&Path, &str)> {
        let stamp = self.originals.get("game.rom")?;
        Some((&stamp.path, stamp.hash.as_deref()?))
    }

    /// Libraries use the same queued file checks, but never load a game receipt.
    pub(crate) fn library() -> Self {
        Self {
            guest: "library".into(),
            reviewed_files: false,
            game: None,
            game_content: None,
            originals: BTreeMap::new(),
            runtime: None,
            rows: vec![],
            settings: None,
        }
    }

    pub(crate) fn new(
        project: &Path,
        guest: &str,
        source: Option<&Path>,
        runtime: Option<String>,
        rows: Vec<Row>,
    ) -> io::Result<Self> {
        let (game, game_content) = match source {
            Some(p) => (Some(raw::stamp(guest, p)?), None),
            None => load(project)?
                .map(|r| (r.inputs.game, r.inputs.game_content))
                .unwrap_or_default(),
        };
        Ok(Self {
            guest: guest.to_string(),
            reviewed_files: false,
            game,
            game_content,
            originals: BTreeMap::new(),
            runtime,
            rows,
            settings: None,
        })
    }

    #[cfg(test)]
    pub(crate) fn set_originals(
        &mut self,
        project: &Path,
        originals: &BTreeMap<String, PathBuf>,
    ) -> io::Result<()> {
        self.set_reviewed_originals(project, originals, &BTreeMap::new())
    }

    pub(crate) fn set_reviewed_originals(
        &mut self,
        project: &Path,
        originals: &BTreeMap<String, PathBuf>,
        digests: &BTreeMap<PathBuf, String>,
    ) -> io::Result<()> {
        self.reviewed_files = !digests.is_empty();
        self.originals = originals
            .iter()
            .map(|(slot, path)| {
                let stamp = if let Some(hash) = digests.get(path) {
                    let meta = path.metadata()?;
                    if !meta.is_file() {
                        return Err(io::Error::other(format!("Original changed: {slot}")));
                    }
                    Stamp {
                        path: std::path::absolute(path)?,
                        size: meta.len(),
                        modified: meta.modified().ok(),
                        hash: Some(hash.clone()),
                        imported: None,
                    }
                } else {
                    Stamp::original(project, &self.guest, slot, path, true)?
                };
                Ok((slot.clone(), stamp))
            })
            .collect::<io::Result<_>>()?;
        Ok(())
    }

    pub(crate) fn verify_selection(
        &self,
        project: &Path,
        originals: &BTreeMap<String, PathBuf>,
    ) -> io::Result<()> {
        for (slot, stamp) in &self.originals {
            let mut resolved = originals.get(slot).map(std::path::absolute).transpose()?;
            // Legacy cartridge imports are reviewed but never passed as
            // --original. Re-read the import location at the point of use.
            if slot == "game.rom" && resolved.is_none() && self.reviewed_files {
                let files = crate::platform::Disk::ambient();
                resolved = crate::project_inputs(&files, project)
                    .map_err(|e| io::Error::other(e.to_string()))?
                    .into_iter()
                    .find(|input| input.key == *slot && input.sha256.is_none())
                    .and_then(|input| input.resolve(&files, None).ok())
                    .map(std::path::absolute)
                    .transpose()?;
            }
            if resolved.as_ref() != Some(&stamp.path) {
                return Err(io::Error::other(format!(
                    "Original selection changed: {slot}"
                )));
            }
        }
        Ok(())
    }

    /// Non-host targets have no receipt capture to check the review against.
    pub(crate) fn verify_reviewed_files(&self, project: &Path) -> io::Result<()> {
        if let Some(change) = self
            .original_changes(project, &mut OriginalScan::default())
            .next()
        {
            return Err(change);
        }
        Ok(())
    }

    fn original_changes<'a>(
        &'a self,
        project: &'a Path,
        scan: &'a mut OriginalScan,
    ) -> impl Iterator<Item = io::Error> + 'a {
        self.originals.iter().filter_map(move |(slot, old)| {
            match old.original_matches(project, &self.guest, slot, scan) {
                Ok(true) => None,
                Ok(false) => Some(io::Error::other(format!("Original changed: {slot}"))),
                Err(e) => Some(io::Error::new(
                    e.kind(),
                    format!("Original unavailable: {slot}"),
                )),
            }
        })
    }

    pub(crate) fn for_runtime_update(
        &mut self,
        project: &Path,
        version: &str,
    ) -> io::Result<BTreeMap<String, PathBuf>> {
        let files = crate::platform::Disk::ambient();
        let requirements =
            crate::project_inputs(&files, project).map_err(|e| io::Error::other(e.to_string()))?;
        let originals = requirements
            .into_iter()
            .filter_map(|requirement| {
                requirement.sha256.as_ref()?;
                let path = self.originals.get(&requirement.key)?.path.clone();
                Some((requirement.key, path))
            })
            .collect();
        self.runtime = Some(version.to_owned());
        self.reviewed_files = !self.originals.is_empty();
        Ok(originals)
    }

    pub(crate) fn has_dump(&self) -> bool {
        self.guest == "switch"
            && self.game.as_ref().is_some_and(|game| {
                // Also recognize legacy receipts from before tree inventories.
                raw::is_inventory(game) || game.path.is_dir()
            })
    }

    pub(crate) fn scanned_dump(&self, scan: &OriginalScan) -> Option<&Path> {
        let game = self.game.as_ref()?;
        (scan.changed_dump.as_ref() == Some(game)).then_some(&game.path)
    }

    // Only a raw import may replace the project in the rebuild wizard.
    pub(crate) fn update(&self) -> Option<&Path> {
        self.game
            .as_ref()
            .filter(|_| self.game_changed(raw::Check::Quick))
            .map(|g| g.path.as_path())
    }

    fn game_changed(&self, check: raw::Check) -> bool {
        self.game.as_ref().is_some_and(|game| {
            raw::compare(&self.guest, game, self.game_content.as_deref(), check).is_err()
        })
    }
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub(crate) struct Receipt {
    pub inputs: Inputs,
    tool: Stamp,
    manifest: String,
    bundled: Vec<(String, String)>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    bundled_order: Option<String>,
}

#[derive(Deserialize)]
struct Bundle {
    name: String,
    hash: String,
}
#[derive(Deserialize)]
struct Inventory {
    bundled: Vec<Bundle>,
}

pub(crate) fn inventory(cli: &Path, project: &Path) -> io::Result<Vec<(String, String)>> {
    let manifest = fs::read_to_string(project.join("relift.toml"))?;
    if !manifest.contains("bundled") {
        return Ok(Vec::new());
    }
    let output = relift_proc::command(cli)
        .current_dir(project)
        .args(["mods", "list", "--json"])
        .output()?;
    if !output.status.success() {
        return Err(io::Error::other(
            String::from_utf8_lossy(&output.stderr).trim().to_string(),
        ));
    }
    let inventory: Inventory = serde_json::from_slice(&output.stdout)?;
    Ok(inventory
        .bundled
        .into_iter()
        .map(|m| (m.name, m.hash))
        .collect())
}

fn bundled_order(project: &Path) -> io::Result<Option<String>> {
    let path = project.join(".relift-mods/bundled-order.json");
    match path.symlink_metadata() {
        Ok(meta) if meta.is_file() => mods::digest(&path, None).map(Some),
        Ok(_) => Err(io::Error::other("Invalid bundled mod order file")),
        Err(e) if e.kind() == io::ErrorKind::NotFound => Ok(None),
        Err(e) => Err(e),
    }
}

pub(crate) fn project(path: &Path) -> Option<&Path> {
    let host = path.parent()?;
    host.ends_with("build/host")
        .then(|| host.parent()?.parent())
        .flatten()
}

pub(crate) fn load(project: &Path) -> io::Result<Option<Receipt>> {
    let path = project.join(FILE);
    if !path.try_exists()? {
        return Ok(None);
    }
    if !path.symlink_metadata()?.is_file() {
        return Err(io::Error::other("Invalid build receipt"));
    }
    Ok(Some(serde_json::from_slice(&fs::read(path)?)?))
}

impl Receipt {
    /// Keep the reviewed stamps and add any slots resolved by the worker.
    pub fn capture_with_originals(
        cli: &Path,
        project: &Path,
        inputs: Inputs,
        originals: &BTreeMap<String, PathBuf>,
    ) -> io::Result<Self> {
        inputs.verify_selection(project, originals)?;
        let mut receipt = Self::capture(cli, project, inputs)?;
        for (slot, path) in originals {
            if let std::collections::btree_map::Entry::Vacant(entry) =
                receipt.inputs.originals.entry(slot.clone())
            {
                entry
                    .insert(Stamp::original(
                        project,
                        &receipt.inputs.guest,
                        slot,
                        path,
                        false,
                    )?)
                    .complete_original()?;
            }
        }
        Ok(receipt)
    }

    pub fn capture(cli: &Path, project: &Path, mut inputs: Inputs) -> io::Result<Self> {
        inputs.verify_reviewed_files(project)?;
        inputs.reviewed_files = false;
        // This runs on the worker before the host build, never at publication.
        for (slot, stamp) in &mut inputs.originals {
            if matches!(stamp.imported, Some(ImportedCode::Review(_))) {
                *stamp = Stamp::original(project, &inputs.guest, slot, &stamp.path, false)?;
            } else {
                stamp.complete_original()?;
            }
        }
        if let Some(game) = &inputs.game {
            if let Some((version, content)) = raw::compare(
                &inputs.guest,
                game,
                inputs.game_content.as_deref(),
                raw::Check::Capture,
            )? {
                inputs.game = Some(version);
                inputs.game_content = Some(content);
            }
        }
        Ok(Self {
            inputs,
            tool: Stamp::new(cli)?,
            manifest: mods::digest(&project.join("relift.toml"), None)?,
            bundled: inventory(cli, project)?,
            bundled_order: bundled_order(project)?,
        })
    }

    pub fn publish(&self, project: &Path) -> io::Result<()> {
        let dest = project.join(FILE);
        if dest.is_symlink() {
            return Err(io::Error::other("Invalid build receipt"));
        }
        relift_cache::write_if_changed(&dest, &serde_json::to_vec_pretty(self)?)?;
        Ok(())
    }

    pub fn reasons(
        &self,
        cli: &Path,
        project: &Path,
        runtime: Option<&str>,
    ) -> io::Result<Vec<String>> {
        self.check_reasons(
            cli,
            project,
            runtime,
            &mut OriginalScan::default(),
            raw::Check::Quick,
        )
    }

    pub(crate) fn has_large_original(&self) -> bool {
        self.inputs.originals.iter().any(|(slot, stamp)| {
            crate::original_inventory::scoped(&self.inputs.guest, slot)
                || (stamp.size > QUICK_LIMIT && stamp.hash.is_some())
        })
    }

    pub(crate) fn scan_reasons(
        &self,
        cli: &Path,
        project: &Path,
        runtime: Option<&str>,
        scan: &mut OriginalScan,
    ) -> io::Result<Vec<String>> {
        self.check_reasons(cli, project, runtime, scan, raw::Check::Scan)
    }

    fn check_reasons(
        &self,
        cli: &Path,
        project: &Path,
        runtime: Option<&str>,
        scan: &mut OriginalScan,
        check: raw::Check,
    ) -> io::Result<Vec<String>> {
        scan.files.retain(|path, _| {
            self.inputs
                .originals
                .values()
                .any(|stamp| stamp.path == *path)
        });
        let mut out = Vec::new();
        let updated = self.inputs.game_changed(check);
        scan.changed_dump = if updated && self.inputs.has_dump() {
            self.inputs.game.clone()
        } else {
            None
        };
        if updated || mods::digest(&project.join("relift.toml"), None)? != self.manifest {
            out.push("Game updated".into());
        }
        let mut missing = 0;
        for change in self.inputs.original_changes(project, scan) {
            if change.kind() == io::ErrorKind::NotFound {
                missing += 1;
            }
            out.push(change.to_string());
        }
        if Stamp::new(cli)? != self.tool {
            out.push("relift updated".into());
        }
        if runtime != self.inputs.runtime.as_deref() {
            out.push(format!(
                "Runtime updated to {}",
                runtime.unwrap_or("built-in")
            ));
        }
        if self.bundled != inventory(cli, project)? {
            out.push("Bundled mods changed".into());
        }
        if self.bundled_order != bundled_order(project)? {
            // Undoing the first move writes the previously implicit inventory order.
            let restored = self.bundled_order.is_none()
                && !self.bundled.is_empty()
                && crate::options::load_order(project)
                    .iter()
                    .eq(self.bundled.iter().map(|(name, _)| name));
            if !restored {
                out.push("Bundled mod order changed".into());
            }
        }
        let rows = mods::read(project)?;
        if mods::signature(&rows, true) != mods::signature(&self.inputs.rows, true) {
            out.push("Code patches changed".into());
        }
        for r in rows.iter().filter(|r| r.enabled && r.code) {
            if r.source.try_exists()? && mods::digest(&r.source, None)? != r.digest {
                out.push(format!("Updated: {}", r.name));
            }
        }
        // Offline originals are needed to rebuild, not evidence of an update.
        // Keep their diagnostics when another change does warrant review.
        if out.len() == missing {
            out.clear();
        }
        Ok(out)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::fixture_file;

    #[cfg(unix)]
    #[test]
    fn saved_bundled_order_changes_the_last_successful_build_freshness() -> io::Result<()> {
        use std::os::unix::fs::PermissionsExt;

        let dir = tempfile::tempdir()?;
        let root = dir.path();
        let cli = root.join("compiler");
        fixture_file(
            &cli,
            b"#!/bin/sh\nprintf '%s\\n' '{\"bundled\":[{\"name\":\"one\",\"hash\":\"a\"},{\"name\":\"two\",\"hash\":\"b\"}]}'\n",
        )?;
        fs::set_permissions(&cli, fs::Permissions::from_mode(0o700))?;
        fixture_file(
            root.join("relift.toml"),
            b"[game]\nguest='switch'\n[[mods.bundled]]\nname='one'\n[[mods.bundled]]\nname='two'\n",
        )?;
        let mods = root.join(".relift-mods");
        fs::create_dir(&mods)?;
        let order = mods.join("bundled-order.json");
        let review = Inputs::new(root, "switch", None, None, vec![])?;
        Receipt::capture(&cli, root, review.clone())?.publish(root)?;
        let before = load(root)?.unwrap();
        assert!(before.reasons(&cli, root, None)?.is_empty());

        fixture_file(&order, br#"["two","one"]"#)?;
        assert_eq!(
            before.reasons(&cli, root, None)?,
            ["Bundled mod order changed"]
        );
        let rebuilt = Receipt::capture(&cli, root, review.clone())?;

        // Undoing the first move saves the opening order rather than removing the file.
        fixture_file(&order, &serde_json::to_vec_pretty(&["one", "two"])?)?;
        let reopened = load(root)?.unwrap().reasons(&cli, root, None)?;
        assert!(reopened.is_empty(), "{reopened:?}");

        rebuilt.publish(root)?;
        let built = load(root)?.unwrap();
        assert_eq!(
            built.scan_reasons(&cli, root, None, &mut OriginalScan::default())?,
            ["Bundled mod order changed"]
        );
        Receipt::capture(&cli, root, review)?.publish(root)?;
        let built = load(root)?.unwrap();
        assert!(built.reasons(&cli, root, None)?.is_empty());

        fs::remove_file(order)?;
        assert_eq!(
            built.reasons(&cli, root, None)?,
            ["Bundled mod order changed"]
        );
        assert!(before.reasons(&cli, root, None)?.is_empty());
        Ok(())
    }

    #[test]
    fn dump_hint_is_bound_to_the_receipt_and_never_authorizes_a_build() -> io::Result<()> {
        let dir = tempfile::tempdir()?;
        let root = dir.path();
        let cli = root.join("compiler");
        let source = root.join("dump");
        let data = source.join("romfs/game");
        fs::create_dir_all(source.join("romfs"))?;
        fs::create_dir(source.join("exefs"))?;
        fixture_file(&cli, b"v1")?;
        fixture_file(&data, b"old")?;
        fixture_file(root.join("relift.toml"), b"[game]\nguest='switch'\n")?;
        let review = || Inputs::new(root, "switch", Some(&source), None, vec![]);
        let built = Receipt::capture(&cli, root, review()?)?;
        let mut scan = OriginalScan::default();
        fixture_file(&data, b"new")?;
        assert_eq!(
            built.scan_reasons(&cli, root, None, &mut scan)?,
            ["Game updated"]
        );
        assert_eq!(built.inputs.scanned_dump(&scan), Some(source.as_path()));
        let replacement = review()?;
        assert_eq!(replacement.scanned_dump(&scan), None);
        fixture_file(&data, b"old")?;
        assert!(Receipt::capture(&cli, root, replacement).is_err());

        // A manifest edit has the same diagnostic but is not a raw import.
        fixture_file(
            root.join("relift.toml"),
            b"[game]\nguest='switch'\n# changed\n",
        )?;
        assert_eq!(
            built.scan_reasons(&cli, root, None, &mut scan)?,
            ["Game updated"]
        );
        assert_eq!(built.inputs.scanned_dump(&scan), None);
        fixture_file(&data, b"late")?;
        assert!(Receipt::capture(&cli, root, built.inputs).is_err());
        Ok(())
    }

    #[test]
    fn imported_wasm_and_switch_code_is_tracked_without_output_noise() -> io::Result<()> {
        for (guest, file) in [("wasm", "module.wasm"), ("switch", "modules/game-main.nso")] {
            let dir = tempfile::tempdir()?;
            let root = dir.path();
            let cli = root.join("compiler");
            fixture_file(&cli, b"v1")?;
            fixture_file(
                root.join("relift.toml"),
                format!("[game]\nguest='{guest}'\nimport_dir='.'\n"),
            )?;
            fs::create_dir(root.join("modules"))?;
            let table = root.join("modules.toml");
            let contents = format!("[[module]]\npath='{file}'\n");
            fixture_file(&table, &contents)?;
            let module = root.join(file);
            fixture_file(&module, b"code")?;
            let paths = BTreeMap::from([("game.import_dir".into(), root.to_owned())]);
            for picked in [false, true] {
                let mut draft = Inputs::new(root, guest, None, None, vec![])?;
                if picked {
                    draft.set_originals(root, &paths)?;
                }
                let capture = || Receipt::capture_with_originals(&cli, root, draft.clone(), &paths);
                capture()?.publish(root)?;
                let built = load(root)?.unwrap();
                fs::create_dir_all(root.join("build/host"))?;
                fixture_file(root.join("build/host/output"), b"built")?;
                assert!(built.reasons(&cli, root, None)?.is_empty());
                assert!(built.has_large_original(), "no synchronous UI rescan");
                let changed = ["Original changed: game.import_dir"];
                fixture_file(&module, b"edit")?;
                assert_eq!(built.reasons(&cli, root, None)?, changed);
                assert!(Receipt::capture(&cli, root, built.inputs.clone()).is_err());
                assert!(built.inputs.update().is_none());
                fixture_file(&module, b"code")?;
                assert!(built.reasons(&cli, root, None)?.is_empty());
                if guest == "switch" {
                    fixture_file(&table, format!("{contents}# changed"))?;
                    assert_eq!(built.reasons(&cli, root, None)?, changed);
                    if picked {
                        assert!(capture().is_err());
                    }
                    fixture_file(&table, &contents)?;
                }
            }
        }
        Ok(())
    }

    #[test]
    fn missing_imported_module_is_not_an_offline_import() -> io::Result<()> {
        let dir = tempfile::tempdir()?;
        let root = dir.path();
        let cli = root.join("compiler");
        let imp = root.join("wasm");
        fs::create_dir(&imp)?;
        let module = imp.join("module.wasm");
        fixture_file(&cli, b"v1")?;
        fixture_file(
            root.join("relift.toml"),
            b"[game]\nguest='wasm'\nimport_dir='wasm'\n",
        )?;
        fixture_file(&module, b"code")?;
        let paths = BTreeMap::from([("game.import_dir".into(), imp.clone())]);
        let draft = Inputs::new(root, "wasm", None, None, vec![])?;
        let mut built = Receipt::capture_with_originals(&cli, root, draft, &paths)?;
        fs::remove_file(&module)?;
        assert_eq!(
            built.reasons(&cli, root, None)?,
            ["Original unavailable: game.import_dir"]
        );
        fs::remove_dir(&imp)?;
        assert!(built.reasons(&cli, root, None)?.is_empty());
        fs::create_dir(&imp)?;
        fixture_file(&module, b"code")?;
        // A legacy directory stamp has no evidence of which bytes were built.
        built
            .inputs
            .originals
            .insert("game.import_dir".into(), Stamp::new(&imp)?);
        built.publish(root)?;
        let legacy = load(root)?.unwrap();
        assert!(legacy.has_large_original());
        assert_eq!(
            legacy.reasons(&cli, root, None)?,
            ["Original changed: game.import_dir"]
        );
        Ok(())
    }

    #[test]
    fn original_file_identity_ignores_only_timestamp_changes() -> io::Result<()> {
        let dir = tempfile::tempdir()?;
        let root = dir.path();
        let cli = root.join("compiler");
        let rom = root.join("game.nds");
        fixture_file(&cli, b"v1")?;
        fixture_file(root.join("relift.toml"), b"[game]\nguest='nds'\n")?;
        fixture_file(&rom, b"data")?;
        let mut inputs = Inputs::new(root, "nds", None, None, vec![])?;
        inputs.set_originals(root, &BTreeMap::from([("game.rom".into(), rom.clone())]))?;
        let mut built = Receipt::capture(&cli, root, inputs)?;
        // Vary the recorded time so the test needs no platform-specific file access.
        let stamp = built.inputs.originals.get_mut("game.rom").unwrap();
        stamp.modified = Some(rom.metadata()?.modified()? - std::time::Duration::from_secs(60));
        assert_eq!(built.reasons(&cli, root, None)?, Vec::<String>::new());
        Receipt::capture(&cli, root, built.inputs.clone())?;

        fixture_file(&rom, b"edit")?;
        built.inputs.originals.get_mut("game.rom").unwrap().modified =
            Some(rom.metadata()?.modified()?);
        assert_eq!(
            built.reasons(&cli, root, None)?,
            ["Original changed: game.rom"]
        );
        assert!(Receipt::capture(&cli, root, built.inputs).is_err());
        Ok(())
    }

    #[test]
    fn large_original_identity_survives_retiming_but_not_a_restored_time_edit() -> io::Result<()> {
        use std::io::{Seek, SeekFrom, Write};

        let dir = tempfile::tempdir()?;
        let root = dir.path();
        let cli = root.join("compiler");
        let disc = root.join("disc.bin");
        fixture_file(&cli, b"v1")?;
        fixture_file(root.join("relift.toml"), b"[game]\nguest='ps1'\n")?;
        let mut file = fs::File::create_new(&disc)?;
        file.set_len((32 << 20) + 1)?;
        let modified = file.metadata()?.modified()?;
        let paths = BTreeMap::from([("disc".into(), disc.clone())]);
        let mut inputs = Inputs::new(root, "ps1", None, None, vec![])?;
        inputs.set_originals(root, &paths)?;
        // Review runs synchronously. The build worker establishes byte identity.
        assert!(inputs.originals["disc"].hash.is_none());
        Receipt::capture_with_originals(&cli, root, inputs, &paths)?.publish(root)?;
        let built = load(root)?.unwrap();
        file.set_modified(modified + std::time::Duration::from_secs(60))?;
        assert_ne!(file.metadata()?.modified()?, modified);
        assert_eq!(built.reasons(&cli, root, None)?, Vec::<String>::new());
        Receipt::capture(&cli, root, built.inputs.clone())?;

        #[cfg(unix)]
        file.set_modified(modified)?;
        let mut scan = OriginalScan::default();
        assert!(built.scan_reasons(&cli, root, None, &mut scan)?.is_empty());
        let checked = scan.files[&disc].checked;
        assert!(built.scan_reasons(&cli, root, None, &mut scan)?.is_empty());
        assert_eq!(scan.files[&disc].checked, checked);
        file.seek(SeekFrom::End(-1))?;
        file.write_all(b"x")?;
        file.set_modified(modified)?;
        assert_eq!(file.metadata()?.modified()?, modified);
        assert_eq!(
            built.scan_reasons(&cli, root, None, &mut scan)?,
            ["Original changed: disc"]
        );
        assert_eq!(built.reasons(&cli, root, None)?, ["Original changed: disc"]);
        assert!(Receipt::capture(&cli, root, built.inputs).is_err());
        Ok(())
    }

    #[test]
    fn worker_upgrades_large_originals_but_legacy_receipts_stay_metadata_only() -> io::Result<()> {
        let dir = tempfile::tempdir()?;
        let root = dir.path();
        let cli = root.join("compiler");
        let disc = root.join("disc.bin");
        fixture_file(&cli, b"v1")?;
        fixture_file(root.join("relift.toml"), b"[game]\nguest='ps1'\n")?;
        let file = fs::File::create_new(&disc)?;
        file.set_len((32 << 20) + 1)?;
        let paths = BTreeMap::from([("disc".into(), disc.clone())]);
        let inputs = Inputs::new(root, "ps1", None, None, vec![])?;
        let mut built = Receipt::capture_with_originals(&cli, root, inputs, &paths)?;
        assert!(built.inputs.originals["disc"].hash.is_some());
        assert!(Stamp::new(&disc)?.hash.is_none());
        built.inputs.originals.get_mut("disc").unwrap().hash = None;
        built.publish(root)?;
        let old = load(root)?.unwrap();
        assert!(old.reasons(&cli, root, None)?.is_empty());
        let upgraded = Receipt::capture(&cli, root, old.inputs.clone())?;
        assert!(upgraded.inputs.originals["disc"].hash.is_some());
        let modified = file.metadata()?.modified()?;
        file.set_modified(modified + std::time::Duration::from_secs(60))?;
        assert_eq!(old.reasons(&cli, root, None)?, ["Original changed: disc"]);
        assert!(Receipt::capture(&cli, root, old.inputs).is_err());
        Ok(())
    }

    #[test]
    fn originals_are_tracked_by_slot_without_replacing_the_project() -> io::Result<()> {
        let dir = tempfile::tempdir()?;
        let root = dir.path();
        let cli = root.join("compiler");
        fixture_file(&cli, b"v1")?;
        fixture_file(root.join("relift.toml"), b"[game]\nguest='ps1'\n")?;
        let disc = root.join("disc.bin");
        let bios = root.join("bios.bin");
        fixture_file(&disc, b"data")?;
        fixture_file(&bios, b"firmware")?;
        let mut originals = BTreeMap::from([("disc".to_string(), disc.clone())]);
        let mut inputs = Inputs::new(root, "ps1", None, None, vec![])?;
        inputs.set_originals(root, &originals)?;
        // The worker also supplies slots resolved from the project itself.
        originals.insert("bios".into(), bios.clone());
        for resolved in [
            BTreeMap::new(),
            BTreeMap::from([("disc".into(), bios.clone())]),
        ] {
            let err =
                Receipt::capture_with_originals(&cli, root, inputs.clone(), &resolved).unwrap_err();
            assert!(err.to_string().contains("disc"));
        }
        let capture = || Receipt::capture_with_originals(&cli, root, inputs.clone(), &originals);
        capture()?.publish(root)?;
        let built = load(root)?.unwrap();
        assert!(built.reasons(&cli, root, None)?.is_empty());
        // Unplugging the originals after a build does not update the project.
        let moved = root.join("offline.bin");
        fs::rename(&bios, &moved)?;
        let offline = load(root)?.unwrap();
        assert_eq!(offline.reasons(&cli, root, None)?, Vec::<String>::new());
        assert!(Receipt::capture(&cli, root, offline.inputs).is_err());
        fixture_file(root.join("relift.toml"), b"[game]\nguest='ps1'\n# edit\n")?;
        assert!(built
            .reasons(&cli, root, None)?
            .contains(&"Game updated".into()));
        fixture_file(root.join("relift.toml"), b"[game]\nguest='ps1'\n")?;
        fs::rename(&moved, &bios)?;
        fixture_file(&disc, b"edit")?;
        assert_eq!(built.reasons(&cli, root, None)?, ["Original changed: disc"]);
        assert!(built.inputs.update().is_none());
        assert!(capture().unwrap_err().to_string().contains("disc"));
        fs::rename(&bios, root.join("moved.bin"))?;
        assert_eq!(
            built.reasons(&cli, root, None)?,
            ["Original unavailable: bios", "Original changed: disc"]
        );
        assert!(Receipt::capture(&cli, root, built.inputs).is_err());
        let mut draft = Inputs::new(root, "ps1", None, None, vec![])?;
        assert!(draft
            .set_originals(root, &originals)
            .unwrap_err()
            .to_string()
            .contains("bios"));
        assert!(draft.originals.is_empty());
        Ok(())
    }

    #[test]
    fn records_only_the_last_good_inputs_and_explains_each_change() {
        let dir = tempfile::tempdir().unwrap();
        let root = dir.path();
        let cli = root.join("compiler");
        fixture_file(&cli, b"v1").unwrap();
        let game = root.join("game.gb");
        fixture_file(&game, b"cart").unwrap();
        fixture_file(root.join("relift.toml"), b"[game]\nguest='gb'\n").unwrap();
        let input = Inputs::new(root, "gb", Some(&game), None, vec![]).unwrap();
        let built = Receipt::capture(&cli, root, input).unwrap();
        assert!(load(root).unwrap().is_none());
        built.publish(root).unwrap();
        // Legacy receipts have only the raw game stamp, without a slot map.
        let old: serde_json::Value =
            serde_json::from_slice(&fs::read(root.join(FILE)).unwrap()).unwrap();
        assert!(old["inputs"].get("originals").is_none());
        assert!(load(root).unwrap().unwrap().inputs.originals.is_empty());
        let reasons = || {
            load(root)
                .unwrap()
                .unwrap()
                .reasons(&cli, root, None)
                .unwrap()
        };
        assert!(reasons().is_empty());
        fixture_file(&game, b"new cart").unwrap();
        assert_eq!(reasons(), ["Game updated"]);
        fixture_file(&cli, b"v2.0").unwrap();
        assert!(reasons().contains(&"relift updated".to_string()));
        assert!(built
            .reasons(&cli, root, Some("v2"))
            .unwrap()
            .contains(&"Runtime updated to v2".to_string()));
    }

    #[test]
    #[ignore = "requires RELIFT_BINARY with mods preview"]
    fn newer_mod_source_requires_review_and_never_changes_the_running_copy() {
        let cli = PathBuf::from(std::env::var_os("RELIFT_BINARY").unwrap());
        let dir = tempfile::tempdir().unwrap();
        let root = dir.path();
        fixture_file(root.join("relift.toml"), b"[game]\nguest='gb'\n").unwrap();
        let game = root.join("game.gb");
        fixture_file(&game, vec![0; 32768]).unwrap();
        let patch = root.join("fix.ips");
        fixture_file(&patch, b"PATCH\0\x02\0\0\x01AEOF").unwrap();
        let open = || crate::mods::Mods::open(&cli, root, "gb", Some(&game)).unwrap();
        let mut mods = open();
        mods.import(&patch, None).unwrap();
        let good = mods.build_paths()[0].clone();
        let inputs = Inputs::new(root, "gb", Some(&game), None, mods.rows.clone()).unwrap();
        let built = Receipt::capture(&cli, root, inputs).unwrap();
        built.publish(root).unwrap();
        assert!(built.reasons(&cli, root, None).unwrap().is_empty());
        fixture_file(&patch, b"PATCH\0\x02\0\0\x01BEOF").unwrap();
        assert_eq!(
            built.reasons(&cli, root, None).unwrap(),
            ["Updated: fix.ips"]
        );
        let mut refreshed = open();
        refreshed.refresh().unwrap();
        assert_ne!(refreshed.build_paths()[0], good);
        assert_eq!(std::fs::read(&good).unwrap(), b"PATCH\0\x02\0\0\x01AEOF");
        assert_eq!(load(root).unwrap().unwrap().inputs.rows, mods.rows);
    }
}
