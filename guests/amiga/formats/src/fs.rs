//! The Old and Fast File Systems (OFS and FFS) of AmigaDOS: the root
//! block, directory hash tables with their chains, file header and
//! extension blocks, OFS data blocks with their headers, bare FFS data
//! blocks, the bitmap, hard and soft links. Directory cache blocks are not
//! needed for reading and are ignored. Source: the ADF FAQ, sections 4
//! and 5.

use std::collections::BTreeSet;

use crate::be::{bstr, sum_skipping, u32_at};
use crate::bootblock::DosType;
use crate::error::{Error, Result};

/// The primary type of headers, the root and directories.
pub const T_HEADER: u32 = 2;
/// The primary type of OFS data blocks.
pub const T_DATA: u32 = 8;
/// The primary type of file extension blocks.
pub const T_LIST: u32 = 16;
/// The secondary type of the root block.
pub const ST_ROOT: i32 = 1;
/// The secondary type of a directory.
pub const ST_USERDIR: i32 = 2;
/// The secondary type of a soft link.
pub const ST_SOFTLINK: i32 = 3;
/// The secondary type of a hard link to a directory.
pub const ST_LINKDIR: i32 = 4;
/// The secondary type of a file.
pub const ST_FILE: i32 = -3;
/// The secondary type of a hard link to a file.
pub const ST_LINKFILE: i32 = -4;
/// The longest name.
pub const MAX_NAME: usize = 30;
/// The longest comment.
pub const MAX_COMMENT: usize = 79;
/// Boot blocks reserved at the start of a volume.
pub const RESERVED: u32 = 2;

/// The hash slots of a header block of `bsize` bytes.
#[must_use]
pub fn ht_size(bsize: usize) -> usize {
    bsize / 4 - 56
}

/// The upper case AmigaDOS uses for hashing and comparing names;
/// international mode also folds Latin-1 letters.
#[must_use]
pub fn upper(c: u8, intl: bool) -> u8 {
    if c.is_ascii_lowercase() || (intl && (224..=254).contains(&c) && c != 247) {
        c - 32
    } else {
        c
    }
}

/// The hash slot of `name` in a table of `size` slots.
#[must_use]
pub fn hash(name: &[u8], intl: bool, size: usize) -> usize {
    let mut h = name.len() as u32;
    for &c in name {
        h = (h.wrapping_mul(13).wrapping_add(u32::from(upper(c, intl)))) & 0x7FF;
    }
    h as usize % size
}

/// The root block number of a volume of `blocks` blocks.
#[must_use]
pub fn root_block(blocks: u64) -> u32 {
    ((blocks - 1 + u64::from(RESERVED)) / 2) as u32
}

/// Latin-1 bytes as a string.
#[must_use]
pub fn latin1(b: &[u8]) -> String {
    b.iter().map(|&c| char::from(c)).collect()
}

/// An AmigaDOS date: days since 1 January 1978, minutes past midnight and
/// ticks (1/50 s) of the minute.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Hash)]
pub struct Date {
    /// Days since 1 January 1978.
    pub days: u32,
    /// Minutes past midnight.
    pub mins: u32,
    /// Fiftieths of a second into the minute.
    pub ticks: u32,
}

impl Date {
    fn at(b: &[u8], off: usize) -> Date {
        Date {
            days: u32_at(b, off),
            mins: u32_at(b, off + 4),
            ticks: u32_at(b, off + 8),
        }
    }

    /// The date as `YYYY-MM-DD HH:MM:SS`.
    #[must_use]
    pub fn iso(&self) -> String {
        let z = i64::from(self.days) + 2922 + 719_468;
        let era = z.div_euclid(146_097);
        let doe = z - era * 146_097;
        let yoe = (doe - doe / 1460 + doe / 36_524 - doe / 146_096) / 365;
        let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
        let mp = (5 * doy + 2) / 153;
        let d = doy - (153 * mp + 2) / 5 + 1;
        let m = if mp < 10 { mp + 3 } else { mp - 9 };
        let y = yoe + era * 400 + i64::from(m <= 2);
        format!(
            "{y:04}-{m:02}-{d:02} {:02}:{:02}:{:02}",
            self.mins / 60,
            self.mins % 60,
            self.ticks / 50
        )
    }
}

