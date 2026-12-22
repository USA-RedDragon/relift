//! Per-project user selections. The CLI alone interprets the mod bytes.
use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};
use std::{
    fs,
    io::{self, Read},
    path::{Path, PathBuf},
};

const STORE: &str = ".relift-mods";
const ORDER: &str = "order.json";

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub(crate) struct Row {
    pub name: String,
    pub enabled: bool,
    pub code: bool,
    pub data: bool,
    pub revision: u32,
    pub source: PathBuf,
    pub digest: String,
    pub file: PathBuf,
}

#[derive(Deserialize)]
struct Preview {
    code: bool,
    data: bool,
}

pub(crate) struct Mods {
    pub rows: Vec<Row>,
    cli: PathBuf,
    pub project: PathBuf,
    pub guest: String,
    source: Option<PathBuf>,
    pub(crate) library: bool,
    pub(crate) inventory_only: bool,
    pub(crate) fixed: usize,
    pub conflict: Option<String>,
}

fn regular(path: &Path) -> io::Result<fs::Metadata> {
    let meta = path.symlink_metadata()?;
    if !(meta.is_dir() || meta.is_file()) {
        return Err(io::Error::other(
            "Choose a regular file or folder, not a link.",
        ));
    }
    Ok(meta)
}

fn visit(path: &Path, dest: Option<&Path>, hash: &mut Sha256, depth: u32) -> io::Result<()> {
    if depth > 64 {
        return Err(io::Error::other("Mod folders are nested too deeply."));
    }
    let meta = regular(path)?;
    if meta.is_file() {
        hash.update(b"file");
        hash.update(meta.len().to_le_bytes());
        let mut input = fs::File::open(path)?;
        let mut out = dest.map(relift_cache::StreamWriter::new).transpose()?;
        let mut buf = vec![0; 128 * 1024];
        loop {
            let n = input.read(&mut buf)?;
            if n == 0 {
                break;
            }
            hash.update(&buf[..n]);
            if let Some(out) = &mut out {
                std::io::Write::write_all(out, &buf[..n])?;
            }
        }
        if let Some(out) = out {
            out.finish()?;
        }
    } else {
        if let Some(d) = dest {
            fs::create_dir(d)?;
        }
        let mut names = path
            .read_dir()?
            .map(|e| e.map(|x| x.file_name()))
            .collect::<io::Result<Vec<_>>>()?;
        names.sort();
        hash.update(b"dir");
        hash.update((names.len() as u64).to_le_bytes());
        for name in names {
            hash.update(name.as_encoded_bytes());
            hash.update([0]);
            visit(
                &path.join(&name),
                dest.map(|d| d.join(name)).as_deref(),
                hash,
                depth + 1,
            )?;
        }
    }
    Ok(())
}

pub(crate) fn digest(path: &Path, dest: Option<&Path>) -> io::Result<String> {
    let mut hash = Sha256::new();
    visit(path, dest, &mut hash, 0)?;
    Ok(hash.finalize().iter().map(|b| format!("{b:02x}")).collect())
}

fn store(project: &Path) -> io::Result<PathBuf> {
    let dir = project.join(STORE);
    if dir.try_exists()? && !regular(&dir)?.is_dir() {
        return Err(io::Error::other("Invalid mod store"));
    }
    Ok(dir)
}

pub(crate) fn read(project: &Path) -> io::Result<Vec<Row>> {
    read_rows(project, ORDER)
}

const APPLIED: &str = "applied.json";

/// DS hooks are part of the project. Only their runtime options are editable;
/// neither `mods preview` nor `build --mods` accepts external DS patches.
pub(crate) fn bundled_only(guest: &str) -> bool {
    guest == "nds"
}

pub(crate) fn applied(project: &Path) -> io::Result<Vec<Row>> {
    applied_with_receipt(project).map(|(rows, _)| rows)
}

pub(crate) fn applied_with_receipt(project: &Path) -> io::Result<(Vec<Row>, bool)> {
    match crate::rebuild::load(project)? {
        Some(receipt) if bundled_only(&receipt.inputs.guest) => Ok((vec![], true)),
        Some(receipt) => Ok((receipt.inputs.rows, true)),
        None => Ok((read_rows(project, APPLIED)?, false)),
    }
}

