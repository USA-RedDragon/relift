//! A read-only FAT12 and FAT16 reader for PC-98 volumes: root directory and
//! subdirectories, 8.3 names (long name entries are skipped), file extraction
//! by path and cluster chain checks.

use std::collections::HashSet;

use relift_diskimg::FloppyGeometry;

use crate::boot::Bpb;
use crate::error::{Error, Result};
use crate::source::Source;

const ATTR_LABEL: u8 = 0x08;
const ATTR_DIR: u8 = 0x10;
const ATTR_LONG_NAME: u8 = 0x0F;

/// The FAT variant, told by the cluster count.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum FatKind {
    /// 12-bit entries, under 4085 clusters.
    Fat12,
    /// 16-bit entries, under 65525 clusters.
    Fat16,
}

impl FatKind {
    /// A short name.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            FatKind::Fat12 => "FAT12",
            FatKind::Fat16 => "FAT16",
        }
    }
}

/// The BPB of a floppy without a valid one, from the geometry.
///
/// Known: 77 cylinders of 8 sectors of 1024 bytes (NEC 2HD, media `FE`), and
/// 80 cylinders of 8 or 9 sectors of 512 bytes (2DD 640K and 720K) and of 18
/// sectors (1.44M).
#[must_use]
pub fn known_bpb(g: &FloppyGeometry) -> Option<Bpb> {
    let (spc, root, total, media, spf) =
        match (g.cylinders, g.heads, g.sectors_per_track, g.sector_size) {
            (77, 2, 8, 1024) => (1, 192, 1232, 0xFE, 2),
            (80, 2, 8, 512) => (2, 112, 1280, 0xFB, 2),
            (80, 2, 9, 512) => (2, 112, 1440, 0xF9, 3),
            (80, 2, 18, 512) => (1, 224, 2880, 0xF0, 9),
            _ => return None,
        };
    Some(Bpb {
        bytes_per_sector: g.sector_size,
        sectors_per_cluster: spc,
        reserved_sectors: 1,
        fats: 2,
        root_entries: root,
        total_sectors: total,
        media,
        sectors_per_fat: spf,
        sectors_per_track: u16::from(g.sectors_per_track),
        heads: u16::from(g.heads),
        hidden_sectors: 0,
    })
}

/// A directory entry: 32 bytes of an 8.3 directory.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct DirEntry {
    /// The 8 name bytes, space padded, a leading 0x05 already turned into 0xE5.
    pub name: [u8; 8],
    /// The 3 extension bytes, space padded.
    pub ext: [u8; 3],
    /// Attribute byte: 1 read-only, 2 hidden, 4 system, 8 label, 0x10 directory, 0x20 archive.
    pub attr: u8,
    /// Time of the last write: hour 5 bits, minute 6 bits, second/2 5 bits.
    pub time: u16,
    /// Date of the last write: year-1980 7 bits, month 4 bits, day 5 bits.
    pub date: u16,
    /// First cluster, 0 for an empty file or the root as `..`.
    pub cluster: u16,
    /// Size in bytes, 0 for a directory.
    pub size: u32,
}

impl DirEntry {
    fn parse(e: &[u8]) -> Self {
        let mut name = [0u8; 8];
        name.copy_from_slice(&e[0..8]);
        if name[0] == 0x05 {
            name[0] = 0xE5;
        }
        let mut ext = [0u8; 3];
        ext.copy_from_slice(&e[8..11]);
        Self {
            name,
            ext,
            attr: e[11],
            time: u16::from_le_bytes([e[22], e[23]]),
            date: u16::from_le_bytes([e[24], e[25]]),
            cluster: u16::from_le_bytes([e[26], e[27]]),
            size: u32::from_le_bytes([e[28], e[29], e[30], e[31]]),
        }
    }

    /// Whether the entry is a directory.
    #[must_use]
    pub fn is_dir(&self) -> bool {
        self.attr & ATTR_DIR != 0
    }

