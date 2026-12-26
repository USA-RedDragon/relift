//! The Human68k file system, read only: the boot sector and its BPB, FAT12
//! and FAT16, 32-byte directory entries with the 18+3 names, subdirectories
//! and files by path. Names stay raw Shift-JIS bytes; [`display`] escapes
//! the non-ASCII ones.
//!
//! Sources: the public layouts as used by the open `scsitools` project and
//! Fuman68k (both MIT; facts only). Two dialects are read. The Human68k one
//! has a big-endian BPB at 0x12 of the boot sector, big-endian times and
//! dates, and a big-endian FAT16. The plain one has a little-endian BPB at
//! 0x0B and little-endian fields throughout. Without a usable BPB, a 2HD
//! image gets the default layout of the machine.

use std::borrow::Cow;

use crate::error::{Error, Result};
use crate::floppy::{Floppy, Media};

/// Attribute bit of a directory.
pub const ATTR_DIRECTORY: u8 = 0x10;
/// Attribute bit of the volume label.
pub const ATTR_VOLUME: u8 = 0x08;

/// Which byte order the structures use.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Dialect {
    /// Big-endian BPB at 0x12, big-endian time, date and FAT16.
    Human68k,
    /// Little-endian BPB at 0x0B and little-endian fields.
    Plain,
    /// No BPB: the default 2HD layout, big-endian fields.
    Default2hd,
}

impl Dialect {
    /// The name used in reports.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Dialect::Human68k => "human68k",
            Dialect::Plain => "plain",
            Dialect::Default2hd => "default-2hd",
        }
    }

    fn big(self) -> bool {
        !matches!(self, Dialect::Plain)
    }
}

/// The FAT entry width.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum FatKind {
    /// 12-bit entries.
    Fat12,
    /// 16-bit entries.
    Fat16,
}

impl FatKind {
    /// The name used in reports.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            FatKind::Fat12 => "FAT12",
            FatKind::Fat16 => "FAT16",
        }
    }
}

/// The BIOS parameter block of a volume.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Bpb {
    /// Which dialect it was read as.
    pub dialect: Dialect,
    /// Bytes per sector.
    pub bytes_per_sector: usize,
    /// Sectors per cluster.
    pub sectors_per_cluster: usize,
    /// Number of FATs.
    pub fats: usize,
    /// Reserved sectors before the first FAT.
    pub reserved: usize,
    /// Root directory entries.
    pub root_entries: usize,
    /// Total sectors of the volume.
    pub total_sectors: usize,
    /// Media descriptor byte.
    pub media: u8,
    /// Sectors of one FAT.
    pub fat_sectors: usize,
}

impl Bpb {
    /// The default layout of a 2HD floppy: 1232 sectors of 1024 bytes, one
    /// reserved, 2 FATs of 2 sectors, 192 root entries, 1 sector per cluster.
    pub const DEFAULT_2HD: Bpb = Bpb {
        dialect: Dialect::Default2hd,
        bytes_per_sector: 1024,
        sectors_per_cluster: 1,
        fats: 2,
        reserved: 1,
        root_entries: 192,
        total_sectors: 1232,
        media: 0xFE,
        fat_sectors: 2,
    };

    fn root_sectors(&self) -> usize {
        (self.root_entries * 32).div_ceil(self.bytes_per_sector)
    }

    fn data_start(&self) -> usize {
        self.reserved + self.fats * self.fat_sectors + self.root_sectors()
    }

    /// The number of data clusters.
    #[must_use]
    pub fn clusters(&self) -> usize {
        self.total_sectors.saturating_sub(self.data_start()) / self.sectors_per_cluster
    }

    fn plausible(&self) -> bool {
        [256, 512, 1024, 2048, 4096].contains(&self.bytes_per_sector)
            && self.sectors_per_cluster.is_power_of_two()
            && self.sectors_per_cluster <= 128
            && (1..=2).contains(&self.fats)
            && self.reserved >= 1
            && self.root_entries >= 16
            && (self.root_entries * 32).is_multiple_of(self.bytes_per_sector)
            && self.fat_sectors >= 1
            && self.total_sectors > self.data_start()
    }

