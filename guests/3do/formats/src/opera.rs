//! The Opera file system: the volume label in block 0 and directories of
//! variable-size entries. All integers are big-endian.
//!
//! Label: byte 0 record type 1, bytes 1 to 5 sync `0x5A`, byte 6 version,
//! byte 7 flags, comment at 8 (32 bytes), name at 40 (32 bytes), then
//! 32-bit words: volume id (72), block size (76), block count (80), root
//! directory id (84), root directory block count (88), root block size (92),
//! last root copy index (96), root copies from 100 (avatar block numbers).
//!
//! Directory block: 20-byte header (next block relative to the directory's
//! first block or -1, previous block, flags, first free byte, first entry
//! offset), then entries: flags, id, type, block size, byte count, block
//! count, burst, gap, name (32 bytes, offset 32), last avatar index (offset 64), avatars
//! (offset 68). Flag
//! bit 31 ends the entries of a block, bit 30 the directory; the low byte
//! is the kind: 2 file, 6 special, 7 directory.

use crate::error::{Error, Result};
use crate::image::{BLOCK, Image, SectorLayout};

const LAST_IN_BLOCK: u32 = 0x8000_0000;
const LAST_IN_DIR: u32 = 0x4000_0000;
const DIR_HEADER: usize = 20;
const LAST_AVATAR: usize = 64;
const AVATARS: usize = 68;
const MAX_DEPTH: usize = 64;

fn be(b: &[u8], at: usize) -> Result<u32> {
    b.get(at..at + 4)
        .map(|s| u32::from_be_bytes([s[0], s[1], s[2], s[3]]))
        .ok_or(Error::BadDirectory("field beyond the block"))
}

fn text(b: &[u8]) -> String {
    let end = b.iter().position(|&c| c == 0).unwrap_or(b.len());
    String::from_utf8_lossy(&b[..end]).into_owned()
}

/// The volume label.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Label {
    /// Byte 6.
    pub version: u8,
    /// Byte 7.
    pub flags: u8,
    /// The comment text.
    pub comment: String,
    /// The volume name.
    pub name: String,
    /// The volume id.
    pub volume_id: u32,
    /// The block size, 2048.
    pub block_size: u32,
    /// The block count.
    pub block_count: u32,
    /// The root directory id.
    pub root_id: u32,
    /// The blocks of the root directory.
    pub root_blocks: u32,
    /// The block size of the root directory.
    pub root_block_size: u32,
    /// The root directory copies, first one first.
    pub root_avatars: Vec<u32>,
}

/// What an entry is.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Kind {
    /// A plain file (2).
    File,
    /// A special file (6).
    Special,
    /// A directory (7).
    Directory,
    /// Any other low byte of the flags.
    Other(u8),
}

/// A directory entry.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Entry {
    /// The flags word, whole.
    pub flags: u32,
    /// The file id.
    pub id: u32,
    /// The four-character type.
    pub type_code: [u8; 4],
    /// The block size of the file.
    pub block_size: u32,
    /// The length in bytes.
    pub byte_count: u32,
    /// The length in blocks.
    pub block_count: u32,
    /// The burst field.
    pub burst: u32,
    /// The gap field.
    pub gap: u32,
    /// The name.
    pub name: String,
    /// The block numbers of every copy, first one first.
    pub avatars: Vec<u32>,
}

impl Entry {
    /// The kind from the low byte of the flags.
    #[must_use]
    pub fn kind(&self) -> Kind {
        match (self.flags & 0xFF) as u8 {
            2 => Kind::File,
            6 => Kind::Special,
            7 => Kind::Directory,
            k => Kind::Other(k),
        }
    }

    /// Whether the entry is a directory.
    #[must_use]
    pub fn is_dir(&self) -> bool {
        self.kind() == Kind::Directory
    }
}

/// An opened volume over the bytes of an image.
#[derive(Debug, Clone)]
pub struct Volume<'a> {
    image: Image<'a>,
    label: Label,
}