    /// Whether the entry is `.` or `..`.
    #[must_use]
    pub fn is_dot(&self) -> bool {
        self.name[0] == b'.'
            && (self.name[1..].iter().all(|&b| b == b' ')
                || (self.name[1] == b'.' && self.name[2..].iter().all(|&b| b == b' ')))
    }

    /// The name as `NAME.EXT`: ASCII as is, other bytes as `\xNN` so it can
    /// be typed back as a path.
    #[must_use]
    pub fn display_name(&self) -> String {
        fn part(b: &[u8], out: &mut String) {
            let end = b.iter().rposition(|&c| c != b' ').map_or(0, |i| i + 1);
            for &c in &b[..end] {
                if (0x21..0x7F).contains(&c) && c != b'\\' {
                    out.push(char::from(c));
                } else {
                    out.push_str(&format!("\\x{c:02X}"));
                }
            }
        }
        let mut s = String::new();
        part(&self.name, &mut s);
        if self.ext.iter().any(|&c| c != b' ') {
            s.push('.');
            part(&self.ext, &mut s);
        }
        s
    }

    /// The date as year, month, day, `None` when it is 0.
    #[must_use]
    pub fn ymd(&self) -> Option<(u16, u8, u8)> {
        (self.date != 0).then(|| {
            (
                1980 + (self.date >> 9),
                ((self.date >> 5) & 0xF) as u8,
                (self.date & 0x1F) as u8,
            )
        })
    }

    /// The time as hour, minute, second.
    #[must_use]
    pub fn hms(&self) -> (u8, u8, u8) {
        (
            (self.time >> 11) as u8,
            ((self.time >> 5) & 0x3F) as u8,
            ((self.time & 0x1F) * 2) as u8,
        )
    }
}

fn component_name(c: &str) -> Result<([u8; 8], [u8; 3])> {
    let bad = || Error::BadPath(c.to_owned());
    let mut raw = Vec::new();
    let bytes = c.as_bytes();
    let mut i = 0;
    while i < bytes.len() {
        if bytes[i] == b'\\' && bytes.get(i + 1) == Some(&b'x') && i + 4 <= bytes.len() {
            let h = std::str::from_utf8(&bytes[i + 2..i + 4]).map_err(|_| bad())?;
            raw.push(u8::from_str_radix(h, 16).map_err(|_| bad())?);
            i += 4;
        } else {
            raw.push(bytes[i].to_ascii_uppercase());
            i += 1;
        }
    }
    let mut name = [b' '; 8];
    let mut ext = [b' '; 3];
    if raw == b".." || raw == b"." {
        name[..raw.len()].copy_from_slice(&raw);
        return Ok((name, ext));
    }
    let (n, e) = match raw.iter().rposition(|&b| b == b'.') {
        Some(p) => (&raw[..p], &raw[p + 1..]),
        None => (&raw[..], &raw[..0]),
    };
    if n.is_empty() || n.len() > 8 || e.len() > 3 || n.contains(&b'.') || raw.contains(&b'/') {
        return Err(bad());
    }
    name[..n.len()].copy_from_slice(n);
    ext[..e.len()].copy_from_slice(e);
    Ok((name, ext))
}

/// An open volume.
#[derive(Debug)]
pub struct Fat<'a> {
    src: &'a dyn Source,
    base: u64,
    bpb: Bpb,
    kind: FatKind,
    clusters: u32,
    fat: Vec<u8>,
    fallback: bool,
}

impl std::fmt::Debug for dyn Source + '_ {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str("Source")
    }
}