    /// Read the BPB of a boot sector: the big-endian one at 0x12, then the
    /// little-endian one at 0x0B.
    #[must_use]
    pub fn from_boot(boot: &[u8]) -> Option<Bpb> {
        if boot.len() < 0x26 {
            return None;
        }
        let be16 = |at: usize| usize::from(u16::from_be_bytes([boot[at], boot[at + 1]]));
        let be32 = |at: usize| {
            u32::from_be_bytes([boot[at], boot[at + 1], boot[at + 2], boot[at + 3]]) as usize
        };
        let total = if be16(0x1A) != 0 {
            be16(0x1A)
        } else {
            be32(0x1E)
        };
        let big = Bpb {
            dialect: Dialect::Human68k,
            bytes_per_sector: be16(0x12),
            sectors_per_cluster: usize::from(boot[0x14]),
            fats: usize::from(boot[0x15]),
            reserved: be16(0x16),
            root_entries: be16(0x18),
            total_sectors: total,
            media: boot[0x1C],
            fat_sectors: usize::from(boot[0x1D]),
        };
        if big.plausible() {
            return Some(big);
        }
        let le16 = |at: usize| usize::from(u16::from_le_bytes([boot[at], boot[at + 1]]));
        let le32 = |at: usize| {
            u32::from_le_bytes([boot[at], boot[at + 1], boot[at + 2], boot[at + 3]]) as usize
        };
        let total = if le16(19) != 0 { le16(19) } else { le32(32) };
        let plain = Bpb {
            dialect: Dialect::Plain,
            bytes_per_sector: le16(11),
            sectors_per_cluster: usize::from(boot[13]),
            fats: usize::from(boot[16]),
            reserved: le16(14),
            root_entries: le16(17),
            total_sectors: total,
            media: boot[21],
            fat_sectors: le16(22),
        };
        plain.plausible().then_some(plain)
    }
}

/// One directory entry.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Entry {
    /// The full name with its extension as raw Shift-JIS bytes: the 8-byte
    /// name, the 10 extra bytes of the 18-byte name, a dot, the extension.
    pub name: Vec<u8>,
    /// The attribute byte.
    pub attr: u8,
    /// The time word as stored, decoded by the dialect's byte order.
    pub time: u16,
    /// The date word as stored, decoded by the dialect's byte order.
    pub date: u16,
    /// First cluster.
    pub cluster: u16,
    /// Size in bytes.
    pub size: u32,
}

impl Entry {
    /// Whether the entry is a directory.
    #[must_use]
    pub fn is_dir(&self) -> bool {
        self.attr & ATTR_DIRECTORY != 0
    }

    /// The name with non-ASCII bytes shown as `\xNN`.
    #[must_use]
    pub fn display_name(&self) -> String {
        display(&self.name)
    }

    /// The date as (year, month, day).
    #[must_use]
    pub fn ymd(&self) -> (u16, u8, u8) {
        (
            1980 + (self.date >> 9),
            u8::try_from((self.date >> 5) & 0xF).unwrap_or(0),
            u8::try_from(self.date & 0x1F).unwrap_or(0),
        )
    }

    /// The time as (hour, minute, second).
    #[must_use]
    pub fn hms(&self) -> (u8, u8, u8) {
        (
            u8::try_from(self.time >> 11).unwrap_or(0),
            u8::try_from((self.time >> 5) & 0x3F).unwrap_or(0),
            u8::try_from((self.time & 0x1F) * 2).unwrap_or(0),
        )
    }
}

/// Show raw name bytes: printable ASCII as itself, every other byte as `\xNN`.
#[must_use]
pub fn display(name: &[u8]) -> String {
    let mut s = String::new();
    for &b in name {
        if (0x20..0x7F).contains(&b) && b != b'\\' {
            s.push(char::from(b));
        } else {
            s.push_str(&format!("\\x{b:02x}"));
        }
    }
    s
}

/// Read raw name bytes from text: `\xNN` becomes that byte, `\\` a backslash.
///
/// # Errors
///
/// A `\x` that is not followed by two hex digits.
pub fn unescape(text: &str) -> Result<Vec<u8>> {
    let b = text.as_bytes();
    let mut out = Vec::with_capacity(b.len());
    let mut i = 0;
    while i < b.len() {
        if b[i] == b'\\' && b.get(i + 1) == Some(&b'x') {
            let hex = text
                .get(i + 2..i + 4)
                .and_then(|h| u8::from_str_radix(h, 16).ok())
                .ok_or_else(|| Error::Malformed(format!("bad escape in {text:?}")))?;
            out.push(hex);
            i += 4;
        } else {
            out.push(b[i]);
            i += 1;
        }
    }
    Ok(out)
}

#[derive(Clone, Debug)]
enum Source<'a> {
    Bytes(&'a [u8]),
    Floppy(&'a Floppy<'a>),
}

