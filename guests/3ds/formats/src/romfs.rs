//! RomFS: an IVFC hash tree around a level 3 directory and file tree.
//!
//! A level 3 image is a 0x28-byte header of four table ranges, the
//! directory and file hash tables, the directory and file metadata tables
//! with UTF-16 names, and the file data. The 3DSX extended header embeds a
//! bare level 3; an NCCH embeds the whole IVFC image.

use std::collections::{HashMap, HashSet};

use sha2::{Digest, Sha256};

use crate::bytes::{align_up, slice, u32_at, u64_at, utf16};
use crate::error::{Error, Result};

const NONE: u32 = 0xFFFF_FFFF;
const MASTER_HASH_AT: u64 = 0x60;

/// What a tree entry is.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    /// A directory.
    Dir,
    /// A file with its data range inside the level 3 data area.
    File {
        /// Offset into the file data area.
        offset: u64,
        /// Size in bytes.
        size: u64,
    },
}

/// One entry of the tree.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Entry {
    /// The path from the root, `/`-separated, no leading slash.
    pub path: String,
    /// Directory or file.
    pub kind: Kind,
}

/// The four table ranges of the level 3 header.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Level3Header {
    /// Header length.
    pub header_len: u32,
    /// Directory hash table offset and length.
    pub dir_hash: (u32, u32),
    /// Directory metadata table offset and length.
    pub dir_meta: (u32, u32),
    /// File hash table offset and length.
    pub file_hash: (u32, u32),
    /// File metadata table offset and length.
    pub file_meta: (u32, u32),
    /// File data offset.
    pub data_offset: u32,
}

/// The IVFC header.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Ivfc {
    /// Master hash size.
    pub master_hash_size: u32,
    /// Logical offset, size and block size (log2) of levels 1 to 3.
    pub levels: [(u64, u64, u32); 3],
    /// Optional info size.
    pub optional_info_size: u32,
}

impl Ivfc {
    fn parse(bytes: &[u8]) -> Result<Self> {
        if slice(bytes, "IVFC magic", 0, 4)? != b"IVFC" {
            return Err(Error::BadMagic("IVFC"));
        }
        if u32_at(bytes, "IVFC header", 4)? != 0x10000 {
            return Err(Error::Unsupported("IVFC type is not 0x10000"));
        }
        let mut levels = [(0, 0, 0); 3];
        for (i, level) in levels.iter_mut().enumerate() {
            let at = 0xC + 0x18 * i as u64;
            *level = (
                u64_at(bytes, "IVFC level", at)?,
                u64_at(bytes, "IVFC level", at + 8)?,
                u32_at(bytes, "IVFC level", at + 16)?,
            );
        }
        Ok(Self {
            master_hash_size: u32_at(bytes, "IVFC header", 8)?,
            levels,
            optional_info_size: u32_at(bytes, "IVFC header", 0x58)?,
        })
    }

    fn level3_start(self) -> Result<u64> {
        let block_log2 = self.levels[2].2;
        if !(9..=24).contains(&block_log2) {
            return Err(Error::Malformed("IVFC level 3 block size is out of range"));
        }
        Ok(align_up(
            MASTER_HASH_AT + u64::from(self.master_hash_size),
            1 << block_log2,
        ))
    }
}

