use std::io;
use std::sync::Arc;

use iso9660::{DirectoryEntry, ISO9660, ISO9660Reader, ISODirectory};

use crate::USER_SIZE;
use crate::disc::Disc;
use crate::error::Error;

const PVD_SECTOR: u32 = 16;
const MAX_DEPTH: usize = 64;

type Found = Option<(Entry, Option<ISODirectory<Sectors>>)>;

/// A file or directory of the volume.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Entry {
    /// Path from the root, with `/` separators and no version suffix.
    pub path: String,
    /// Disc sector of the first byte.
    pub lba: u32,
    /// Size in bytes (the extent size for a directory).
    pub size: u32,
    /// True for a directory.
    pub is_dir: bool,
}

struct Sectors {
    disc: Arc<Disc>,
    base: u32,
}

impl ISO9660Reader for Sectors {
    fn read_at(&mut self, buf: &mut [u8], lba: u64) -> io::Result<usize> {
        let lba = u32::try_from(lba)
            .ok()
            .and_then(|l| self.base.checked_add(l))
            .ok_or_else(|| io::Error::other("sector number out of range"))?;
        let data = self
            .disc
            .read_data(lba, 0, buf.len())
            .map_err(|e| io::Error::other(e.to_string()))?;
        buf.copy_from_slice(&data);
        Ok(buf.len())
    }
}

/// The ISO 9660 volume on a data track.
pub struct Iso {
    disc: Arc<Disc>,
    base: u32,
    iso: ISO9660<Sectors>,
    volume_id: String,
}

fn iso_err(e: impl std::fmt::Display) -> Error {
    Error::Iso(e.to_string())
}

fn clean_name(raw: &str) -> String {
    let name = raw.split(';').next().unwrap_or("");
    name.strip_suffix('.').unwrap_or(name).to_string()
}

fn is_dot(name: &str) -> bool {
    name.is_empty() || name == "." || name == ".." || name == "\0" || name == "\u{1}"
}

impl Iso {
    /// Opens the volume that starts at sector `base`.
    /// coverage: segacd/formats iso.pvd
    pub fn open(disc: Arc<Disc>, base: u32) -> Result<Iso, Error> {
        let pvd_lba = base.checked_add(PVD_SECTOR).ok_or(Error::Truncated)?;
        let pvd = disc.read_data(pvd_lba, 0, USER_SIZE)?;
        if pvd[0] != 1 || &pvd[1..6] != b"CD001" || pvd[6] != 1 {
            return Err(Error::Iso("no primary volume descriptor".to_string()));
        }
        let block = u16::from_le_bytes([pvd[128], pvd[129]]);
        if usize::from(block) != USER_SIZE {
            return Err(Error::Iso("logical block size is not 2048".to_string()));
        }
        let volume_id = String::from_utf8_lossy(&pvd[40..72]).trim_end().to_string();
        let iso = ISO9660::new(Sectors {
            disc: Arc::clone(&disc),
            base,
        })
        .map_err(iso_err)?;
        Ok(Iso {
            disc,
            base,
            iso,
            volume_id,
        })
    }

    /// Opens the volume on the first data track.
    pub fn open_first_data(disc: Arc<Disc>) -> Result<Iso, Error> {
        let start = disc
            .tracks()
            .iter()
            .find(|t| t.kind.is_data())
            .map(|t| t.start)
            .ok_or(Error::NoTracks)?;
        Iso::open(disc, start)
    }

    /// The volume label.
    pub fn volume_id(&self) -> &str {
        &self.volume_id
    }

    fn entry_of(&self, parent: &str, e: &DirectoryEntry<Sectors>) -> Result<Entry, Error> {
        let h = e.header();
        let name = clean_name(e.identifier());
        let path = if parent.is_empty() {
            name
        } else {
            format!("{parent}/{name}")
        };
        Ok(Entry {
            path,
            lba: self
                .base
                .checked_add(h.extent_loc)
                .ok_or(Error::Truncated)?,
            size: h.extent_length,
            is_dir: matches!(e, DirectoryEntry::Directory(_)),
        })
    }

    fn children(
        &self,
        dir: &ISODirectory<Sectors>,
        parent: &str,
    ) -> Result<Vec<(Entry, DirectoryEntry<Sectors>)>, Error> {
        let mut out = Vec::new();
        for e in dir.contents() {
            let e = e.map_err(iso_err)?;
            if is_dot(e.identifier()) {
                continue;
            }
            out.push((self.entry_of(parent, &e)?, e));
        }
        Ok(out)
    }

    fn root_entry(&self) -> Entry {
        let root = DirectoryEntry::Directory(self.iso.root.clone());
        let h = root.header();
        Entry {
            path: String::new(),
            lba: self.base.saturating_add(h.extent_loc),
            size: h.extent_length,
            is_dir: true,
        }
    }

    fn find(&self, path: &str) -> Result<Found, Error> {
        let mut cur = (self.root_entry(), Some(self.iso.root.clone()));
        for (depth, part) in path.split('/').filter(|p| !p.is_empty()).enumerate() {
            let Some(dir) = cur.1.as_ref().filter(|_| depth < MAX_DEPTH) else {
                return Ok(None);
            };
            let found = self.children(dir, &cur.0.path)?.into_iter().find(|(e, _)| {
                e.path
                    .rsplit('/')
                    .next()
                    .is_some_and(|n| n.eq_ignore_ascii_case(part))
            });
            match found {
                Some((e, DirectoryEntry::Directory(d))) => cur = (e, Some(d)),
                Some((e, _)) => cur = (e, None),
                None => return Ok(None),
            }
        }
        Ok(Some(cur))
    }

    /// The entry at a path, matched without regard to case.
    /// coverage: segacd/formats iso.path
    pub fn lookup(&self, path: &str) -> Result<Option<Entry>, Error> {
        Ok(self.find(path)?.map(|(e, _)| e))
    }

    /// The entries directly inside a directory; `""` is the root.
    pub fn list(&self, dir: &str) -> Result<Vec<Entry>, Error> {
        match self.find(dir)? {
            Some((e, Some(d))) => Ok(self
                .children(&d, &e.path)?
                .into_iter()
                .map(|(e, _)| e)
                .collect()),
            _ => Err(Error::Iso(format!("{dir} is not a directory"))),
        }
    }

    /// Every file under the root, depth first.
    /// coverage: segacd/formats iso.records
    pub fn files(&self) -> Result<Vec<Entry>, Error> {
        let mut out = Vec::new();
        let mut todo = vec![(String::new(), self.iso.root.clone(), 0usize)];
        while let Some((path, dir, depth)) = todo.pop() {
            if depth > MAX_DEPTH {
                return Err(Error::Iso("directories nest too deep".to_string()));
            }
            for (e, raw) in self.children(&dir, &path)? {
                match raw {
                    DirectoryEntry::Directory(d) => todo.push((e.path, d, depth + 1)),
                    _ => out.push(e),
                }
            }
        }
        out.sort_by(|a, b| a.path.cmp(&b.path));
        Ok(out)
    }

    /// The bytes of a file.
    pub fn read(&self, entry: &Entry) -> Result<Vec<u8>, Error> {
        self.disc.read_data(entry.lba, 0, entry.size as usize)
    }
}