fn read_rows(project: &Path, name: &str) -> io::Result<Vec<Row>> {
    let path = store(project)?.join(name);
    if !path.try_exists()? {
        return Ok(vec![]);
    }
    // Legacy selections have no guest tag. A DS project only uses the
    // bundled catalog and options.json, never a previous game's patches.
    if fs::read_to_string(project.join("relift.toml"))
        .ok()
        .and_then(|text| text.parse::<toml::Table>().ok())
        .is_some_and(|doc| {
            doc.get("game")
                .and_then(|g| g.get("guest"))
                .and_then(toml::Value::as_str)
                .is_some_and(bundled_only)
        })
    {
        return Ok(vec![]);
    }
    regular(&path)?;
    let rows: Vec<Row> = serde_json::from_slice(&fs::read(path)?)?;
    for row in &rows {
        if !row.source.is_absolute()
            || row.file.components().count() < 2
            || !row
                .file
                .components()
                .all(|p| matches!(p, std::path::Component::Normal(_)))
            || row.file.to_string_lossy().contains(',')
        {
            return Err(io::Error::other("Invalid mod path"));
        }
    }
    Ok(rows)
}

/// Extract only regular entries in a new, private directory; never use the
/// names or permissions in a ZIP to overwrite files already on disk.
fn unpack(path: &Path, root: &Path, handheld: bool) -> io::Result<PathBuf> {
    let mut zip = zip::ZipArchive::new(fs::File::open(path)?)?;
    if zip.len() > 20_000 {
        return Err(io::Error::other("Too many files in ZIP"));
    }
    fs::create_dir(root)?;
    let mut left = 2u64 << 30;
    let mut files = vec![];
    for i in 0..zip.len() {
        let mut entry = zip.by_index(i)?;
        let entry_name = entry.name()?;
        let name = Path::new(entry_name.as_ref());
        if entry_name.contains([':', '\\', ','])
            || !name
                .components()
                .all(|c| matches!(c, std::path::Component::Normal(_)))
            || name.components().count() > 64
            || entry.is_symlink()
        {
            return Err(io::Error::other("Unsafe path in mod ZIP"));
        }
        let dest = root.join(name);
        if entry.is_dir() {
            fs::create_dir_all(&dest)?;
            continue;
        }
        if !entry.is_file() || dest.try_exists()? || entry.size() > left {
            return Err(io::Error::other(
                "Duplicate, unsupported or oversized mod ZIP entry",
            ));
        }
        fs::create_dir_all(dest.parent().unwrap())?;
        let mut writer = relift_cache::StreamWriter::new(&dest)?;
        let mut buf = [0; 65536];
        let mut copied = 0;
        loop {
            let n = entry.read(&mut buf)?;
            if n == 0 {
                break;
            }
            copied += n as u64;
            if copied > entry.size() {
                return Err(io::Error::other("Invalid ZIP size"));
            }
            std::io::Write::write_all(&mut writer, &buf[..n])?;
        }
        if copied != entry.size() {
            return Err(io::ErrorKind::UnexpectedEof.into());
        }
        writer.finish()?;
        left -= copied;
        files.push(dest);
    }
    if handheld {
        files.retain(|p| {
            p.extension()
                .and_then(|e| e.to_str())
                .is_some_and(|e| matches!(e, "ips" | "bps" | "ups"))
        });
        if files.len() != 1 {
            return Err(io::Error::other(
                "Choose a ZIP with one IPS, UPS or BPS patch.",
            ));
        }
        return Ok(files.remove(0));
    }
    let mut dir = root.to_owned();
    while !["exefs", "exefs_patches", "romfs", "cheats", "contents"]
        .iter()
        .any(|n| dir.join(n).is_dir())
    {
        let children = dir.read_dir()?.collect::<io::Result<Vec<_>>>()?;
        let [child] = children.as_slice() else { break };
        if !child.path().is_dir() {
            break;
        }
        dir = child.path();
    }
    Ok(dir)
}

