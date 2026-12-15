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
    let path = store(project)?.join(ORDER);
    if !path.try_exists()? {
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

impl Mods {
    pub fn open(
        cli: &Path,
        project: &Path,
        guest: &str,
        source: Option<&Path>,
    ) -> io::Result<Self> {
        let project = project.canonicalize()?;
        let rows = read(&project)?;
        let mut this = Self {
            rows,
            cli: cli.to_owned(),
            project,
            guest: guest.to_owned(),
            source: source.map(std::path::absolute).transpose()?,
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
            .filter(|r| r.enabled && r.code)
            .map(|r| self.project.join(STORE).join(&r.file))
            .collect()
    }

    fn save(&mut self, rows: Vec<Row>) -> io::Result<()> {
        let dest = store(&self.project)?.join(ORDER);
        relift_cache::write_if_changed(&dest, &serde_json::to_vec_pretty(&rows)?)?;
        self.rows = rows;
        self.validate();
        Ok(())
    }

    pub fn import(&mut self, path: &Path, replace: Option<usize>) -> io::Result<()> {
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
        let parsed = self.preview(std::slice::from_ref(&copy))?.remove(0);
        let mut rows = self.rows.clone();
        let index = replace.or_else(|| rows.iter().position(|r| r.name == name));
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
        stage.keep();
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
    }
}