impl<'a> Fat<'a> {
    /// Opens the volume whose boot sector is at byte `base` of `src`. When the
    /// boot sector has no valid BPB, `fallback` gives the one to use, as for
    /// the old NEC 2HD floppies; the media byte then comes from the FAT.
    ///
    /// # Errors
    ///
    /// [`Error::BadBpb`] when neither BPB fits the data, [`Error::Truncated`]
    /// when the FAT or the volume is not in the source.
    pub fn open(src: &'a dyn Source, base: u64, fallback: Option<Bpb>) -> Result<Self> {
        let boot = src.bytes(base, 64, "boot sector")?;
        let (mut bpb, used_fallback) = match Bpb::parse(&boot) {
            Ok(b) if Self::fits(src, base, &b) => (b, false),
            first => match fallback {
                Some(b) => (b, true),
                None => {
                    return Err(match first {
                        Ok(_) => Error::BadBpb("volume does not fit the FAT or the disk"),
                        Err(e) => e,
                    });
                }
            },
        };
        let bps = u64::from(bpb.bytes_per_sector);
        let fat_bytes = u64::from(bpb.sectors_per_fat) * bps;
        let fat_at = base + u64::from(bpb.reserved_sectors) * bps;
        let fat = src.bytes(fat_at, usize::try_from(fat_bytes).unwrap_or(0), "FAT")?;
        if used_fallback {
            if fat.first().is_none_or(|&m| m < 0xF0) {
                return Err(Error::BadBpb("no media byte at the start of the FAT"));
            }
            bpb.media = fat[0];
        }
        if !Self::fits(src, base, &bpb) {
            return Err(Error::BadBpb("volume does not fit the FAT or the disk"));
        }
        let clusters = bpb.clusters();
        let kind = if clusters < 4085 {
            FatKind::Fat12
        } else if clusters < 65525 {
            FatKind::Fat16
        } else {
            return Err(Error::BadBpb("too many clusters for FAT16"));
        };
        Ok(Self {
            src,
            base,
            bpb,
            kind,
            clusters,
            fat,
            fallback: used_fallback,
        })
    }

    fn fits(src: &dyn Source, base: u64, b: &Bpb) -> bool {
        let bps = u64::from(b.bytes_per_sector);
        let limit = src.sectors().saturating_mul(src.sector_size() as u64);
        let clusters = b.clusters();
        let need = if clusters < 4085 {
            (u64::from(clusters) + 2).div_ceil(2) * 3
        } else {
            (u64::from(clusters) + 2) * 2
        };
        b.data_start() < b.total_sectors
            && clusters > 0
            && u64::from(b.sectors_per_fat) * bps >= need
            && base + u64::from(b.total_sectors) * bps <= limit
    }

    /// The BPB in use.
    #[must_use]
    pub fn bpb(&self) -> &Bpb {
        &self.bpb
    }

    /// The FAT variant.
    #[must_use]
    pub fn kind(&self) -> FatKind {
        self.kind
    }

    /// Whether the BPB came from the geometry, not from the boot sector.
    #[must_use]
    pub fn used_fallback(&self) -> bool {
        self.fallback
    }

    /// Data clusters of the volume.
    #[must_use]
    pub fn clusters(&self) -> u32 {
        self.clusters
    }

    /// The FAT entry of `cluster`.
    ///
    /// # Errors
    ///
    /// [`Error::ChainOutOfRange`] when the cluster is not 2 to clusters + 1.
    pub fn entry(&self, cluster: u32) -> Result<u32> {
        if cluster < 2 || cluster > self.clusters + 1 {
            return Err(Error::ChainOutOfRange { cluster });
        }
        let c = cluster as usize;
        let v = match self.kind {
            FatKind::Fat12 => {
                let at = c + c / 2;
                let w = self
                    .fat
                    .get(at..at + 2)
                    .ok_or(Error::ChainOutOfRange { cluster })?;
                let w = u32::from(u16::from_le_bytes([w[0], w[1]]));
                if c & 1 == 1 { w >> 4 } else { w & 0xFFF }
            }
            FatKind::Fat16 => {
                let w = self
                    .fat
                    .get(c * 2..c * 2 + 2)
                    .ok_or(Error::ChainOutOfRange { cluster })?;
                u32::from(u16::from_le_bytes([w[0], w[1]]))
            }
        };
        Ok(v)
    }