pub(crate) fn ivfc_checks(bytes: &[u8]) -> Result<Option<[bool; 3]>> {
    if !bytes.starts_with(b"IVFC") {
        return Ok(None);
    }
    let ivfc = Ivfc::parse(bytes)?;
    if ivfc.master_hash_size == 0 {
        return Ok(None);
    }
    let invalid = || Error::Malformed("IVFC checksum layout");
    let mut extents = [(0, 0, 0); 3];
    let mut next_logical = 0u64;
    for ((logical, size, exponent), extent) in ivfc.levels.into_iter().zip(&mut extents) {
        if size == 0 || logical != next_logical {
            return Err(invalid());
        }
        let block = 1u64.checked_shl(exponent).ok_or_else(invalid)?;
        let padded = size.checked_next_multiple_of(block).ok_or_else(invalid)?;
        next_logical = logical.checked_add(padded).ok_or_else(invalid)?;
        let block = usize::try_from(block).map_err(|_| invalid())?;
        *extent = (size, padded, block);
    }

    let mut data = [&[][..]; 3];
    let mut start = ivfc.level3_start()?;
    for i in [2, 0, 1] {
        let (_, padded, _) = extents[i];
        data[i] = slice(bytes, "IVFC level blocks", start, padded)?;
        start = start.checked_add(padded).ok_or_else(invalid)?;
    }
    let master = slice(
        bytes,
        "IVFC master checksum table",
        MASTER_HASH_AT,
        u64::from(ivfc.master_hash_size),
    )?;
    let hashes = [
        master,
        &data[0][..extents[0].0 as usize],
        &data[1][..extents[1].0 as usize],
    ];
    let mut matched = [true; 3];
    for i in 0..matched.len() {
        let block = extents[i].2;
        if (data[i].len() / block).checked_mul(32) != Some(hashes[i].len()) {
            return Err(invalid());
        }
    }
    for i in 0..matched.len() {
        for (block, stored) in data[i]
            .chunks_exact(extents[i].2)
            .zip(hashes[i].as_chunks::<32>().0)
        {
            matched[i] &= <[u8; 32]>::from(Sha256::digest(block)) == *stored;
        }
    }
    Ok(Some(matched))
}

/// A parsed RomFS.
#[derive(Clone, Debug)]
pub struct RomFs<'a> {
    level3: &'a [u8],
    ivfc: Option<Ivfc>,
    header: Level3Header,
}

/// The hash of a name under a parent offset.
pub fn path_hash(name_utf16: &[u8], parent: u32) -> u32 {
    let mut hash = parent ^ 123_456_789;
    for c in name_utf16.as_chunks::<2>().0 {
        hash = hash.rotate_right(5);
        hash ^= u32::from(u16::from_le_bytes([c[0], c[1]]));
    }
    hash
}

/// The bucket count the builder uses for `entries` entries.
pub fn bucket_count(entries: u32) -> u32 {
    let mut count = entries;
    if entries < 3 {
        count = 3;
    } else if entries < 19 {
        count |= 1;
    } else {
        while [2, 3, 5, 7, 11, 13, 17]
            .iter()
            .any(|p| count.is_multiple_of(*p))
        {
            count += 1;
        }
    }
    count
}

fn lookup_chains(buckets: &[u8], meta: &[u8], fixed: usize, label: &'static str) -> Result<()> {
    let invalid = || Error::Malformed(label);
    let (buckets, tail) = buckets.as_chunks::<4>();
    if buckets.is_empty() || !tail.is_empty() {
        return Err(invalid());
    }
    let count = u32::try_from(buckets.len()).map_err(|_| invalid())?;
    let mut records = HashMap::new();
    let mut at = 0usize;
    while at < meta.len() {
        let record = meta.get(at..).ok_or_else(invalid)?;
        let len =
            usize::try_from(u32_at(record, label, (fixed - 4) as u64)?).map_err(|_| invalid())?;
        let padded = len.checked_next_multiple_of(4).ok_or_else(invalid)?;
        let end = fixed.checked_add(padded).ok_or_else(invalid)?;
        if !len.is_multiple_of(2) || end > record.len() {
            return Err(invalid());
        }
        let parent = u32_at(record, label, 0)?;
        let next = u32_at(record, label, (fixed - 8) as u64)?;
        let slot = path_hash(&record[fixed..fixed + len], parent) % count;
        let offset = u32::try_from(at).map_err(|_| invalid())?;
        records.insert(offset, (slot, next));
        at += end;
    }
    for (slot, head) in buckets.iter().enumerate() {
        let mut at = u32::from_le_bytes(*head);
        while at != NONE {
            let (expected, next) = records.remove(&at).ok_or_else(invalid)?;
            if expected as usize != slot {
                return Err(invalid());
            }
            at = next;
        }
    }
    if fixed == 0x18 && meta.get(0x14..0x18) == Some(&[0; 4]) {
        records.remove(&0);
    }
    if !records.is_empty() {
        return Err(invalid());
    }
    Ok(())
}

