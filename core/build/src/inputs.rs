//! Per-edge input receipts shared by the two build drivers. Keep one entry
//! per distinct file, not one copy of a common header per translation unit.

use super::{Compile, Paths, dep_key, depfile};
use std::collections::{HashMap, HashSet};
use std::hash::{DefaultHasher, Hash, Hasher};
use std::io::{self, Read};
use std::path::{Path, PathBuf};

/// Unix file status changes even when a copier restores the old mtime.
/// Never memoize a racy timestamp, or use creation time as change time.
#[cfg(unix)]
fn identity(m: &std::fs::Metadata, before: std::time::SystemTime) -> u64 {
    use std::os::unix::fs::MetadataExt;
    let Ok(age) = before.duration_since(std::time::UNIX_EPOCH) else {
        return 0;
    };
    if i128::from(m.ctime()) + 1 >= i128::from(age.as_secs()) {
        return 0;
    }
    let mut hash = DefaultHasher::new();
    (
        m.dev(),
        m.ino(),
        m.len(),
        m.ctime(),
        m.ctime_nsec(),
        m.mtime(),
        m.mtime_nsec(),
    )
        .hash(&mut hash);
    hash.finish()
}

#[cfg(not(unix))]
fn identity(_: &std::fs::Metadata, _: std::time::SystemTime) -> u64 {
    0
}

fn digest(path: &Path) -> io::Result<u64> {
    let mut file = std::fs::File::open(path)?;
    let mut hash = DefaultHasher::new();
    let mut buf = [0; 65536];
    loop {
        let n = file.read(&mut buf)?;
        if n == 0 {
            return Ok(hash.finish());
        }
        hash.write(&buf[..n]);
    }
}

/// Read one Make rule, including wrapped lines, quoted names and drive letters.
fn dependencies(text: &str) -> Option<Vec<PathBuf>> {
    let (_, rule) = text.split_once(": ").or_else(|| text.split_once(":\\\n"))?;
    let mut paths = Vec::new();
    let mut path = String::new();
    let mut chars = rule.chars().peekable();
    while let Some(ch) = chars.next() {
        match ch {
            '\\' if chars.next_if_eq(&'\n').is_some() => {}
            '\\' if chars.next_if_eq(&'\r').is_some() => {
                chars.next_if_eq(&'\n')?;
            }
            '\\' => path.push(
                chars
                    .next_if(|c| matches!(c, ' ' | '\t' | '#'))
                    .unwrap_or('\\'),
            ),
            '$' if chars.next_if_eq(&'$').is_some() => path.push('$'),
            ' ' | '\t' | '\r' | '\n' => {
                if !path.is_empty() {
                    paths.push(PathBuf::from(&path));
                    path.clear();
                }
            }
            _ => path.push(ch),
        }
    }
    (!paths.is_empty() && path.is_empty() && text.ends_with('\n')).then_some(paths)
}

pub(super) struct Inputs<'a> {
    dir: &'a Path,
    paths: Paths<'a>,
    ninja: bool,
    file: PathBuf,
    dirty: HashSet<PathBuf>,
    observed: HashMap<PathBuf, (u64, u64)>,
}

impl<'a> Inputs<'a> {
    pub(super) fn plan(plan: &'a super::Plan, dir: &'a Path, ninja: bool) -> Self {
        let root = if ninja { plan.root.as_deref() } else { None };
        Self::load(
            dir,
            root,
            ninja,
            plan.compiles
                .iter()
                .map(|c| &c.obj)
                .chain((!plan.link_inputs.is_empty()).then_some(&plan.output)),
        )
    }

    pub(super) fn graph(graph: &'a super::Graph, dir: &'a Path, ninja: bool) -> Self {
        Self::load(
            dir,
            None,
            ninja,
            graph.compiles.iter().map(|c| &c.obj).chain(
                graph
                    .links
                    .iter()
                    .filter(|l| !l.inputs.is_empty())
                    .map(|l| &l.output),
            ),
        )
    }

    fn load(
        dir: &'a Path,
        root: Option<&'a Path>,
        ninja: bool,
        outputs: impl Iterator<Item = &'a PathBuf>,
    ) -> Self {
        let file = dir.join(".relift-inputs");
        let mut state = Self {
            dir,
            paths: Paths::new(root, dir),
            ninja,
            file,
            dirty: HashSet::new(),
            observed: HashMap::new(),
        };
        let clean = std::fs::read(&state.file)
            .ok()
            .and_then(|mut bytes| state.check(&mut bytes))
            .unwrap_or_default();
        for output in outputs {
            if !clean.contains(&state.key(output))
                && state.resolve(&state.paths.path(output)).exists()
            {
                state.dirty.insert(output.clone());
            }
        }
        state
    }

    fn key(&self, path: &Path) -> u64 {
        let mut h = DefaultHasher::new();
        self.ninja.hash(&mut h);
        self.paths.path(path).hash(&mut h);
        h.finish()
    }

