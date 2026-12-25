//! A read-only FAT12 view of any [`Sectors`] source, laid out by the boot sector's parameter
//! block as TOS reads it (no `$55AA` check; logical sectors may be several
//! physical ones).

use crate::boot::{BootSector, Bpb};
use crate::error::{Error, Result, le16, le32};
use crate::sectors::{Geometry, Sectors};

/// A directory entry.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Entry {
    /// The 8.3 name with a dot when there is an extension, as stored (upper case on TOS disks).
    pub name: String,
    /// The attribute byte.
    pub attributes: u8,
    /// The first cluster.
    pub cluster: u16,
    /// The size in bytes; 0 for directories.
    pub size: u32,
    /// The DOS time word.
    pub time: u16,
    /// The DOS date word.
    pub date: u16,
}

/// The directory attribute bit.
pub const ATTR_DIRECTORY: u8 = 0x10;
/// The volume label attribute bit.
pub const ATTR_VOLUME: u8 = 0x08;

impl Entry {
    /// Whether the entry is a directory.
    #[must_use]
    pub fn is_dir(&self) -> bool {
        self.attributes & ATTR_DIRECTORY != 0
    }
}

/// A FAT12 file system on a disk.
pub struct Fat<'a> {
    disk: &'a dyn Sectors,
    geometry: Geometry,
    /// The parameter block it is laid out by.
    pub bpb: Bpb,
    fat: Vec<u8>,
}

impl<'a> Fat<'a> {
    /// Open the file system of `disk` from its boot sector; `tracks` is the disk's track count.
    ///
    /// # Errors
    ///
    /// The boot sector is missing or its parameter block is not a FAT12 layout.
    ///
    /// coverage: atarist/formats fs.fat12
    pub fn open(disk: &'a dyn Sectors, tracks: u8) -> Result<Self> {
        let boot = BootSector::parse(disk.sector(0, 0, 1)?)?;
        let bpb = boot.bpb;
        if !bpb.plausible() {
            return Err(Error::invalid(
                "boot sector",
                "the parameter block is not a FAT12 layout",
            ));
        }
        let geometry = Geometry {
            tracks,
            sides: bpb.sides as u8,
            sectors: bpb.sectors_per_track as u8,
        };
        let mut fs = Fat {
            disk,
            geometry,
            bpb,
            fat: Vec::new(),
        };
        fs.fat = fs.read_logical(u32::from(bpb.reserved), u32::from(bpb.sectors_per_fat))?;
        Ok(fs)
    }

    fn phys_per_logical(&self) -> u32 {
        u32::from(self.bpb.bytes_per_sector / 512)
    }

    fn read_logical(&self, first: u32, count: u32) -> Result<Vec<u8>> {
        let k = self.phys_per_logical();
        let mut out = Vec::with_capacity((count * k * 512) as usize);
        for lsn in first * k..(first + count) * k {
            out.extend_from_slice({
                let (t, h, s) = self.geometry.chs(lsn);
                self.disk.sector(t, h, s)?
            });
        }
        Ok(out)
    }

    fn root_first(&self) -> u32 {
        u32::from(self.bpb.reserved)
            + u32::from(self.bpb.fats) * u32::from(self.bpb.sectors_per_fat)
    }

    fn root_sectors(&self) -> u32 {
        (u32::from(self.bpb.root_entries) * 32).div_ceil(u32::from(self.bpb.bytes_per_sector))
    }

    fn cluster_count(&self) -> u32 {
        let data = self.root_first() + self.root_sectors();
        u32::from(self.bpb.total_sectors).saturating_sub(data)
            / u32::from(self.bpb.sectors_per_cluster)
    }

    /// The FAT entry of cluster `n`.
    #[must_use]
    pub fn next(&self, n: u16) -> u16 {
        let at = usize::from(n) * 3 / 2;
        if at + 1 >= self.fat.len() {
            return 0xFFF;
        }
        let w = le16(&self.fat, at);
        if n & 1 == 0 { w & 0xFFF } else { w >> 4 }
    }

    /// The clusters of the chain starting at `first`.
    ///
    /// # Errors
    ///
    /// The chain loops, points outside the disk or at a free cluster.
    pub fn chain(&self, first: u16) -> Result<Vec<u16>> {
        let limit = self.cluster_count() + 2;
        let mut out = Vec::new();
        let mut n = first;
        while (2..0xFF0).contains(&n) {
            if u32::from(n) >= limit || out.len() as u32 > limit {
                return Err(Error::invalid(
                    "fat chain",
                    format!("cluster {n} from {first}"),
                ));
            }
            out.push(n);
            n = self.next(n);
            if n == 0 {
                return Err(Error::invalid(
                    "fat chain",
                    format!("free cluster in the chain from {first}"),
                ));
            }
        }
        Ok(out)
    }

