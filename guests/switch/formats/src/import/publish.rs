//! Publish a verified import under exclusive access to the destination.
//! Only a previous receipt and matching file identity and bytes authorize a
//! replacement. No output directory scan or file signature grants ownership.

use std::collections::BTreeMap;
use std::fs::{self, Metadata};
use std::io::{ErrorKind, Read, Write};
use std::path::{Path, PathBuf};

use super::{Report, sorted_entries, valid_output_component};
use crate::error::{Error, Result, malformed};
use crate::romfs_image::{BLOB_NAME, IMAGE_NAME, MAP_NAME};
use crate::{Sha256Writer, hex, sha256};

const RECEIPT: &str = ".relift-import-v1";
type Inventory = BTreeMap<String, String>;

fn metadata(path: &Path) -> Result<Option<Metadata>> {
    match path.symlink_metadata() {
        Ok(m) => Ok(Some(m)),
        Err(e) if e.kind() == ErrorKind::NotFound => Ok(None),
        Err(e) => Err(e.into()),
    }
}

#[cfg(unix)]
fn identity(m: &Metadata) -> String {
    use std::os::unix::fs::MetadataExt;
    format!("{}:{}", m.dev(), m.ino())
}

#[cfg(not(unix))]
fn identity(m: &Metadata) -> String {
    format!("{:?}", m.created().ok())
}

fn fingerprint(path: &Path, m: &Metadata) -> Result<String> {
    let mut hash = Sha256Writer::default();
    let mut file = fs::File::open(path)?;
    let mut buf = vec![0; 128 * 1024];
    loop {
        let n = file.read(&mut buf)?;
        if n == 0 {
            break;
        }
        hash.write_all(&buf[..n])?;
    }
    Ok(format!("{}:{}", hex(&hash.finish()), identity(m)))
}

fn conflict<T>(path: &Path) -> Result<T> {
    malformed(format!(
        "{}: unowned or changed import output; move it aside or import into a fresh directory",
        path.display()
    ))
}

fn receipt(out: &Path, files: &Inventory) -> Result<String> {
    let mut text = format!("relift-import-v1 {}\n", identity(&out.symlink_metadata()?));
    for (rel, stamp) in files {
        text.push_str(&format!("{stamp}\t{rel}\n"));
    }
    Ok(format!("{}\n{text}", hex(&sha256(text.as_bytes()))))
}

fn load(out: &Path) -> Result<Inventory> {
    let path = out.join(RECEIPT);
    let mut files = Inventory::new();
    let Some(m) = metadata(&path)? else {
        return Ok(files);
    };
    if !m.is_file() {
        return conflict(&path);
    }
    let text = fs::read_to_string(&path)?;
    for line in text.lines().skip(2) {
        let Some((stamp, rel)) = line.split_once('\t') else {
            return conflict(&path);
        };
        if !safe(rel) {
            return conflict(&path);
        }
        files.insert(rel.into(), stamp.into());
    }
    if receipt(out, &files)? != text {
        return conflict(&path);
    }
    Ok(files)
}

fn safe(rel: &str) -> bool {
    rel.split('/').all(valid_output_component)
}

fn fresh(out: &Path, prefix: &str) -> Result<PathBuf> {
    for i in 0_u64.. {
        let dir = out.join(format!("{prefix}{i}"));
        match fs::create_dir(&dir) {
            Ok(()) => return Ok(dir),
            Err(e) if e.kind() == ErrorKind::AlreadyExists => continue,
            Err(e) => return Err(e.into()),
        }
    }
    unreachable!()
}

/// An entry in the staging tree is a proposed output, not proof of
/// ownership of a corresponding destination. Check every parent first.
#[derive(Default)]
struct Plan {
    next: Inventory,
    install: Vec<String>,
    create: Vec<String>,
    retire: Vec<String>,
    prune: Vec<String>,
}