impl<'a> RomFs<'a> {
    /// Parse an IVFC image, or a bare level 3 when there is no IVFC magic.
    ///
    /// # Errors
    ///
    /// A table or range outside the image, or an unsupported IVFC layout.
    pub fn parse(bytes: &'a [u8]) -> Result<Self> {
        if slice(bytes, "RomFS", 0, 4)? == b"IVFC" {
            Self::parse_ivfc(bytes)
        } else {
            Self::parse_level3(bytes)
        }
    }

    /// Parse an IVFC image.
    ///
    /// # Errors
    ///
    /// The header is inconsistent or the level 3 lies outside the image.
    pub fn parse_ivfc(bytes: &'a [u8]) -> Result<Self> {
        let ivfc = Ivfc::parse(bytes)?;
        let level3 = slice(
            bytes,
            "RomFS level 3",
            ivfc.level3_start()?,
            ivfc.levels[2].1,
        )?;
        let mut me = Self::parse_level3(level3)?;
        me.ivfc = Some(ivfc);
        Ok(me)
    }

    /// Parse a bare level 3 image.
    ///
    /// # Errors
    ///
    /// A table lies outside the image.
    pub fn parse_level3(level3: &'a [u8]) -> Result<Self> {
        let pair = |at: u64| -> Result<(u32, u32)> {
            Ok((
                u32_at(level3, "RomFS level 3 header", at)?,
                u32_at(level3, "RomFS level 3 header", at + 4)?,
            ))
        };
        let header = Level3Header {
            header_len: u32_at(level3, "RomFS level 3 header", 0)?,
            dir_hash: pair(4)?,
            dir_meta: pair(0xC)?,
            file_hash: pair(0x14)?,
            file_meta: pair(0x1C)?,
            data_offset: u32_at(level3, "RomFS level 3 header", 0x24)?,
        };
        if header.header_len < 0x28 {
            return Err(Error::Malformed(
                "RomFS level 3 header is shorter than 0x28",
            ));
        }
        for (what, (off, len)) in [
            ("RomFS directory hash table", header.dir_hash),
            ("RomFS directory table", header.dir_meta),
            ("RomFS file hash table", header.file_hash),
            ("RomFS file table", header.file_meta),
        ] {
            slice(level3, what, u64::from(off), u64::from(len))?;
        }
        if u64::from(header.data_offset) > level3.len() as u64 {
            return Err(Error::Range {
                what: "RomFS file data",
                offset: u64::from(header.data_offset),
                len: 0,
                file_len: level3.len(),
            });
        }
        Ok(RomFs {
            level3,
            ivfc: None,
            header,
        })
    }