    fn read_chain(&self, first: u16) -> Result<Vec<u8>> {
        let spc = u32::from(self.bpb.sectors_per_cluster);
        let data = self.root_first() + self.root_sectors();
        let mut out = Vec::new();
        for c in self.chain(first)? {
            out.extend(self.read_logical(data + (u32::from(c) - 2) * spc, spc)?);
        }
        Ok(out)
    }

    fn parse_dir(raw: &[u8]) -> Vec<Entry> {
        let mut out = Vec::new();
        for e in raw.as_chunks::<32>().0 {
            if e[0] == 0 {
                break;
            }
            if e[0] == 0xE5 || e[11] & ATTR_VOLUME != 0 || e[0] == b'.' {
                continue;
            }
            let base = String::from_utf8_lossy(&e[0..8]).trim_end().to_string();
            let ext = String::from_utf8_lossy(&e[8..11]).trim_end().to_string();
            let name = if ext.is_empty() {
                base
            } else {
                format!("{base}.{ext}")
            };
            out.push(Entry {
                name,
                attributes: e[11],
                time: le16(e, 22),
                date: le16(e, 24),
                cluster: le16(e, 26),
                size: le32(e, 28),
            });
        }
        out
    }

    /// The entries of the root directory.
    ///
    /// # Errors
    ///
    /// A root directory sector is missing.
    pub fn root(&self) -> Result<Vec<Entry>> {
        Ok(Self::parse_dir(
            &self.read_logical(self.root_first(), self.root_sectors())?,
        ))
    }

    /// The entries of the directory at `path` (`/`-separated, case-insensitive; empty for the root).
    ///
    /// # Errors
    ///
    /// The path is missing or not a directory, or its sectors are unreadable.
    pub fn list(&self, path: &str) -> Result<Vec<Entry>> {
        let mut entries = self.root()?;
        for part in path.split(['/', '\\']).filter(|p| !p.is_empty()) {
            let e = entries
                .iter()
                .find(|e| e.is_dir() && e.name.eq_ignore_ascii_case(part))
                .ok_or_else(|| Error::NotFound(path.to_string()))?;
            entries = Self::parse_dir(&self.read_chain(e.cluster)?);
        }
        Ok(entries)
    }

    /// The bytes of the file at `path`.
    ///
    /// # Errors
    ///
    /// The file is missing, is a directory, or its chain is broken or shorter than its size.
    pub fn read(&self, path: &str) -> Result<Vec<u8>> {
        let (dir, name) = match path.rfind(['/', '\\']) {
            Some(i) => (&path[..i], &path[i + 1..]),
            None => ("", path),
        };
        let e = self
            .list(dir)?
            .into_iter()
            .find(|e| !e.is_dir() && e.name.eq_ignore_ascii_case(name))
            .ok_or_else(|| Error::NotFound(path.to_string()))?;
        if e.size == 0 {
            return Ok(Vec::new());
        }
        let mut bytes = self.read_chain(e.cluster)?;
        if bytes.len() < e.size as usize {
            return Err(Error::invalid(
                "fat file",
                format!("{path} has {} of {} bytes", bytes.len(), e.size),
            ));
        }
        bytes.truncate(e.size as usize);
        Ok(bytes)
    }

    /// Every file on the disk as `(path, entry)`, depth first, directories before their contents.
    ///
    /// # Errors
    ///
    /// A directory is unreadable.
    pub fn walk(&self) -> Result<Vec<(String, Entry)>> {
        let mut out = Vec::new();
        let mut stack = vec![(String::new(), self.root()?)];
        let mut seen = 0usize;
        while let Some((prefix, entries)) = stack.pop() {
            let mut subdirs = Vec::new();
            for e in entries {
                let path = if prefix.is_empty() {
                    e.name.clone()
                } else {
                    format!("{prefix}/{}", e.name)
                };
                seen += 1;
                if seen > 65_536 {
                    return Err(Error::invalid("fat walk", "too many entries"));
                }
                if e.is_dir() {
                    subdirs.push((path.clone(), self.read_chain(e.cluster)?));
                }
                out.push((path, e));
            }
            for (p, raw) in subdirs.into_iter().rev() {
                stack.push((p, Self::parse_dir(&raw)));
            }
        }
        Ok(out)
    }
}