    /// The clusters of the chain that starts at `start`.
    ///
    /// # Errors
    ///
    /// A loop, a cluster outside the data area, a free cluster or a bad
    /// cluster inside the chain.
    pub fn chain(&self, start: u32) -> Result<Vec<u32>> {
        let (bad, eoc) = match self.kind {
            FatKind::Fat12 => (0xFF7, 0xFF8),
            FatKind::Fat16 => (0xFFF7, 0xFFF8),
        };
        let mut seen = vec![false; self.clusters as usize + 2];
        let mut out = Vec::new();
        let mut c = start;
        loop {
            if c < 2 || c > self.clusters + 1 {
                return Err(Error::ChainOutOfRange { cluster: c });
            }
            if std::mem::replace(&mut seen[c as usize], true) {
                return Err(Error::ChainLoop { cluster: c });
            }
            out.push(c);
            let next = self.entry(c)?;
            if next == 0 {
                return Err(Error::ChainFree { cluster: c });
            }
            if next == bad {
                return Err(Error::ChainBad { cluster: c });
            }
            if next >= eoc {
                return Ok(out);
            }
            c = next;
        }
    }

    fn sector_offset(&self, sector: u32) -> u64 {
        self.base + u64::from(sector) * u64::from(self.bpb.bytes_per_sector)
    }

    fn read_chain(&self, start: u32) -> Result<Vec<u8>> {
        let chain = self.chain(start)?;
        let cb = self.bpb.cluster_bytes() as usize;
        let mut out = Vec::with_capacity(chain.len() * cb);
        for c in chain {
            let sector = self.bpb.data_start() + (c - 2) * u32::from(self.bpb.sectors_per_cluster);
            out.extend(self.src.bytes(self.sector_offset(sector), cb, "cluster")?);
        }
        Ok(out)
    }

    fn parse_dir(bytes: &[u8]) -> Vec<DirEntry> {
        let mut out = Vec::new();
        for e in bytes.as_chunks::<32>().0 {
            match e[0] {
                0x00 => break,
                0xE5 => continue,
                _ => {}
            }
            if e[11] & 0x3F == ATTR_LONG_NAME || e[11] & ATTR_LABEL != 0 {
                continue;
            }
            out.push(DirEntry::parse(e));
        }
        out
    }

    fn root_bytes(&self) -> Result<Vec<u8>> {
        let len = self.bpb.root_sectors() as usize * self.bpb.bytes_per_sector as usize;
        self.src.bytes(
            self.sector_offset(self.bpb.root_start()),
            len,
            "root directory",
        )
    }

    /// The volume label entry of the root directory, when there is one.
    ///
    /// # Errors
    ///
    /// [`Error::Truncated`] when the root directory is not in the source.
    pub fn volume_label(&self) -> Result<Option<String>> {
        for e in self.root_bytes()?.as_chunks::<32>().0 {
            match e[0] {
                0x00 => break,
                0xE5 => continue,
                _ => {}
            }
            if e[11] != ATTR_LONG_NAME && e[11] & ATTR_LABEL != 0 {
                let s: String = e[0..11]
                    .iter()
                    .map(|&b| {
                        if (0x20..0x7F).contains(&b) {
                            char::from(b)
                        } else {
                            '?'
                        }
                    })
                    .collect();
                return Ok(Some(s.trim_end().to_owned()));
            }
        }
        Ok(None)
    }

    /// The entries of the root directory.
    ///
    /// # Errors
    ///
    /// [`Error::Truncated`] when the root directory is not in the source.
    pub fn root(&self) -> Result<Vec<DirEntry>> {
        Ok(Self::parse_dir(&self.root_bytes()?))
    }

    /// The entries of a directory.
    ///
    /// # Errors
    ///
    /// A bad chain, or [`Error::Truncated`].
    pub fn dir_of(&self, e: &DirEntry) -> Result<Vec<DirEntry>> {
        if e.cluster == 0 {
            return self.root();
        }
        Ok(Self::parse_dir(&self.read_chain(u32::from(e.cluster))?))
    }