    /// The level 3 image: what the console's RomFS archive serves.
    pub fn level3(&self) -> &'a [u8] {
        self.level3
    }

    /// The IVFC header, when the image had one.
    pub fn ivfc(&self) -> Option<&Ivfc> {
        self.ivfc.as_ref()
    }

    /// The level 3 header.
    pub fn header(&self) -> &Level3Header {
        &self.header
    }

    fn dir_meta(&self) -> Result<&'a [u8]> {
        let (offset, len) = self.header.dir_meta;
        slice(
            self.level3,
            "RomFS directory table",
            u64::from(offset),
            u64::from(len),
        )
    }

    fn file_meta(&self) -> Result<&'a [u8]> {
        let (offset, len) = self.header.file_meta;
        slice(
            self.level3,
            "RomFS file table",
            u64::from(offset),
            u64::from(len),
        )
    }

    fn name(meta: &'a [u8], at: u64, len_at: u64, base: u64) -> Result<(&'a [u8], String)> {
        let len = u64::from(u32_at(meta, "RomFS entry", len_at)?);
        let raw = slice(meta, "RomFS name", at + base, len)?;
        if len % 2 != 0 {
            return Err(Error::Malformed("RomFS name length is odd"));
        }
        Ok((raw, utf16(raw)))
    }

    fn dir_children(&self, dir: u32) -> Result<(u32, u32)> {
        let m = self.dir_meta()?;
        Ok((
            u32_at(m, "RomFS directory", u64::from(dir) + 8)?,
            u32_at(m, "RomFS directory", u64::from(dir) + 12)?,
        ))
    }

    /// Every entry, directories before their children, files before
    /// subdirectories within one directory.
    ///
    /// # Errors
    ///
    /// A link points outside its table or the tree loops.
    pub fn walk(&self) -> Result<Vec<Entry>> {
        let mut out = Vec::new();
        let mut seen = HashSet::new();
        let mut queue = std::collections::VecDeque::new();
        queue.push_back((0u32, String::new()));
        while let Some((dir, prefix)) = queue.pop_front() {
            if !seen.insert(dir) {
                return Err(Error::Malformed("RomFS directory tree loops"));
            }
            let (mut child, mut file) = self.dir_children(dir)?;
            let fm = self.file_meta()?;
            let mut files = HashSet::new();
            while file != NONE {
                if !files.insert(file) {
                    return Err(Error::Malformed("RomFS file list loops"));
                }
                let at = u64::from(file);
                let (_, name) = Self::name(fm, at, at + 0x1C, 0x20)?;
                let offset = u64_at(fm, "RomFS file", at + 8)?;
                let size = u64_at(fm, "RomFS file", at + 0x10)?;
                out.push(Entry {
                    path: format!("{prefix}{name}"),
                    kind: Kind::File { offset, size },
                });
                file = u32_at(fm, "RomFS file", at + 4)?;
            }
            let dm = self.dir_meta()?;
            while child != NONE {
                if seen.contains(&child) || queue.iter().any(|(d, _)| *d == child) {
                    return Err(Error::Malformed("RomFS directory tree loops"));
                }
                let at = u64::from(child);
                let (_, name) = Self::name(dm, at, at + 0x14, 0x18)?;
                let path = format!("{prefix}{name}");
                out.push(Entry {
                    path: path.clone(),
                    kind: Kind::Dir,
                });
                queue.push_back((child, format!("{path}/")));
                child = u32_at(dm, "RomFS directory", at + 4)?;
            }
        }
        Ok(out)
    }

    /// The bytes of a file range.
    ///
    /// # Errors
    ///
    /// The range lies outside the image.
    pub fn read(&self, offset: u64, size: u64) -> Result<&'a [u8]> {
        slice(
            self.level3,
            "RomFS file data",
            u64::from(self.header.data_offset) + offset,
            size,
        )
    }

    /// The bytes of the file at `path`.
    ///
    /// # Errors
    ///
    /// A table link is broken or the data lies outside the image.
    pub fn file(&self, path: &str) -> Result<Option<&'a [u8]>> {
        match self.lookup(path)? {
            Some(Kind::File { offset, size }) => Ok(Some(self.read(offset, size)?)),
            _ => Ok(None),
        }
    }

    /// Verify the directory and file lookup chains against their name records.
    ///
    /// # Errors
    /// A bucket or record is malformed, misplaced, missing, or linked more than once.
    pub fn check_lookup_tables(&self) -> Result<()> {
        for ((off, len), (meta_off, meta_len), fixed, label) in [
            (
                self.header.dir_hash,
                self.header.dir_meta,
                0x18,
                "RomFS directory lookup",
            ),
            (
                self.header.file_hash,
                self.header.file_meta,
                0x20,
                "RomFS file lookup",
            ),
        ] {
            let buckets = slice(self.level3, label, u64::from(off), u64::from(len))?;
            let meta = slice(self.level3, label, u64::from(meta_off), u64::from(meta_len))?;
            lookup_chains(buckets, meta, fixed, label)?;
        }
        Ok(())
    }

    /// Find `path` through the hash tables.
    ///
    /// # Errors
    ///
    /// A table link is broken.
    pub fn lookup(&self, path: &str) -> Result<Option<Kind>> {
        let parts: Vec<&str> = path.split('/').filter(|p| !p.is_empty()).collect();
        let mut dir = 0u32;
        if parts.is_empty() {
            return Ok(Some(Kind::Dir));
        }
        let dm = self.dir_meta()?;
        let fm = self.file_meta()?;
        for (i, part) in parts.iter().enumerate() {
            let want: Vec<u8> = part.encode_utf16().flat_map(u16::to_le_bytes).collect();
            let last = i + 1 == parts.len();
            let hash = path_hash(&want, dir);
            if last {
                let (o, l) = self.header.file_hash;
                let count = l / 4;
                if count > 0 {
                    let slot = hash % count;
                    let mut cur = u32_at(
                        self.level3,
                        "RomFS file hash",
                        u64::from(o) + 4 * u64::from(slot),
                    )?;
                    let mut hops = 0;
                    while cur != NONE {
                        hops += 1;
                        if hops > 1 << 20 {
                            return Err(Error::Malformed("RomFS file hash chain loops"));
                        }
                        let at = u64::from(cur);
                        let (raw, _) = Self::name(fm, at, at + 0x1C, 0x20)?;
                        if u32_at(fm, "RomFS file", at)? == dir && raw == want.as_slice() {
                            return Ok(Some(Kind::File {
                                offset: u64_at(fm, "RomFS file", at + 8)?,
                                size: u64_at(fm, "RomFS file", at + 0x10)?,
                            }));
                        }
                        cur = u32_at(fm, "RomFS file", at + 0x18)?;
                    }
                }
            }
            let (o, l) = self.header.dir_hash;
            let count = l / 4;
            if count == 0 {
                return Ok(None);
            }
            let slot = hash % count;
            let mut cur = u32_at(
                self.level3,
                "RomFS directory hash",
                u64::from(o) + 4 * u64::from(slot),
            )?;
            let mut found = None;
            let mut hops = 0;
            while cur != NONE {
                hops += 1;
                if hops > 1 << 20 {
                    return Err(Error::Malformed("RomFS directory hash chain loops"));
                }
                let at = u64::from(cur);
                let (raw, _) = Self::name(dm, at, at + 0x14, 0x18)?;
                if u32_at(dm, "RomFS directory", at)? == dir && raw == want.as_slice() {
                    found = Some(cur);
                    break;
                }
                cur = u32_at(dm, "RomFS directory", at + 0x10)?;
            }
            match found {
                Some(_) if last => return Ok(Some(Kind::Dir)),
                Some(d) => dir = d,
                None => return Ok(None),
            }
        }
        Ok(None)
    }
}