/// What a directory entry is.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum EntryKind {
    /// A file.
    File,
    /// A directory.
    Dir,
    /// A soft link and the path it names.
    SoftLink(String),
    /// A hard link to a file, and the header block of the file.
    HardLinkFile(u32),
    /// A hard link to a directory, and the directory's header block.
    HardLinkDir(u32),
}

/// One directory entry.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Entry {
    /// The name.
    pub name: String,
    /// Its header block.
    pub block: u32,
    /// What it is.
    pub kind: EntryKind,
    /// The byte size (files).
    pub size: u32,
    /// The protection bits.
    pub protect: u32,
    /// The comment.
    pub comment: String,
    /// The modification date.
    pub date: Date,
}

/// A mounted OFS or FFS volume over its blocks.
#[derive(Clone, Debug)]
pub struct Volume<'a> {
    data: &'a [u8],
    /// Bytes per block.
    pub bsize: usize,
    /// Blocks in the volume.
    pub blocks: u64,
    /// The root block number.
    pub root: u32,
    /// The filesystem.
    pub dos: DosType,
    /// The volume name.
    pub name: String,
    /// When the volume was formatted.
    pub created: Date,
    /// When the volume was last changed.
    pub altered: Date,
    /// Whether the root says the bitmap is valid.
    pub bitmap_valid: bool,
}

impl<'a> Volume<'a> {
    /// Mount the volume in `data` (a whole floppy or partition, block 0 the
    /// bootblock) with blocks of `bsize` bytes. The DOS type comes from
    /// block 0.
    pub fn mount(data: &'a [u8], bsize: usize) -> Result<Volume<'a>> {
        if data.is_empty() {
            return Err(Error::Empty);
        }
        if bsize < 512 || !bsize.is_power_of_two() {
            return Err(Error::Unsupported(format!("block size {bsize}")));
        }
        let dos = DosType::from_longword(u32_at(data, 0))
            .ok_or(Error::NotThisFormat("block 0 does not start with DOS"))?;
        if dos.long_names() {
            return Err(Error::Unsupported(format!(
                "the long-name filesystem {}",
                dos.name()
            )));
        }
        let blocks = (data.len() / bsize) as u64;
        if blocks < 4 {
            return Err(Error::Malformed(format!("{blocks} blocks is too small")));
        }
        let mut v = Volume {
            data,
            bsize,
            blocks,
            root: root_block(blocks),
            dos,
            name: String::new(),
            created: Date::default(),
            altered: Date::default(),
            bitmap_valid: false,
        };
        let r = v.header(v.root)?;
        if sec_type(r) != ST_ROOT {
            return Err(Error::Malformed(format!(
                "block {} is not a root block (secondary type {})",
                v.root,
                sec_type(r)
            )));
        }
        let b = bsize;
        v.name = latin1(&bstr(r, b - 80, MAX_NAME));
        v.created = Date::at(r, b - 28);
        v.altered = Date::at(r, b - 40);
        v.bitmap_valid = u32_at(r, b - 200) == 0xFFFF_FFFF;
        Ok(v)
    }

    /// Block `n`.
    pub fn block(&self, n: u32) -> Result<&'a [u8]> {
        let s = n as usize * self.bsize;
        if u64::from(n) >= self.blocks {
            return Err(Error::BlockOutOfRange(u64::from(n)));
        }
        Ok(&self.data[s..s + self.bsize])
    }