impl<'a> Source<'a> {
    fn records(&self, start: usize, count: usize, size: usize) -> Result<Cow<'a, [u8]>> {
        let end = start + count;
        match self {
            Self::Bytes(bytes) => start
                .checked_mul(size)
                .zip(end.checked_mul(size))
                .and_then(|(start, end)| bytes.get(start..end))
                .map(Cow::Borrowed)
                .ok_or_else(|| Error::Unreadable(format!("logical sector range {start}..{end}"))),
            Self::Floppy(floppy) => {
                let sector = |lba| {
                    floppy
                        .logical(lba)
                        .filter(|data| data.len() == size)
                        .ok_or_else(|| Error::Unreadable(format!("logical sector {lba}")))
                };
                if count == 1 {
                    return sector(start).map(Cow::Borrowed);
                }
                let mut bytes = Vec::new();
                for lba in start..end {
                    bytes.extend_from_slice(sector(lba)?);
                }
                Ok(Cow::Owned(bytes))
            }
        }
    }
}

/// A mounted volume.
#[derive(Clone, Debug)]
pub struct Volume<'a> {
    source: Source<'a>,
    /// The parameters in force.
    pub bpb: Bpb,
    /// The FAT width.
    pub fat_kind: FatKind,
    fat: Vec<u32>,
}

impl<'a> Volume<'a> {
    /// Mount a volume given its bytes from the boot sector on. `default_2hd`
    /// allows the default 2HD layout when no BPB reads.
    ///
    /// # Errors
    ///
    /// No BPB and no default, or the FAT or root lie outside the bytes.
    pub fn mount(bytes: &'a [u8], default_2hd: bool) -> Result<Volume<'a>> {
        let bpb = match Bpb::from_boot(bytes) {
            Some(b) => b,
            None if default_2hd && bytes.len() >= 1232 * 1024 => Bpb::DEFAULT_2HD,
            None => return Err(Error::Malformed("no usable BPB in the boot sector".into())),
        };
        let need = bpb.data_start() * bpb.bytes_per_sector;
        if bytes.len() < need {
            return Err(Error::Truncated("volume metadata"));
        }
        Self::mount_source(Source::Bytes(bytes), bpb)
    }

    /// Mount a floppy without reading sectors outside the primary FAT and BPB.
    ///
    /// # Errors
    ///
    /// The boot sector or primary FAT is missing or unreadable, or the BPB
    /// does not fit the floppy geometry.
    pub fn mount_floppy(floppy: &'a Floppy<'a>) -> Result<Volume<'a>> {
        let g = floppy.geometry();
        let source = Source::Floppy(floppy);
        let boot = source.records(0, 1, g.sector_size)?;
        let bpb = Bpb::from_boot(&boot)
            .or_else(|| (floppy.media == Some(Media::Hd2)).then_some(Bpb::DEFAULT_2HD))
            .ok_or_else(|| Error::Malformed("no usable BPB in the boot sector".into()))?;
        if bpb.bytes_per_sector != g.sector_size
            || bpb.total_sectors > g.cylinders * g.heads * g.sectors_per_track
        {
            return Err(Error::Malformed("BPB does not fit floppy geometry".into()));
        }
        Self::mount_source(source, bpb)
    }