fn switch_pack(path: PathBuf) -> io::Result<PathBuf> {
    let mut roots = [path.clone(), path.join("atmosphere"), path.join("mods")]
        .into_iter()
        .filter(|p| p.join("contents").is_dir());
    let Some(root) = roots.next() else {
        return Ok(path);
    };
    if roots.next().is_some() {
        return Err(io::Error::other("Choose one mod layout at a time."));
    }
    for title in root.join("contents").read_dir()? {
        let title = title?.path();
        if !title.is_dir() {
            continue;
        }
        for pack in title.read_dir()? {
            let pack = pack?;
            if matches!(
                pack.file_name().to_str(),
                Some("romfs" | "cheats" | "exefs" | "exefs_patches")
            ) {
                continue;
            }
            let exefs = pack.path().join("exefs");
            if !exefs.is_dir() {
                continue;
            }
            for file in exefs.read_dir()? {
                let file = file?;
                let from = file.path();
                if !from.is_file() {
                    continue;
                }
                let dest = if matches!(
                    from.extension().and_then(|e| e.to_str()),
                    Some("ips" | "pchtxt")
                ) {
                    title.join("exefs_patches").join(pack.file_name())
                } else {
                    title.join("exefs")
                };
                fs::create_dir_all(&dest)?;
                let to = dest.join(file.file_name());
                if to.try_exists()? {
                    return Err(io::Error::other(
                        "Duplicate ExeFS replacement in mod folder.",
                    ));
                }
                fs::rename(from, to)?;
            }
        }
    }
    Ok(root)
}

pub(crate) fn signature(rows: &[Row], code: bool) -> Vec<(&str, &str)> {
    rows.iter()
        .filter(|r| r.enabled && if code { r.code } else { r.data })
        .map(|r| (r.name.as_str(), r.digest.as_str()))
        .collect()
}

pub(crate) fn launch_args(project: &Path) -> Vec<std::ffi::OsString> {
    let Ok(rows) = applied(project) else {
        return vec![];
    };
    let Ok(dir) = store(project) else {
        return vec![];
    };
    let mut args = vec![];
    for row in rows.iter().filter(|row| row.enabled && row.data) {
        let mut path = dir.clone();
        if row.file.components().count() >= 2
            && row.file.components().all(|part| {
                path.push(part);
                matches!(part, std::path::Component::Normal(_))
                    && regular(&path).is_ok_and(|m| m.is_dir())
            })
        {
            args.push("--relift-mods".into());
            args.push(path.into_os_string());
        }
    }
    args
}

impl Mods {
    pub fn refresh(&mut self) -> io::Result<()> {
        for (i, row) in self.rows.clone().into_iter().enumerate() {
            if row.enabled && row.source.try_exists()? && digest(&row.source, None)? != row.digest {
                self.import(&row.source, Some(i))?;
            }
        }
        Ok(())
    }

    pub fn ds_bundled(project: PathBuf) -> Self {
        Self {
            rows: vec![],
            cli: PathBuf::new(),
            project,
            guest: "nds".into(),
            inventory_only: true,
            source: None,
            library: false,
            fixed: 0,
            conflict: None,
        }
    }

    pub(crate) fn library(project: &crate::addons::Project, cli: Option<&Path>) -> Self {
        let row = |path: &PathBuf| Row {
            name: path
                .file_name()
                .unwrap_or_default()
                .to_string_lossy()
                .into_owned(),
            enabled: true,
            code: true,
            data: false,
            revision: 1,
            source: path.clone(),
            digest: digest(path, None).unwrap_or_default(),
            file: path.clone(),
        };
        let mut rows: Vec<_> = project.locked_mod.iter().map(row).collect();
        let fixed = rows.len();
        if project.mod_rows.is_empty() {
            rows.extend(project.mods.iter().map(row));
        } else {
            rows.extend(project.mod_rows.iter().cloned());
        }
        Self {
            rows,
            cli: cli.map_or_else(PathBuf::new, Path::to_owned),
            project: project.path.clone(),
            guest: project.guest.clone(),
            source: None,
            library: true,
            inventory_only: false,
            fixed,
            conflict: None,
        }
    }

    pub fn open(
        cli: &Path,
        project: &Path,
        guest: &str,
        source: Option<&Path>,
    ) -> io::Result<Self> {
        let project = project.canonicalize()?;
        let rows = if bundled_only(guest) {
            vec![]
        } else {
            read(&project)?
        };
        let mut this = Self {
            rows,
            cli: cli.to_owned(),
            project,
            guest: guest.to_owned(),
            source: source.map(std::path::absolute).transpose()?,
            inventory_only: false,
            library: false,
            fixed: 0,
            conflict: None,
        };
        this.validate();
        Ok(this)
    }