    fn checked(&self, n: u32, ty: u32) -> Result<&'a [u8]> {
        let b = self.block(n)?;
        if u32_at(b, 0) != ty {
            return Err(Error::Malformed(format!(
                "block {n} has type {} where {ty} was expected",
                u32_at(b, 0)
            )));
        }
        if sum_skipping(b, usize::MAX) != 0 {
            return Err(Error::Malformed(format!("block {n} has a bad checksum")));
        }
        Ok(b)
    }

    fn header(&self, n: u32) -> Result<&'a [u8]> {
        self.checked(n, T_HEADER)
    }

    fn entry(&self, n: u32) -> Result<Entry> {
        let h = self.header(n)?;
        let b = self.bsize;
        let st = sec_type(h);
        let kind = match st {
            ST_FILE => EntryKind::File,
            ST_USERDIR => EntryKind::Dir,
            ST_SOFTLINK => {
                let t = &h[24..b - 200];
                let end = t.iter().position(|&c| c == 0).unwrap_or(t.len());
                EntryKind::SoftLink(latin1(&t[..end]))
            }
            ST_LINKFILE => EntryKind::HardLinkFile(u32_at(h, b - 44)),
            ST_LINKDIR => EntryKind::HardLinkDir(u32_at(h, b - 44)),
            other => {
                return Err(Error::Malformed(format!(
                    "block {n} has secondary type {other}"
                )));
            }
        };
        Ok(Entry {
            name: latin1(&bstr(h, b - 80, MAX_NAME)),
            block: n,
            kind,
            size: if st == ST_FILE { u32_at(h, b - 188) } else { 0 },
            protect: u32_at(h, b - 192),
            comment: latin1(&bstr(h, b - 184, MAX_COMMENT)),
            date: Date::at(h, b - 92),
        })
    }

    /// The entries of the directory (or root) whose header is block
    /// `dir`, in hash-slot then chain order.
    pub fn list(&self, dir: u32) -> Result<Vec<Entry>> {
        let h = self.header(dir)?;
        let st = sec_type(h);
        if st != ST_ROOT && st != ST_USERDIR {
            return Err(Error::Malformed(format!("block {dir} is not a directory")));
        }
        let mut out = Vec::new();
        let mut seen = BTreeSet::new();
        for slot in 0..ht_size(self.bsize) {
            let mut n = u32_at(h, 24 + slot * 4);
            while n != 0 {
                if !seen.insert(n) {
                    return Err(Error::Malformed(format!(
                        "the hash chain of directory {dir} loops at block {n}"
                    )));
                }
                let e = self.entry(n)?;
                n = u32_at(self.block(n)?, self.bsize - 16);
                out.push(e);
            }
        }
        Ok(out)
    }

    /// The entry at `path` (`/`-separated, case folded as AmigaDOS does,
    /// relative to the root; a leading `name:` volume part is skipped).
    pub fn lookup(&self, path: &str) -> Result<Entry> {
        let p = path.split_once(':').map_or(path, |(_, rest)| rest);
        let intl = self.dos.intl();
        let mut dir = self.root;
        let mut cur: Option<Entry> = None;
        for part in p.split('/').filter(|s| !s.is_empty()) {
            let want: Vec<u8> = part.chars().map(|c| c as u32 as u8).collect();
            let h = self.header(dir)?;
            let mut n = u32_at(h, 24 + hash(&want, intl, ht_size(self.bsize)) * 4);
            let mut found = None;
            let mut guard = 0u64;
            while n != 0 && guard <= self.blocks {
                let e = self.entry(n)?;
                let name: Vec<u8> = e.name.chars().map(|c| c as u32 as u8).collect();
                if name.len() == want.len()
                    && name
                        .iter()
                        .zip(&want)
                        .all(|(&a, &b)| upper(a, intl) == upper(b, intl))
                {
                    found = Some(e);
                    break;
                }
                n = u32_at(self.block(n)?, self.bsize - 16);
                guard += 1;
            }
            let e = found.ok_or_else(|| Error::NotFound(path.to_string()))?;
            dir = match e.kind {
                EntryKind::HardLinkDir(real) => real,
                _ => e.block,
            };
            cur = Some(e);
        }
        cur.ok_or_else(|| Error::NotFound(path.to_string()))
    }

    /// Every entry below the root as (path, entry), depth first, sorted
    /// by name within a directory.
    pub fn walk(&self) -> Result<Vec<(String, Entry)>> {
        let mut out = Vec::new();
        let mut seen = BTreeSet::new();
        self.walk_into(self.root, "", &mut seen, &mut out)?;
        Ok(out)
    }

    fn walk_into(
        &self,
        dir: u32,
        prefix: &str,
        seen: &mut BTreeSet<u32>,
        out: &mut Vec<(String, Entry)>,
    ) -> Result<()> {
        if !seen.insert(dir) {
            return Ok(());
        }
        let mut es = self.list(dir)?;
        es.sort_by(|a, b| a.name.cmp(&b.name));
        for e in es {
            let path = format!("{prefix}{}", e.name);
            let sub = (e.kind == EntryKind::Dir).then_some(e.block);
            out.push((path.clone(), e));
            if let Some(b) = sub {
                self.walk_into(b, &format!("{path}/"), seen, out)?;
            }
        }
        Ok(())
    }

    /// The data block numbers of the file whose header is `n`, in order.
    pub fn file_blocks(&self, n: u32) -> Result<Vec<u32>> {
        let ht = ht_size(self.bsize);
        let mut out = Vec::new();
        let mut cur = self.header(n)?;
        let mut seen = BTreeSet::from([n]);
        loop {
            let count = (u32_at(cur, 8) as usize).min(ht);
            for i in 0..count {
                out.push(u32_at(cur, 24 + (ht - 1 - i) * 4));
            }
            let next = u32_at(cur, self.bsize - 8);
            if next == 0 {
                break;
            }
            if !seen.insert(next) {
                return Err(Error::Malformed(format!(
                    "the extension chain of file {n} loops"
                )));
            }
            cur = self.checked(next, T_LIST)?;
        }
        Ok(out)
    }

    /// The contents of the file `e` (a hard link is followed).
    pub fn read(&self, e: &Entry) -> Result<Vec<u8>> {
        let (n, size) = match e.kind {
            EntryKind::File => (e.block, e.size),
            EntryKind::HardLinkFile(real) => {
                let r = self.entry(real)?;
                (real, r.size)
            }
            _ => return Err(Error::Malformed(format!("{} is not a file", e.name))),
        };
        let size = size as usize;
        let mut out = Vec::with_capacity(size);
        for (i, d) in self.file_blocks(n)?.into_iter().enumerate() {
            if out.len() >= size {
                break;
            }
            if self.dos.ffs() {
                let b = self.block(d)?;
                let take = (size - out.len()).min(self.bsize);
                out.extend_from_slice(&b[..take]);
            } else {
                let b = self.checked(d, T_DATA)?;
                if u32_at(b, 4) != n || u32_at(b, 8) as usize != i + 1 {
                    return Err(Error::Malformed(format!(
                        "OFS data block {d} does not belong to file {n} at position {}",
                        i + 1
                    )));
                }
                let len = (u32_at(b, 12) as usize).min(self.bsize - 24);
                let take = len.min(size - out.len());
                out.extend_from_slice(&b[24..24 + take]);
            }
        }
        if out.len() != size {
            return Err(Error::Malformed(format!(
                "file {} has {} of its {size} bytes",
                e.name,
                out.len()
            )));
        }
        Ok(out)
    }

    /// The free blocks the bitmap records, or `None` when the bitmap is
    /// marked invalid or unreadable.
    #[must_use]
    pub fn free_blocks(&self) -> Option<u64> {
        if !self.bitmap_valid {
            return None;
        }
        let r = self.block(self.root).ok()?;
        let b = self.bsize;
        let mut pages: Vec<u32> = (0..25).map(|i| u32_at(r, b - 196 + i * 4)).collect();
        let mut ext = u32_at(r, b - 96);
        let mut guard = 0;
        while ext != 0 && guard < 1024 {
            let e = self.block(ext).ok()?;
            pages.extend((0..b / 4 - 1).map(|i| u32_at(e, i * 4)));
            ext = u32_at(e, b - 4);
            guard += 1;
        }
        let bits_per_page = (b / 4 - 1) * 32;
        let total = self.blocks - u64::from(RESERVED);
        let mut free = 0u64;
        for (p, &page) in pages.iter().take_while(|&&p| p != 0).enumerate() {
            let bm = self.block(page).ok()?;
            if sum_skipping(bm, usize::MAX) != 0 {
                return None;
            }
            for i in 0..bits_per_page {
                let k = (p * bits_per_page + i) as u64;
                if k >= total {
                    break;
                }
                let word = u32_at(bm, 4 + (i / 32) * 4);
                if word >> (i % 32) & 1 == 1 {
                    free += 1;
                }
            }
        }
        Some(free)
    }
}

fn sec_type(b: &[u8]) -> i32 {
    u32_at(b, b.len() - 4) as i32
}