impl<'a> Volume<'a> {
    /// Open an image of 2048-byte or raw 2352-byte sectors and read its
    /// label.
    ///
    /// # Errors
    ///
    /// The image size or layout is wrong or the label is malformed.
    pub fn parse(bytes: &'a [u8]) -> Result<Self> {
        let image = Image::new(bytes)?;
        let b = image.block(0).ok_or(Error::TooShort(bytes.len()))?;
        if b[0] != 1 {
            return Err(Error::BadLabel("record type is not 1"));
        }
        if b[1..6] != [0x5A; 5] {
            return Err(Error::BadLabel("sync bytes are not 0x5A"));
        }
        let block_size = be(b, 76)?;
        if block_size != BLOCK as u32 {
            return Err(Error::BadBlockSize(block_size));
        }
        let last = be(b, 96)? as usize;
        if last > 7 {
            return Err(Error::BadLabel("more than 8 root copies"));
        }
        let mut root_avatars = Vec::with_capacity(last + 1);
        for i in 0..=last {
            root_avatars.push(be(b, 100 + 4 * i)?);
        }
        let label = Label {
            version: b[6],
            flags: b[7],
            comment: text(&b[8..40]),
            name: text(&b[40..72]),
            volume_id: be(b, 72)?,
            block_size,
            block_count: be(b, 80)?,
            root_id: be(b, 84)?,
            root_blocks: be(b, 88)?,
            root_block_size: be(b, 92)?,
            root_avatars,
        };
        if label.root_block_size != BLOCK as u32 {
            return Err(Error::BadBlockSize(label.root_block_size));
        }
        Ok(Self { image, label })
    }

    /// The label.
    #[must_use]
    pub fn label(&self) -> &Label {
        &self.label
    }

    /// The sector layout of the image.
    #[must_use]
    pub fn layout(&self) -> SectorLayout {
        self.image.layout()
    }

    /// The entries of the root directory.
    ///
    /// # Errors
    ///
    /// The directory is malformed.
    pub fn root(&self) -> Result<Vec<Entry>> {
        let start = *self
            .label
            .root_avatars
            .first()
            .ok_or(Error::BadLabel("no root copy"))?;
        self.entries(start, self.label.root_blocks)
    }

    /// The entries of directory `dir`, using its first avatar.
    ///
    /// # Errors
    ///
    /// `dir` is not a directory or its blocks are malformed.
    pub fn read_dir(&self, dir: &Entry) -> Result<Vec<Entry>> {
        if !dir.is_dir() {
            return Err(Error::NotADirectory(dir.name.clone()));
        }
        let start = *dir
            .avatars
            .first()
            .ok_or(Error::BadDirectory("entry has no avatar"))?;
        self.entries(start, dir.block_count)
    }

    fn entries(&self, start: u32, blocks: u32) -> Result<Vec<Entry>> {
        let mut out = Vec::new();
        let mut rel = 0u32;
        let mut seen = 0u32;
        loop {
            if rel >= blocks.max(1) || seen > blocks {
                return Err(Error::BadDirectory("block chain leaves the directory"));
            }
            seen += 1;
            let n = start
                .checked_add(rel)
                .ok_or(Error::SectorOutOfRange(start))?;
            let b = self.image.block(n).ok_or(Error::SectorOutOfRange(n))?;
            let next = be(b, 0)?;
            let free = (be(b, 12)? as usize).min(BLOCK);
            let mut at = be(b, 16)? as usize;
            if at < DIR_HEADER {
                return Err(Error::BadDirectory("first entry inside the header"));
            }
            let mut last_in_dir = false;
            loop {
                if at + AVATARS > free {
                    return Err(Error::BadDirectory("entry beyond the used bytes"));
                }
                let flags = be(b, at)?;
                let last = be(b, at + LAST_AVATAR)? as usize;
                if last > 63 {
                    return Err(Error::BadDirectory("too many avatars"));
                }
                let size = AVATARS + 4 * (last + 1);
                if at + size > free {
                    return Err(Error::BadDirectory("entry beyond the used bytes"));
                }
                let mut avatars = Vec::with_capacity(last + 1);
                for i in 0..=last {
                    avatars.push(be(b, at + AVATARS + 4 * i)?);
                }
                let t = &b[at + 8..at + 12];
                out.push(Entry {
                    flags,
                    id: be(b, at + 4)?,
                    type_code: [t[0], t[1], t[2], t[3]],
                    block_size: be(b, at + 12)?,
                    byte_count: be(b, at + 16)?,
                    block_count: be(b, at + 20)?,
                    burst: be(b, at + 24)?,
                    gap: be(b, at + 28)?,
                    name: text(&b[at + 32..at + 64]),
                    avatars,
                });
                at += size;
                if flags & LAST_IN_DIR != 0 {
                    last_in_dir = true;
                }
                if flags & (LAST_IN_BLOCK | LAST_IN_DIR) != 0 {
                    break;
                }
            }
            if last_in_dir || next == u32::MAX {
                return Ok(out);
            }
            rel = next;
        }
    }