impl Plan {
    fn check(&mut self, stage: &Path, out: &Path, prefix: &str, old: &Inventory) -> Result<()> {
        for (name, path) in sorted_entries(&stage.join(prefix))? {
            let rel = format!("{prefix}{name}");
            if !safe(&rel) {
                return conflict(&path);
            }
            let dest = out.join(&rel);
            let existing = metadata(&dest)?;
            let m = path.symlink_metadata()?;
            if m.is_dir() {
                match existing {
                    Some(m) if m.is_dir() => {
                        let stamp = format!("dir:{}", identity(&m));
                        if old.get(&rel) == Some(&stamp) {
                            self.next.insert(rel.clone(), stamp);
                        }
                    }
                    Some(_) => return conflict(&dest),
                    None => self.create.push(rel.clone()),
                }
                self.check(stage, out, &format!("{rel}/"), old)?;
                continue;
            }
            if !m.is_file() {
                return conflict(&path);
            }
            let proposed = fingerprint(&path, &m)?;
            if let Some(m) = existing {
                if !m.is_file() {
                    return conflict(&dest);
                }
                let actual = fingerprint(&dest, &m)?;
                if old.get(&rel) != Some(&actual) {
                    return conflict(&dest);
                }
                if actual.split_once(':').map(|x| x.0) == proposed.split_once(':').map(|x| x.0) {
                    self.next.insert(rel, actual);
                    continue;
                }
            }
            self.install.push(rel.clone());
            self.next.insert(rel, proposed);
        }
        Ok(())
    }

    fn stale(&mut self, out: &Path, old: &Inventory) -> Result<()> {
        for (rel, stamp) in old {
            if self.next.contains_key(rel) || !real_parents(out, rel)? {
                continue;
            }
            let path = out.join(rel);
            let Some(m) = metadata(&path)? else { continue };
            if m.is_dir() && *stamp == format!("dir:{}", identity(&m)) {
                self.prune.push(rel.clone());
            } else if m.is_file() && fingerprint(&path, &m)? == *stamp {
                self.retire.push(rel.clone());
            }
        }
        for rel in self.next.keys() {
            let (unit, name) = rel.rsplit_once('/').unwrap_or(("", rel.as_str()));
            if !matches!(name, IMAGE_NAME | MAP_NAME) || !image(rel) {
                continue;
            }
            for other in [IMAGE_NAME, MAP_NAME, BLOB_NAME] {
                let key = if unit.is_empty() {
                    other.to_owned()
                } else {
                    format!("{unit}/{other}")
                };
                if !self.next.contains_key(&key)
                    && !self.retire.contains(&key)
                    && metadata(&out.join(&key))?.is_some()
                {
                    return conflict(&out.join(key));
                }
            }
        }
        Ok(())
    }

    fn apply(
        &mut self,
        out: &Path,
        stage: &Path,
        work: &Path,
        old: &Inventory,
        moves: &mut Moves,
    ) -> Result<()> {
        for rel in &self.create {
            let dir = out.join(rel);
            fs::create_dir(&dir)?;
            moves.created.push(dir.clone());
            self.next.insert(
                rel.clone(),
                format!("dir:{}", identity(&dir.symlink_metadata()?)),
            );
        }
        if !self.retire.is_empty() {
            let backup = fresh(out, ".relift-retired-")?;
            moves.created.push(backup.clone());
            for rel in &self.retire {
                moves.rename(out.join(rel), backup.join(rel))?;
            }
        }
        for rel in &self.install {
            let dest = out.join(rel);
            if metadata(&dest)?.is_some() {
                moves.rename(dest.clone(), work.join("previous").join(rel))?;
            }
            moves.rename(stage.join(rel), dest)?;
        }
        if &self.next != old {
            let new = work.join(RECEIPT);
            relift_cache::write_if_changed(&new, receipt(out, &self.next)?.as_bytes())?;
            fs::rename(new, out.join(RECEIPT))?;
        }
        for rel in self.prune.iter().rev() {
            let _ = fs::remove_dir(out.join(rel));
        }
        Ok(())
    }
}

fn real_parents(out: &Path, rel: &str) -> Result<bool> {
    let mut path = out.to_owned();
    for part in rel.split('/').take(rel.matches('/').count()) {
        path.push(part);
        if !metadata(&path)?.is_some_and(|m| m.is_dir()) {
            return Ok(false);
        }
    }
    Ok(true)
}