    fn mount_source(source: Source<'a>, bpb: Bpb) -> Result<Volume<'a>> {
        let fat_kind = if bpb.clusters() < 4085 {
            FatKind::Fat12
        } else {
            FatKind::Fat16
        };
        let entries = bpb.clusters() + 2;
        let capacity = bpb.fat_sectors * bpb.bytes_per_sector;
        let bytes_needed = match fat_kind {
            FatKind::Fat12 => entries + (entries - 1) / 2 + 1,
            FatKind::Fat16 => entries.saturating_mul(2),
        };
        if bytes_needed > capacity {
            return Err(Error::Truncated("FAT"));
        }
        let fat_bytes = source.records(bpb.reserved, bpb.fat_sectors, bpb.bytes_per_sector)?;
        let mut fat = Vec::with_capacity(entries);
        for n in 0..entries {
            let v = match fat_kind {
                FatKind::Fat12 => {
                    let off = n + n / 2;
                    let pair = fat_bytes.get(off..off + 2).ok_or(Error::Truncated("FAT"))?;
                    let w = u32::from(u16::from_le_bytes([pair[0], pair[1]]));
                    if n % 2 == 1 { w >> 4 } else { w & 0xFFF }
                }
                FatKind::Fat16 => {
                    let pair = fat_bytes
                        .get(n * 2..n * 2 + 2)
                        .ok_or(Error::Truncated("FAT"))?;
                    if bpb.dialect.big() {
                        u32::from(u16::from_be_bytes([pair[0], pair[1]]))
                    } else {
                        u32::from(u16::from_le_bytes([pair[0], pair[1]]))
                    }
                }
            };
            fat.push(v);
        }
        Ok(Volume {
            source,
            bpb,
            fat_kind,
            fat,
        })
    }

    fn end_of_chain(&self, v: u32) -> bool {
        match self.fat_kind {
            FatKind::Fat12 => v >= 0xFF8,
            FatKind::Fat16 => v >= 0xFFF8,
        }
    }

    fn cluster_bytes(&self) -> usize {
        self.bpb.sectors_per_cluster * self.bpb.bytes_per_sector
    }

    fn chain(&self, first: u16) -> Result<Vec<u32>> {
        let mut out = Vec::new();
        let mut c = u32::from(first);
        while !self.end_of_chain(c) {
            let max = u32::try_from(self.fat.len()).unwrap_or(u32::MAX);
            if c < 2 || c >= max {
                return Err(Error::BadChain(format!(
                    "cluster {c} is outside the volume"
                )));
            }
            if out.len() > self.fat.len() {
                return Err(Error::BadChain("a cluster chain loops".into()));
            }
            out.push(c);
            c = self.fat[c as usize];
            if c == 0 {
                return Err(Error::BadChain(
                    "a cluster chain ends in a free cluster".into(),
                ));
            }
        }
        Ok(out)
    }

    fn cluster_data(&self, c: u32, bytes: usize) -> Result<Cow<'a, [u8]>> {
        let start = self.bpb.data_start() + (c as usize - 2) * self.bpb.sectors_per_cluster;
        let size = self.bpb.bytes_per_sector;
        self.source.records(start, bytes.div_ceil(size), size)
    }

    fn entries_of(&self, raw: &[u8]) -> Vec<Entry> {
        let mut out = Vec::new();
        for e in raw.as_chunks::<32>().0 {
            if e[0] == 0 {
                break;
            }
            if e[0] == 0xE5 {
                continue;
            }
            let attr = e[11];
            let big = self.bpb.dialect.big();
            let w = |at: usize| {
                if big {
                    u16::from_be_bytes([e[at], e[at + 1]])
                } else {
                    u16::from_le_bytes([e[at], e[at + 1]])
                }
            };
            let mut base = e[..8].to_vec();
            while base.last() == Some(&b' ') {
                base.pop();
            }
            if base.first() == Some(&0x05) {
                base[0] = 0xE5;
            }
            let mut extra = e[12..22].to_vec();
            while extra.last() == Some(&0) {
                extra.pop();
            }
            let mut ext = e[8..11].to_vec();
            while ext.last() == Some(&b' ') {
                ext.pop();
            }
            let mut name = base;
            name.extend_from_slice(&extra);
            if attr & ATTR_VOLUME == 0 && !ext.is_empty() {
                name.push(b'.');
            }
            name.extend_from_slice(&ext);
            out.push(Entry {
                name,
                attr,
                time: w(0x16),
                date: w(0x18),
                cluster: u16::from_le_bytes([e[0x1A], e[0x1B]]),
                size: u32::from_le_bytes([e[0x1C], e[0x1D], e[0x1E], e[0x1F]]),
            });
        }
        out
    }