    fn resolve(&self, path: &Path) -> PathBuf {
        if self.ninja {
            self.dir.join(path)
        } else {
            path.to_owned()
        }
    }

    fn fingerprint(&self, path: &Path, old: Option<(u64, u64)>) -> Option<(u64, u64)> {
        let path = self.resolve(path);
        let m = path.metadata().ok()?;
        if !m.is_file() {
            return None;
        }
        let id = identity(&m, std::time::SystemTime::now());
        if id != 0 && old.is_some_and(|v| v.0 == id) {
            return old;
        }
        Some((id, digest(&path).ok()?))
    }

    /// A checked, length-prefixed list of output keys followed by records
    /// (path, file identity, content digest, keys of affected outputs).
    /// On a warm build skip whole fan-out lists for unchanged inputs.
    fn check(&mut self, bytes: &mut [u8]) -> Option<HashSet<u64>> {
        let (sum, mut data) = bytes.split_at_checked(8)?;
        let mut updates = Vec::new();
        if dep_key(data) != sum {
            return None;
        }
        let mut clean = HashSet::new();
        let mut outputs = take(&mut data)?;
        while !outputs.is_empty() {
            clean.insert(number(&mut outputs)?);
        }
        while !data.is_empty() {
            let name = take(&mut data)?;
            let path = Path::new(std::str::from_utf8(name).ok()?);
            let offset = bytes.len() - data.len();
            let id = number(&mut data)?;
            let hash = number(&mut data)?;
            let now = self.fingerprint(path, Some((id, hash)));
            if let Some(value) = now {
                if value.1 == hash && value.0 != id {
                    updates.push((offset, value.0));
                }
                self.observed.insert(path.to_owned(), value);
            }
            let mut edges = take(&mut data)?;
            if now.is_none_or(|v| v.1 != hash) {
                while !edges.is_empty() {
                    clean.remove(&number(&mut edges)?);
                }
            }
        }
        if !updates.is_empty() {
            for (offset, value) in updates {
                bytes[offset..offset + 8].copy_from_slice(&value.to_le_bytes());
            }
            let sum = dep_key(&bytes[8..]);
            bytes[..8].copy_from_slice(&sum);
            relift_cache::write_if_changed(&self.file, bytes).ok()?;
        }
        Some(clean)
    }

    pub(super) fn dirty(&self, path: &Path) -> bool {
        self.dirty.contains(path)
    }

    pub(super) fn invalidate(&self) -> io::Result<()> {
        if !self.dirty.is_empty() {
            super::remove_if_present(&self.file)?;
        }
        Ok(())
    }

    pub(super) fn save<'b>(
        &self,
        compiles: &[Compile],
        links: impl Iterator<Item = (&'b PathBuf, &'b [PathBuf])>,
    ) -> io::Result<()> {
        let mut files: HashMap<PathBuf, Vec<u64>> = HashMap::new();
        let mut bytes = vec![0; 16];
        for c in compiles {
            let dep = depfile(&c.obj);
            let Some(deps) = std::fs::read_to_string(self.resolve(&self.paths.path(&dep)))
                .ok()
                .and_then(|text| dependencies(&text))
            else {
                continue;
            };
            let edge = self.key(&c.obj);
            bytes.extend_from_slice(&edge.to_le_bytes());
            for p in deps
                .into_iter()
                .chain([self.paths.path(&dep), self.paths.path(&c.src)])
            {
                files.entry(p).or_default().push(edge);
            }
        }
        for (out, inputs) in links {
            let edge = self.key(out);
            bytes.extend_from_slice(&edge.to_le_bytes());
            for path in inputs {
                files.entry(self.paths.path(path)).or_default().push(edge);
            }
        }
        let edge_bytes = bytes.len() as u64 - 16;
        bytes[8..16].copy_from_slice(&edge_bytes.to_le_bytes());
        for (path, edges) in files {
            let Some((id, hash)) = self.fingerprint(&path, self.observed.get(&path).copied())
            else {
                return super::remove_if_present(&self.file);
            };
            let Some(name) = path.to_str() else {
                return super::remove_if_present(&self.file);
            };
            bytes.extend_from_slice(&(name.len() as u64).to_le_bytes());
            bytes.extend_from_slice(name.as_bytes());
            bytes.extend_from_slice(&id.to_le_bytes());
            bytes.extend_from_slice(&hash.to_le_bytes());
            bytes.extend_from_slice(&(8 * edges.len() as u64).to_le_bytes());
            for edge in edges {
                bytes.extend_from_slice(&edge.to_le_bytes());
            }
        }
        let sum = dep_key(&bytes[8..]);
        bytes[..8].copy_from_slice(&sum);
        relift_cache::write_if_changed(&self.file, &bytes)?;
        Ok(())
    }
}

fn number(data: &mut &[u8]) -> Option<u64> {
    Some(u64::from_le_bytes(data.split_off(..8)?.try_into().ok()?))
}
fn take<'a>(data: &mut &'a [u8]) -> Option<&'a [u8]> {
    let len = usize::try_from(number(data)?).ok()?;
    data.split_off(..len)
}