    fn preview(&self, paths: &[PathBuf]) -> io::Result<Vec<Preview>> {
        if paths.is_empty() {
            return Ok(vec![]);
        }
        let mut cmd = relift_proc::command(&self.cli);
        cmd.current_dir(&self.project)
            .args(["mods", "preview", "--guest", &self.guest]);
        if let Some(path) = &self.source {
            cmd.arg("--source").arg(path);
        }
        for p in paths {
            let name = p.strip_prefix(&self.project).unwrap_or(p);
            if name.to_string_lossy().contains(',') {
                return Err(io::Error::other("Mod paths cannot contain commas."));
            }
            cmd.arg("--mods").arg(name);
        }
        let output = cmd.output()?;
        if !output.status.success() {
            return Err(io::Error::other(
                String::from_utf8_lossy(&output.stderr).trim().to_owned(),
            ));
        }
        let rows: Vec<Preview> = serde_json::from_slice(&output.stdout)?;
        if rows.len() != paths.len() {
            return Err(io::Error::other("Incomplete mod validation"));
        }
        Ok(rows)
    }

    fn validate(&mut self) {
        let paths = self
            .rows
            .iter()
            .filter(|r| r.enabled)
            .map(|r| self.project.join(STORE).join(&r.file))
            .collect::<Vec<_>>();
        self.conflict = self.preview(&paths).err().map(|e| e.to_string());
    }

    pub fn build_paths(&self) -> Vec<PathBuf> {
        self.rows
            .iter()
            .skip(self.fixed)
            .filter(|r| r.enabled && r.code)
            .map(|r| self.project.join(STORE).join(&r.file))
            .collect()
    }

    pub fn apply(&self) -> io::Result<()> {
        if self.inventory_only || bundled_only(&self.guest) {
            // Bundled choices are saved independently by options::Values.
            return Ok(());
        }
        if let Some(mut built) = crate::rebuild::load(&self.project)? {
            if signature(&built.inputs.rows, true) != signature(&self.rows, true) {
                return Err(io::Error::other("Code patches changed. Review rebuild."));
            }
            built.inputs.rows.clone_from(&self.rows);
            return built.publish(&self.project);
        }
        if !signature(&self.rows, true).is_empty() {
            return Err(io::Error::other("Code patches changed. Review rebuild."));
        }
        let dest = store(&self.project)?.join(APPLIED);
        if !self.rows.is_empty() || dest.try_exists()? {
            relift_cache::write_if_changed(&dest, &serde_json::to_vec_pretty(&self.rows)?)?;
        }
        Ok(())
    }

    pub fn save(&mut self, rows: Vec<Row>) -> io::Result<()> {
        if !self.library {
            let dest = store(&self.project)?.join(ORDER);
            relift_cache::write_if_changed(&dest, &serde_json::to_vec_pretty(&rows)?)?;
        }
        self.rows = rows;
        if !self.library {
            self.validate();
        }
        Ok(())
    }

