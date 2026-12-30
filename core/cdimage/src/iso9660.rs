//! A read-only ISO 9660 reader: the primary volume descriptor at sector 16
//! of the first data track, directory records, path lookup and bounded
//! ranged file reads.
//!
//! For systems with a boot area before the volume descriptor, every file extent is
//! checked against the disc before it is read, so a record that names more
//! than the disc holds is an error and never an allocation.

use std::io;

use iso9660::{DirectoryEntry, ISO9660, ISO9660Reader, ISOError};

use crate::disc::{SectorReader, USER};
use crate::error::{Error, Result};

/// The sector of the primary volume descriptor, relative to the track.
pub const PVD_SECTOR: u32 = 16;
const MAX_DEPTH: usize = 32;
const MAX_ENTRIES: usize = 200_000;

/// A directory record.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Entry {
    /// The identifier with the `;1` version suffix removed.
    pub name: String,
    /// The first sector, relative to the start of the data track.
    pub extent: u32,
    /// The size in bytes.
    pub size: u32,
    /// Whether the entry is a directory.
    pub directory: bool,
    /// The `/`-separated path from the root.
    pub path: String,
}

struct Sectors<'a> {
    disc: &'a dyn SectorReader,
    base: u32,
}

impl ISO9660Reader for Sectors<'_> {
    fn read_at(&mut self, buf: &mut [u8], lba: u64) -> io::Result<usize> {
        let lba = u32::try_from(lba)
            .ok()
            .and_then(|l| self.base.checked_add(l))
            .ok_or_else(|| io::Error::other("sector number out of range"))?;
        let out: &mut [u8; USER] = buf
            .try_into()
            .map_err(|_| io::Error::other("reads are one 2048-byte sector"))?;
        self.disc
            .read_user(lba, out)
            .map_err(|e| io::Error::other(e.to_string()))?;
        Ok(USER)
    }
}

fn iso_err(e: ISOError) -> Error {
    Error::Iso(e.to_string())
}

fn entry_of(parent: &str, e: &DirectoryEntry<Sectors<'_>>) -> Entry {
    let h = e.header();
    let name = e.identifier().to_owned();
    let path = format!("{parent}/{name}");
    Entry {
        name,
        extent: h.extent_loc,
        size: h.extent_length,
        directory: matches!(e, DirectoryEntry::Directory(_)),
        path,
    }
}

/// A mounted volume.
pub struct Volume<'a> {
    iso: ISO9660<Sectors<'a>>,
    disc: &'a dyn SectorReader,
    base: u32,
    /// The volume identifier.
    pub id: String,
    /// The volume size in sectors.
    pub sectors: u32,
    /// The root directory.
    pub root: Entry,
}

fn both32(b: &[u8], at: usize, what: &str) -> Result<u32> {
    let le = u32::from_le_bytes([b[at], b[at + 1], b[at + 2], b[at + 3]]);
    let be = u32::from_be_bytes([b[at + 4], b[at + 5], b[at + 6], b[at + 7]]);
    if le != be {
        return Err(Error::Iso(format!(
            "{what}: little and big endian halves differ"
        )));
    }
    Ok(le)
}

impl<'a> Volume<'a> {
    /// Mount the volume of the first data track.
    ///
    /// # Errors
    ///
    /// There is no data track, no `CD001` descriptor at sector 16, or the
    /// descriptor is malformed.
    pub fn mount(disc: &'a dyn SectorReader) -> Result<Volume<'a>> {
        let base = disc
            .tracks()
            .iter()
            .find(|t| t.kind.is_data())
            .ok_or_else(|| Error::Unsupported("the disc has no data track".to_owned()))?
            .start_lba;
        let mut pvd = [0u8; USER];
        let sector = base.checked_add(PVD_SECTOR).ok_or(Error::OutOfRange(-1))?;
        disc.read_user(sector, &mut pvd)?;
        if &pvd[1..6] != b"CD001" {
            return Err(Error::Iso("no volume descriptor with id CD001".to_owned()));
        }
        let block = u16::from_le_bytes([pvd[128], pvd[129]]);
        if pvd[0] == 1 && block != 2048 {
            return Err(Error::Unsupported(format!("logical block size {block}")));
        }
        let iso = ISO9660::new(Sectors { disc, base }).map_err(iso_err)?;
        let id = pvd[40..72]
            .iter()
            .map(|&c| if c.is_ascii() { c as char } else { '?' })
            .collect::<String>()
            .trim_end()
            .to_owned();
        let root = entry_of("", &DirectoryEntry::Directory(iso.root.clone()));
        Ok(Volume {
            iso,
            disc,
            base,
            id,
            sectors: both32(&pvd, 80, "volume size")?,
            root: Entry {
                name: String::new(),
                path: String::new(),
                ..root
            },
        })
    }

    fn open(&self, path: &str) -> Result<DirectoryEntry<Sectors<'a>>> {
        self.iso
            .open(path)
            .map_err(iso_err)?
            .ok_or_else(|| Error::NotFound(path.to_owned()))
    }