    fn root_raw(&self) -> Result<Cow<'a, [u8]>> {
        let start = self.bpb.reserved + self.bpb.fats * self.bpb.fat_sectors;
        self.source
            .records(start, self.bpb.root_sectors(), self.bpb.bytes_per_sector)
    }

    /// The entries of the root directory, volume label included.
    ///
    /// # Errors
    ///
    /// The root lies outside the volume.
    pub fn root(&self) -> Result<Vec<Entry>> {
        Ok(self.entries_of(&self.root_raw()?))
    }

    /// The volume label, raw bytes, if the root has one.
    ///
    /// # Errors
    ///
    /// The root lies outside the volume.
    pub fn label(&self) -> Result<Option<Vec<u8>>> {
        Ok(self
            .root()?
            .into_iter()
            .find(|e| e.attr & ATTR_VOLUME != 0)
            .map(|e| e.name))
    }

    /// The entries of the directory at `dir`, `.` and `..` left out.
    ///
    /// # Errors
    ///
    /// The path does not exist or is a file, or a chain is broken.
    pub fn list(&self, dir: &str) -> Result<Vec<Entry>> {
        let entries = match self.find_dir(dir)? {
            None => self.root()?,
            Some(e) => {
                let mut raw = Vec::new();
                for c in self.chain(e.cluster)? {
                    raw.extend_from_slice(&self.cluster_data(c, self.cluster_bytes())?);
                }
                self.entries_of(&raw)
            }
        };
        Ok(entries
            .into_iter()
            .filter(|e| e.name != b"." && e.name != b"..")
            .collect())
    }

    fn components(path: &str) -> Result<Vec<Vec<u8>>> {
        let b = path.as_bytes();
        let mut parts: Vec<Vec<u8>> = vec![Vec::new()];
        let mut i = 0;
        while i < b.len() {
            let escape = b[i] == b'\\'
                && b.get(i + 1) == Some(&b'x')
                && path
                    .get(i + 2..i + 4)
                    .is_some_and(|h| u8::from_str_radix(h, 16).is_ok());
            if escape {
                let v = u8::from_str_radix(&path[i + 2..i + 4], 16).unwrap_or(0);
                if let Some(p) = parts.last_mut() {
                    p.push(v);
                }
                i += 4;
            } else if b[i] == b'/' || b[i] == b'\\' {
                parts.push(Vec::new());
                i += 1;
            } else {
                if let Some(p) = parts.last_mut() {
                    p.push(b[i]);
                }
                i += 1;
            }
        }
        Ok(parts
            .into_iter()
            .filter(|c| !c.is_empty() && c != b".")
            .collect())
    }

    fn find_dir(&self, path: &str) -> Result<Option<Entry>> {
        let mut at: Option<Entry> = None;
        for part in Self::components(path)? {
            let entries = match &at {
                None => self.root()?,
                Some(e) => {
                    let mut raw = Vec::new();
                    for c in self.chain(e.cluster)? {
                        raw.extend_from_slice(&self.cluster_data(c, self.cluster_bytes())?);
                    }
                    self.entries_of(&raw)
                }
            };
            let found = entries
                .into_iter()
                .find(|e| e.attr & ATTR_VOLUME == 0 && e.name.eq_ignore_ascii_case(&part))
                .ok_or_else(|| Error::NotFound(display(&part)))?;
            if !found.is_dir() {
                return Err(Error::NotADirectory(display(&part)));
            }
            at = Some(found);
        }
        Ok(at)
    }

    /// Find a file or directory by path (`/` or `\` separated, ASCII case
    /// insensitive, `\xNN` for raw bytes).
    ///
    /// # Errors
    ///
    /// A component does not exist or is not a directory.
    pub fn find(&self, path: &str) -> Result<Entry> {
        let mut parts = Self::components(path)?;
        let last = parts
            .pop()
            .ok_or_else(|| Error::IsADirectory("/".to_string()))?;
        let parent = parts
            .iter()
            .map(|p| display(p))
            .collect::<Vec<_>>()
            .join("/");
        self.list(&parent)?
            .into_iter()
            .find(|e| e.attr & ATTR_VOLUME == 0 && e.name.eq_ignore_ascii_case(&last))
            .ok_or_else(|| Error::NotFound(display(&last)))
    }

    /// Read a file by path.
    ///
    /// # Errors
    ///
    /// The path does not exist, names a directory, or the chain is broken.
    pub fn read(&self, path: &str) -> Result<Vec<u8>> {
        let e = self.find(path)?;
        if e.is_dir() {
            return Err(Error::IsADirectory(path.to_string()));
        }
        self.read_entry(&e)
    }

    /// Read the bytes of a file entry.
    ///
    /// # Errors
    ///
    /// The size exceeds the volume's data capacity, a sector is unreadable,
    /// or the cluster chain is broken or shorter than the size.
    pub fn read_entry(&self, e: &Entry) -> Result<Vec<u8>> {
        let size = e.size as usize;
        let cluster_bytes = self.cluster_bytes();
        if size.div_ceil(cluster_bytes) > self.bpb.clusters() {
            return Err(Error::BadChain(format!(
                "{} exceeds volume data capacity",
                e.display_name()
            )));
        }
        let mut out = Vec::new();
        if size == 0 {
            return Ok(out);
        }
        for c in self.chain(e.cluster)? {
            let take = (size - out.len()).min(cluster_bytes);
            out.extend_from_slice(&self.cluster_data(c, take)?[..take]);
            if out.len() == size {
                break;
            }
        }
        if out.len() < size {
            return Err(Error::BadChain(format!(
                "{} has {} bytes of clusters for {size}",
                e.display_name(),
                out.len()
            )));
        }
        Ok(out)
    }
}