    pub fn import(&mut self, path: &Path, replace: Option<usize>) -> io::Result<()> {
        if self.inventory_only || bundled_only(&self.guest) {
            return Err(io::Error::new(
                io::ErrorKind::Unsupported,
                "Nintendo DS supports only mods bundled with the project.",
            ));
        }
        regular(path)?;
        let path = path.canonicalize()?;
        let name = path
            .file_name()
            .and_then(|n| n.to_str())
            .ok_or_else(|| io::Error::other("Invalid mod name"))?
            .to_owned();
        let dir = store(&self.project)?;
        if dir.starts_with(&path) || path.starts_with(&dir) {
            return Err(io::Error::other("Choose a mod outside the project store."));
        }
        fs::create_dir_all(&dir)?;
        let stage = tempfile::tempdir_in(&dir)?;
        let copy = stage.path().join(&name);
        let digest = digest(&path, Some(&copy))?;
        let copy = if !self.library && copy.is_file() && name.to_ascii_lowercase().ends_with(".zip")
        {
            let root = stage.path().join("unpacked").join(&name);
            fs::create_dir(stage.path().join("unpacked"))?;
            let unpacked = unpack(&copy, &root, self.guest != "switch")?;
            fs::remove_file(copy)?;
            unpacked
        } else {
            copy
        };
        let copy = if self.guest == "switch" && copy.is_dir() {
            switch_pack(copy)?
        } else {
            copy
        };
        let parsed = self.preview(std::slice::from_ref(&copy))?.remove(0);
        let mut rows = self.rows.clone();
        let index = replace.or_else(|| {
            rows.iter()
                .enumerate()
                .skip(self.fixed)
                .find_map(|(index, row)| (row.name == name).then_some(index))
        });
        let old = index.and_then(|i| rows.get(i));
        let file = copy.strip_prefix(&dir).unwrap().to_owned();
        let row = Row {
            name,
            code: parsed.code,
            data: parsed.data,
            enabled: old.is_none_or(|r| r.enabled),
            source: path,
            digest,
            revision: old.map_or(1, |r| r.revision.saturating_add(1)),
            file,
        };
        if let Some(i) = index {
            rows[i] = row;
        } else {
            rows.push(row);
        }
        self.save(rows)?;
        let _ = stage.keep();
        Ok(())
    }

    pub fn remove(&mut self, index: usize) -> io::Result<()> {
        let mut rows = self.rows.clone();
        rows.remove(index);
        self.save(rows)
    }
    pub fn toggle(&mut self, index: usize) -> io::Result<()> {
        let mut rows = self.rows.clone();
        rows[index].enabled = !rows[index].enabled;
        self.save(rows)
    }
    pub fn move_to(&mut self, index: usize, to: usize) -> io::Result<()> {
        let mut rows = self.rows.clone();
        let row = rows.remove(index);
        rows.insert(to, row);
        self.save(rows)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::fixture_file;

    #[test]
    fn nds_rejects_external_mods_before_staging_or_preview() -> io::Result<()> {
        let dir = tempfile::tempdir()?;
        let root = dir.path();
        let mut mods = Mods::open(Path::new("missing-cli"), root, "nds", None)?;
        for name in ["patch.ips", "patch.ups", "patch.bps", "pack.zip", "hook.c"] {
            let path = root.join(name);
            fixture_file(&path, b"not a supported DS mod")?;
            let error = mods.import(&path, None).unwrap_err();
            assert_eq!(error.kind(), io::ErrorKind::Unsupported, "{error}");
            assert!(!root.join(STORE).exists());
        }
        Ok(())
    }

    fn stale_row(root: &Path) -> io::Result<Row> {
        let file = PathBuf::from("stage/old");
        fs::create_dir_all(root.join(STORE).join(&file))?;
        Ok(Row {
            name: "old".into(),
            enabled: true,
            code: true,
            data: true,
            revision: 1,
            source: root.join("old"),
            digest: "old".into(),
            file,
        })
    }

    #[test]
    fn nds_uses_bundled_settings_not_stale_patch_selections() -> io::Result<()> {
        let dir = tempfile::tempdir()?;
        let root = dir.path();
        let manifest = br#"[game]
guest = 'nds'
[nds.slot1]
sources = ['cart.c', 'helper.c']
[[mods.bundled]]
name = 'base'
source = 'base.c'
sources = ['extra.c']
[[mods.bundled]]
name = 'overlay'
source = 'overlay.c'
after = ['base']
[settings.display]
mod = 'base'
type = 'bool'
default = false
"#;
        fixture_file(root.join("relift.toml"), manifest)?;
        let store = root.join(STORE);
        let stale = serde_json::to_vec(&[stale_row(root)?])?;
        for name in [ORDER, APPLIED] {
            fixture_file(store.join(name), &stale)?;
        }
        let mut mods = Mods::open(Path::new("missing-cli"), root, "nds", None)?;
        mods.refresh()?;
        assert!(mods.conflict.is_none(), "{:?}", mods.conflict);
        assert!(mods.rows.is_empty() && mods.build_paths().is_empty());
        assert!(read(root)?.is_empty() && applied(root)?.is_empty());
        let catalog = crate::options::parse(
            br#"{"guest":"nds","bundled":[
                {"name":"base","key":"mod.base"},
                {"name":"overlay","key":"mod.overlay","after":["base"]}
            ]}"#,
        )?;
        let options = store.join("options.json");
        fixture_file(&options, br#"{"display":true,"mod.base":true}"#)?;
        crate::options::Values::open(root)?.toggle(&catalog[1])?;
        mods.apply()?;
        assert_eq!(
            crate::options::launch_args(&root.join("build/host/game")),
            [
                std::ffi::OsString::from("--relift-settings"),
                options.clone().into_os_string()
            ]
        );
        assert_eq!(
            serde_json::from_slice::<serde_json::Value>(&fs::read(options)?)?,
            serde_json::json!({"display":true,"mod.base":true,"mod.overlay":true})
        );
        assert_eq!(fs::read(root.join("relift.toml"))?, manifest);
        for name in [ORDER, APPLIED] {
            assert_eq!(fs::read(store.join(name))?, stale);
        }
        Ok(())
    }