#[cfg(test)]
mod tests {
    use super::{Error, RomFs, path_hash};
    use crate::synth::romfs_level3;

    #[test]
    fn lookup_does_not_wrap_bucket_positions() -> Result<(), Error> {
        let level = romfs_level3(&[("d/a", vec![1])]);
        let name = if path_hash(b"a\0", 0) % 2 == 1 {
            "a"
        } else {
            "b"
        };
        for is_file in [false, true] {
            let mut fs = RomFs::parse_level3(&level)?;
            let table = (u32::MAX - 3, 8);
            let path = if is_file {
                fs.header.file_hash = table;
                name.to_owned()
            } else {
                fs.header.dir_hash = table;
                format!("{name}/a")
            };
            assert!(
                matches!(fs.lookup(&path), Err(Error::Range { offset, len: 4, .. }) if offset == 1 << 32)
            );
        }
        Ok(())
    }

    #[test]
    fn lookup_does_not_wrap_metadata_ends() -> Result<(), Error> {
        let level = romfs_level3(&[("d/a", vec![1])]);
        for is_file in [false, true] {
            let mut fs = RomFs::parse_level3(&level)?;
            let table = (u32::MAX - 3, 0x20);
            if is_file {
                fs.header.file_meta = table;
            } else {
                fs.header.dir_meta = table;
            }
            assert!(
                matches!(fs.lookup("d/a"), Err(Error::Range { offset, len: 0x20, .. }) if offset == u64::from(table.0))
            );
        }
        Ok(())
    }
}