fn image(rel: &str) -> bool {
    let parts: Vec<_> = rel.split('/').collect();
    matches!(
        parts.as_slice(),
        [IMAGE_NAME | MAP_NAME | BLOB_NAME]
            | ["dlc", _, _, IMAGE_NAME | MAP_NAME | BLOB_NAME]
            | ["programs", _, IMAGE_NAME | MAP_NAME | BLOB_NAME]
    )
}

#[derive(Default)]
struct Moves {
    renamed: Vec<(PathBuf, PathBuf)>,
    created: Vec<PathBuf>,
}

impl Moves {
    fn create_dirs(&mut self, parent: &Path) -> Result<()> {
        let dirs: Vec<_> = parent
            .ancestors()
            .filter(|d| !d.as_os_str().is_empty())
            .collect();
        for dir in dirs.into_iter().rev() {
            match metadata(dir)? {
                Some(m) if m.is_dir() => (),
                Some(_) => return conflict(dir),
                None => match fs::create_dir(dir) {
                    Ok(()) => self.created.push(dir.to_owned()),
                    Err(e) if e.kind() == ErrorKind::AlreadyExists => {
                        if !metadata(dir)?.is_some_and(|m| m.is_dir()) {
                            return conflict(dir);
                        }
                    }
                    Err(e) => return Err(e.into()),
                },
            }
        }
        Ok(())
    }

    fn rename(&mut self, from: PathBuf, to: PathBuf) -> Result<()> {
        self.create_dirs(to.parent().expect("import destination"))?;
        fs::rename(&from, &to)?;
        self.renamed.push((from, to));
        Ok(())
    }

    fn rollback(&self) -> Result<()> {
        for (from, to) in self.renamed.iter().rev() {
            fs::rename(to, from)?;
        }
        for path in self.created.iter().rev() {
            let _ = fs::remove_dir(path);
        }
        Ok(())
    }
}

const STAGING_PREFIX: &str = ".relift-import-work-";

fn in_staging_area(path: &Path) -> bool {
    path.components().any(|part| {
        let name = part.as_os_str().to_string_lossy().to_ascii_lowercase();
        name.strip_prefix(STAGING_PREFIX)
            .is_some_and(|suffix| !suffix.is_empty() && suffix.bytes().all(|b| b.is_ascii_digit()))
    })
}

fn staging_base(out: &Path) -> Result<PathBuf> {
    if in_staging_area(out) {
        return conflict(out);
    }
    let mut dir = PathBuf::new();
    let mut base = PathBuf::new();
    for part in out.components() {
        dir.push(part);
        if let Some(m) = metadata(&dir)? {
            if !m.is_dir() {
                return conflict(&dir);
            }
            base.clone_from(&dir);
        }
    }
    let physical = fs::canonicalize(if base.as_os_str().is_empty() {
        Path::new(".")
    } else {
        &base
    })?;
    if in_staging_area(&physical) {
        return conflict(out);
    }
    Ok(base)
}

pub(super) fn run(out: &Path, write: impl FnOnce(&Path) -> Result<Report>) -> Result<Report> {
    let base = staging_base(out)?;
    let old = load(out)?;
    let work = fresh(&base, STAGING_PREFIX)?;
    let stage = work.join("next");
    let mut plan = Plan::default();
    let mut moves = Moves::default();
    let result = (|| {
        let mut report = write(&stage)?;
        moves.create_dirs(out)?;
        staging_base(out)?;
        if load(out)? != old {
            return conflict(&out.join(RECEIPT));
        }
        plan.check(&stage, out, "", &old)?;
        plan.stale(out, &old)?;
        plan.apply(out, &stage, &work, &old, &mut moves)?;
        report.written = plan.install.len();
        Ok(report)
    })();
    if result.is_err()
        && let Err(e) = moves.rollback()
    {
        return Err(Error::Format(format!(
            "rollback failed: {e}; recover previous files from {}",
            work.display()
        )));
    }
    let _ = fs::remove_dir_all(work);
    result
}