    fn lookup(&self, path: &str) -> Result<Option<DirEntry>> {
        let mut at: Option<DirEntry> = None;
        let mut walked = String::new();
        for comp in path
            .split(['/', '\\'])
            .filter(|c| !c.is_empty() && *c != ".")
        {
            let entries = match &at {
                None => self.root()?,
                Some(e) if e.is_dir() => self.dir_of(e)?,
                Some(_) => {
                    return Err(Error::WrongKind {
                        path: walked,
                        wanted_dir: true,
                    });
                }
            };
            let (name, ext) = component_name(comp)?;
            walked.push('/');
            walked.push_str(comp);
            let found = entries
                .into_iter()
                .find(|e| e.name == name && e.ext == ext)
                .ok_or_else(|| Error::NotFound(walked.clone()))?;
            at = Some(found);
        }
        Ok(at)
    }

    /// The entry at `path`, `/` or empty being the root, which has none.
    ///
    /// # Errors
    ///
    /// [`Error::NotFound`], [`Error::BadPath`], [`Error::WrongKind`] or a chain error.
    pub fn stat(&self, path: &str) -> Result<Option<DirEntry>> {
        self.lookup(path)
    }

    /// The entries of the directory at `path`.
    ///
    /// # Errors
    ///
    /// As [`Fat::stat`], and [`Error::WrongKind`] for a file.
    pub fn read_dir(&self, path: &str) -> Result<Vec<DirEntry>> {
        match self.lookup(path)? {
            None => self.root(),
            Some(e) if e.is_dir() => self.dir_of(&e),
            Some(_) => Err(Error::WrongKind {
                path: path.to_owned(),
                wanted_dir: true,
            }),
        }
    }

    /// The bytes of the file at `path`.
    ///
    /// # Errors
    ///
    /// As [`Fat::stat`], [`Error::WrongKind`] for a directory and
    /// [`Error::ChainShort`] when the chain holds fewer bytes than the size.
    pub fn read_file(&self, path: &str) -> Result<Vec<u8>> {
        let e = self.lookup(path)?.ok_or_else(|| Error::WrongKind {
            path: path.to_owned(),
            wanted_dir: false,
        })?;
        if e.is_dir() {
            return Err(Error::WrongKind {
                path: path.to_owned(),
                wanted_dir: false,
            });
        }
        if e.size == 0 {
            return Ok(Vec::new());
        }
        let mut data = self.read_chain(u32::from(e.cluster))?;
        if (data.len() as u64) < u64::from(e.size) {
            return Err(Error::ChainShort {
                size: e.size,
                chain: data.len() as u64,
            });
        }
        data.truncate(e.size as usize);
        Ok(data)
    }

    /// Every file and directory under the root with its path, a directory
    /// before its content, each directory visited once.
    ///
    /// # Errors
    ///
    /// A bad chain or [`Error::Truncated`].
    pub fn walk(&self) -> Result<Vec<(String, DirEntry)>> {
        let mut out = Vec::new();
        let mut seen = HashSet::new();
        self.walk_into(self.root()?, "", &mut seen, &mut out, 0)?;
        Ok(out)
    }

    fn walk_into(
        &self,
        entries: Vec<DirEntry>,
        prefix: &str,
        seen: &mut HashSet<u16>,
        out: &mut Vec<(String, DirEntry)>,
        depth: usize,
    ) -> Result<()> {
        for e in entries {
            if e.is_dot() {
                continue;
            }
            let path = format!("{prefix}/{}", e.display_name());
            out.push((path.clone(), e.clone()));
            if e.is_dir() && e.cluster != 0 && depth < 32 && seen.insert(e.cluster) {
                let sub = self.dir_of(&e)?;
                self.walk_into(sub, &path, seen, out, depth + 1)?;
            }
        }
        Ok(())
    }
}