    #[test]
    fn nds_receipt_never_forwards_external_data() -> io::Result<()> {
        let dir = tempfile::tempdir()?;
        let root = dir.path();
        let cli = root.join("compiler");
        fixture_file(&cli, b"cli")?;
        fixture_file(root.join("relift.toml"), b"[game]\nguest='nds'\n")?;
        let row = stale_row(root)?;
        let inputs = crate::rebuild::Inputs::new(root, "nds", None, None, vec![row])?;
        crate::rebuild::Receipt::capture(&cli, root, inputs)?.publish(root)?;
        assert!(launch_args(root).is_empty());
        Ok(())
    }

    #[test]
    fn launch_uses_only_applied_data_in_order() -> io::Result<()> {
        let dir = tempfile::tempdir()?;
        let root = dir.path();
        let exe = root.join("build/host/game");
        let cli = root.join("compiler");
        fixture_file(&cli, b"cli")?;
        fixture_file(root.join("relift.toml"), b"[game]\nguest='switch'\n")?;
        let mut rows = vec![];
        for (name, enabled, code, data) in [
            ("both", true, true, true),
            ("off", false, false, true),
            ("patch", true, true, false),
            ("files", true, false, true),
        ] {
            let file = Path::new("stage").join(name);
            fs::create_dir_all(root.join(STORE).join(&file).join("romfs"))?;
            rows.push(Row {
                name: name.into(),
                enabled,
                code,
                data,
                revision: 1,
                source: root.join(name),
                digest: name.into(),
                file,
            });
        }
        let inputs = crate::rebuild::Inputs::new(root, "switch", None, None, rows.clone())?;
        crate::rebuild::Receipt::capture(&cli, root, inputs)?.publish(root)?;
        rows.reverse();
        fixture_file(root.join(STORE).join(ORDER), serde_json::to_vec(&rows)?)?;
        let args = crate::options::launch_args(&exe);
        assert_eq!(
            args,
            [
                std::ffi::OsString::from("--relift-mods"),
                root.join(STORE).join("stage/both").into_os_string(),
                "--relift-mods".into(),
                root.join(STORE).join("stage/files").into_os_string()
            ]
        );
        assert_ne!(
            signature(&rows, false),
            signature(&crate::rebuild::load(root)?.unwrap().inputs.rows, false)
        );
        Ok(())
    }