    /// The entries of a directory, `.` and `..` included, in record order.
    ///
    /// # Errors
    ///
    /// A record is malformed or a sector cannot be read.
    pub fn list(&self, dir: &Entry) -> Result<Vec<Entry>> {
        if !dir.directory {
            return Err(Error::Iso(format!("`{}` is not a directory", dir.name)));
        }
        let DirectoryEntry::Directory(d) = self.open(&dir.path)? else {
            return Err(Error::Iso(format!("`{}` is not a directory", dir.name)));
        };
        let mut entries = Vec::new();
        for entry in d.contents() {
            if entries.len() >= MAX_ENTRIES + 2 {
                return Err(Error::Iso("more than 200000 directory entries".to_owned()));
            }
            entries.push(entry_of(&dir.path, &entry.map_err(iso_err)?));
        }
        Ok(entries)
    }

    /// The entries of the root after `.` and `..`, in record order.
    ///
    /// # Errors
    ///
    /// As [`Volume::list`].
    pub fn root_entries(&self) -> Result<Vec<Entry>> {
        Ok(self
            .list(&self.root)?
            .into_iter()
            .filter(|e| e.name != "." && e.name != "..")
            .collect())
    }

    /// The 1st read file: the first entry of the root after `.` and `..`.
    ///
    /// # Errors
    ///
    /// As [`Volume::list`], or the root has no entry, or the first entry is
    /// a directory.
    pub fn first_read_file(&self) -> Result<Entry> {
        let first = self
            .root_entries()?
            .into_iter()
            .next()
            .ok_or_else(|| Error::NotFound("the root has no files".to_owned()))?;
        if first.directory {
            return Err(Error::Iso(format!(
                "the first root entry `{}` is a directory",
                first.name
            )));
        }
        Ok(first)
    }

    /// Look up a `/`-separated path; names compare case-insensitively and
    /// without the `;1` suffix.
    ///
    /// # Errors
    ///
    /// A component is missing, a non-final component is a file, or reading
    /// fails.
    pub fn lookup(&self, path: &str) -> Result<Entry> {
        let clean: Vec<&str> = path
            .split('/')
            .filter(|p| !p.is_empty())
            .map(|p| p.rsplit_once(';').map_or(p, |(a, _)| a))
            .collect();
        let found = self.open(&clean.join("/"))?;
        Ok(entry_of(
            &clean[..clean.len().saturating_sub(1)]
                .iter()
                .map(|p| format!("/{p}"))
                .collect::<String>(),
            &found,
        ))
    }

    /// Every file and directory with its path, depth first, record order.
    ///
    /// # Errors
    ///
    /// As [`Volume::list`], or the tree exceeds 32 levels or 200,000 entries.
    pub fn walk(&self) -> Result<Vec<(String, Entry)>> {
        let mut out = Vec::new();
        self.walk_into(&self.root, 0, &mut out)?;
        Ok(out)
    }

    /// The disc this volume is mounted on.
    pub fn disc(&self) -> &'a dyn SectorReader {
        self.disc
    }

    fn walk_into(&self, dir: &Entry, depth: usize, out: &mut Vec<(String, Entry)>) -> Result<()> {
        if depth > MAX_DEPTH {
            return Err(Error::Iso(
                "directories nest deeper than 32 levels".to_owned(),
            ));
        }
        for e in self.list(dir)? {
            if e.name == "." || e.name == ".." {
                continue;
            }
            if out.len() >= MAX_ENTRIES {
                return Err(Error::Iso("more than 200000 directory entries".to_owned()));
            }
            out.push((e.path.clone(), e.clone()));
            if e.directory {
                self.walk_into(&e, depth + 1, out)?;
            }
        }
        Ok(())
    }

    /// The bytes of a file.
    ///
    /// # Errors
    ///
    /// The entry is a directory, its extent is not on the disc, or a sector
    /// cannot be read.
    pub fn read_file(&self, entry: &Entry) -> Result<Vec<u8>> {
        self.read_range(entry, 0, entry.size as usize)
    }

    /// Up to `len` bytes of a file from `offset`; fewer when the file ends.
    ///
    /// # Errors
    ///
    /// The entry is a directory, its extent is not on the disc, or a sector
    /// cannot be read.
    pub fn read_range(&self, entry: &Entry, offset: u64, len: usize) -> Result<Vec<u8>> {
        if entry.directory {
            return Err(Error::Iso(format!("`{}` is a directory", entry.name)));
        }
        let size = u64::from(entry.size);
        let sectors = size.div_ceil(USER as u64);
        let first = u64::from(self.base) + u64::from(entry.extent);
        if first + sectors > u64::from(self.disc.sector_count()) {
            return Err(Error::Iso(format!(
                "`{}` extends past the end of the disc",
                entry.name
            )));
        }
        let end = size.min(offset.saturating_add(len as u64));
        if offset >= end {
            return Ok(Vec::new());
        }
        let mut out = Vec::with_capacity(usize::try_from(end - offset).unwrap_or(0).min(1 << 20));
        let mut buf = [0u8; USER];
        let mut at = offset;
        while at < end {
            let sector =
                u32::try_from(first + at / USER as u64).map_err(|_| Error::OutOfRange(-1))?;
            self.disc.read_user(sector, &mut buf)?;
            let from = (at % USER as u64) as usize;
            let take = ((end - at) as usize).min(USER - from);
            out.extend_from_slice(&buf[from..from + take]);
            at += take as u64;
        }
        Ok(out)
    }
}