    /// Every entry below the root, depth first, with its full path.
    ///
    /// # Errors
    ///
    /// A directory is malformed or nests deeper than 64 levels.
    pub fn walk(&self) -> Result<Vec<(String, Entry)>> {
        let mut out = Vec::new();
        self.walk_into(self.root()?, "", 0, &mut out)?;
        Ok(out)
    }

    fn walk_into(
        &self,
        entries: Vec<Entry>,
        prefix: &str,
        depth: usize,
        out: &mut Vec<(String, Entry)>,
    ) -> Result<()> {
        if depth >= MAX_DEPTH {
            return Err(Error::BadDirectory("nested too deeply"));
        }
        for e in entries {
            let path = format!("{prefix}/{}", e.name);
            out.push((path.clone(), e.clone()));
            if e.is_dir() {
                let sub = self.read_dir(&e)?;
                self.walk_into(sub, &path, depth + 1, out)?;
            }
        }
        Ok(())
    }

    /// Find the entry at `path`; components split on `/`, empty ones are
    /// skipped, names match exactly.
    ///
    /// # Errors
    ///
    /// The path names nothing or goes through a file.
    pub fn find(&self, path: &str) -> Result<Entry> {
        let mut entries = self.root()?;
        let parts: Vec<&str> = path.split('/').filter(|p| !p.is_empty()).collect();
        if parts.is_empty() {
            return Err(Error::NotFound(path.to_owned()));
        }
        for (i, part) in parts.iter().enumerate() {
            let e = entries
                .iter()
                .find(|e| e.name == *part)
                .cloned()
                .ok_or_else(|| Error::NotFound(path.to_owned()))?;
            if i + 1 == parts.len() {
                return Ok(e);
            }
            if !e.is_dir() {
                return Err(Error::NotADirectory(path.to_owned()));
            }
            entries = self.read_dir(&e)?;
        }
        Err(Error::NotFound(path.to_owned()))
    }

    /// The bytes of the file at `path`, read from its first avatar.
    ///
    /// # Errors
    ///
    /// The path is missing, names a directory, or the file leaves the image.
    pub fn read_file(&self, path: &str) -> Result<Vec<u8>> {
        let e = self.find(path)?;
        if e.is_dir() {
            return Err(Error::NotAFile(path.to_owned()));
        }
        let start = *e
            .avatars
            .first()
            .ok_or(Error::BadDirectory("entry has no avatar"))?;
        let len = e.byte_count as usize;
        let mut out = Vec::with_capacity(len);
        let mut n = start;
        while out.len() < len {
            let b = self.image.block(n).ok_or(Error::SectorOutOfRange(n))?;
            let take = (len - out.len()).min(BLOCK);
            out.extend_from_slice(&b[..take]);
            n = n.checked_add(1).ok_or(Error::SectorOutOfRange(n))?;
        }
        Ok(out)
    }
}