    #[test]
    #[ignore = "requires RELIFT_BINARY, RELIFT_SWITCH_PROJECT, RELIFT_TITLE_ID and RELIFT_BUILD_ID"]
    fn switch_packs_use_the_project_title_and_patch_build_id() -> io::Result<()> {
        let cli = PathBuf::from(std::env::var_os("RELIFT_BINARY").unwrap());
        let project = PathBuf::from(std::env::var_os("RELIFT_SWITCH_PROJECT").unwrap());
        let title = std::env::var("RELIFT_TITLE_ID").unwrap();
        let build = std::env::var("RELIFT_BUILD_ID").unwrap();
        let root = tempfile::tempdir()?;
        let copy = root.path().join("project");
        fs::create_dir(&copy)?;
        fixture_file(
            copy.join("relift.toml"),
            fs::read(project.join("relift.toml"))?,
        )?;
        let open = || Mods::open(&cli, &copy, "switch", None);
        let mut mods = open()?;
        let patch = format!("@nsobid-{build}\n@enabled\n00000100 00000000\n@stop\n");
        let file = root.path().join("test.pchtxt");
        fixture_file(&file, patch.as_bytes())?;
        mods.import(&file, None)?;
        assert!(mods.rows[0].code && !mods.rows[0].data);
        mods.toggle(0)?;
        let fixture_file = |path: PathBuf, bytes: &[u8]| -> io::Result<()> {
            fs::create_dir_all(path.parent().unwrap())?;
            crate::fixture_file(path, bytes)?;
            Ok(())
        };
        let atmosphere = root.path().join("First");
        let dir = atmosphere.join("atmosphere/contents").join(&title);
        fixture_file(dir.join("romfs/exefs/readme"), b"keep")?;
        fixture_file(
            dir.join(format!("exefs_patches/Test/{build}.ips")),
            b"PATCH\0\x01\x08\0\x01AEOF",
        )?;
        fixture_file(dir.join("romfs/map/test"), b"first")?;
        mods.import(&atmosphere, None)?;
        assert!(mods.rows[1].code && mods.rows[1].data);
        let ryujinx = root.path().join("Second");
        let dir = ryujinx.join("mods/contents").join(&title).join("Tweaks");
        fixture_file(dir.join("exefs/test.pchtxt"), patch.as_bytes())?;
        fixture_file(dir.join("romfs/map/test"), b"second")?;
        mods.import(&ryujinx, None)?;
        assert!(mods.rows[2].code && mods.rows[2].data);
        assert!(mods.conflict.is_none(), "{:?}", mods.conflict);
        let files = root.path().join("Textures");
        fixture_file(files.join("romfs/test"), b"files")?;
        mods.import(&files, None)?;
        assert!(!mods.rows[3].code && mods.rows[3].data);
        assert_eq!(open()?.build_paths().len(), 2);
        mods.toggle(1)?;
        assert_eq!(open()?.build_paths().len(), 1);
        Ok(())
    }

    #[test]
    #[ignore = "requires RELIFT_BINARY with mods preview"]
    fn edits_are_per_project_and_preserve_originals() {
        let cli = PathBuf::from(std::env::var_os("RELIFT_BINARY").unwrap());
        let root = tempfile::tempdir().unwrap();
        let rom = root.path().join("test.gb");
        fixture_file(&rom, vec![0; 32768]).unwrap();
        let project = root.path().join("project");
        std::fs::create_dir(&project).unwrap();
        let open = || Mods::open(&cli, &project, "gb", Some(&rom)).unwrap();
        let mut mods = open();
        let ips = root.path().join("first.ips");
        fixture_file(&ips, b"PATCH\0\x02\0\0\x01AEOF").unwrap();
        mods.import(&ips, None).unwrap();
        let other = root.path().join("second.ips");
        fixture_file(&other, b"PATCH\0\x02\0\0\x01BEOF").unwrap();
        mods.import(&other, None).unwrap();
        mods.move_to(1, 0).unwrap();
        assert_eq!(open().rows[0].name, "second.ips");
        mods.toggle(0).unwrap();
        assert_eq!(open().build_paths().len(), 1);
        assert!(open().build_paths()[0].starts_with(&project));
        fixture_file(&other, b"bad").unwrap();
        assert!(mods.import(&other, Some(1)).is_err());
        assert_eq!(open().build_paths()[0].file_name().unwrap(), "first.ips");
        mods.remove(1).unwrap();
        assert!(open().build_paths().is_empty());
        assert!(ips.is_file());
        let archive = root.path().join("mod.zip");
        for (path, valid) in [("../unsafe.ips", false), ("folder/test.ips", true)] {
            let mut writer = zip::ZipWriter::new(std::io::Cursor::new(Vec::new()));
            writer
                .start_file(path, zip::write::SimpleFileOptions::default())
                .unwrap();
            std::io::Write::write_all(&mut writer, &fs::read(&ips).unwrap()).unwrap();
            fixture_file(&archive, writer.finish().unwrap().into_inner()).unwrap();
            assert_eq!(mods.import(&archive, None).is_ok(), valid);
            assert!(!project.join(".relift-mods/unsafe.ips").exists());
        }
        assert_eq!(open().build_paths()[0].file_name().unwrap(), "test.ips");
    }
}
