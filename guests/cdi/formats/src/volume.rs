//! The CD-i file structure: disc label records from block 16, the path
//! table and directory records. All integers are big-endian.
//!
//! Label record (byte offsets, Green Book III.2): 0 record type (1 standard,
//! 2 coded character set, 255 terminator), 1 to 5 `CD-I `, 6 version, 7 flags, 8
//! system identifier (32), 40 volume identifier (32), 84 volume space size
//! (4), 88 coded character set (32), 122 volumes in album (2), 126 album
//! sequence (2), 130 logical block size (2), 136 path table size (4), 148
//! path table address (4), 190 album, 318 publisher, 446 data preparer, 574
//! application identifier (each 128), 702 copyright file (32), 739
//! abstract file (32), 776 bibliographic file (32), 813 creation, 830
//! modification, 847 expiration, 864 effective (16 each), 881 file
//! structure version, 883 application use (512).
//!
//! Path table entry: name size, extended attribute length, directory block
//! (4), parent number (2), name, padded to even. Directory record: record
//! length, extended attribute length, block at 6, size at 14, date at 18,
//! flags at 25, interleave at 26, album sequence at 30, name size at 32,
//! name from 33, a pad byte after an even-length name, owner (4), attributes
//! (2), file number, 43 + name bytes in all. Attribute bit 15 marks a
//! directory. The first record of a directory describes itself, the second
//! its parent.

use std::collections::HashSet;

use crate::error::{Error, Result};
use crate::image::{BLOCK, Image, LABEL_BLOCK, SectorLayout};

/// Directory attribute bit.
pub const ATTR_DIRECTORY: u16 = 0x8000;
/// CD-DA file attribute bit.
pub const ATTR_CDDA: u16 = 0x4000;

fn be32(b: &[u8], at: usize) -> Option<u32> {
    b.get(at..at + 4)
        .map(|s| u32::from_be_bytes([s[0], s[1], s[2], s[3]]))
}

fn be16(b: &[u8], at: usize) -> Option<u16> {
    b.get(at..at + 2).map(|s| u16::from_be_bytes([s[0], s[1]]))
}

fn text(b: &[u8]) -> String {
    let end = b.iter().position(|&c| c == 0).unwrap_or(b.len());
    String::from_utf8_lossy(&b[..end])
        .trim_end_matches(' ')
        .to_owned()
}

/// The disc label.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Label {
    /// Record type: 1 for the standard character set, 2 for an alternate one.
    pub record_type: u8,
    /// Volume structure version.
    pub version: u8,
    /// Volume flags.
    pub flags: u8,
    /// System identifier, `CD-RTOS` on a disc.
    pub system_id: String,
    /// Volume identifier.
    pub volume_id: String,
    /// Volume space size in blocks.
    pub volume_blocks: u32,
    /// The coded character set escape sequence, raw.
    pub char_set: Vec<u8>,
    /// Discs in the album.
    pub album_volumes: u16,
    /// This disc's number in the album.
    pub album_sequence: u16,
    /// Logical block size, 2048.
    pub block_size: u16,
    /// Path table size in bytes.
    pub path_table_size: u32,
    /// Path table block.
    pub path_table_block: u32,
    /// Album identifier.
    pub album_id: String,
    /// Publisher identifier.
    pub publisher_id: String,
    /// Data preparer identifier.
    pub preparer_id: String,
    /// Application identifier: the path of the program run at startup.
    pub application_id: String,
    /// Copyright file name.
    pub copyright_file: String,
    /// Abstract file name.
    pub abstract_file: String,
    /// Bibliographic file name.
    pub bibliographic_file: String,
    /// Creation date and time, 16 raw bytes.
    pub created: [u8; 16],
    /// Modification date and time, 16 raw bytes.
    pub modified: [u8; 16],
    /// Expiration date and time, 16 raw bytes.
    pub expires: [u8; 16],
    /// Effective date and time, 16 raw bytes.
    pub effective: [u8; 16],
    /// File structure standard version.
    pub fs_version: u8,
    /// The 512 application use bytes, raw.
    pub application_use: Vec<u8>,
}

impl Label {
    fn parse(b: &[u8]) -> Result<Self> {
        if b.len() < 1396 {
            return Err(Error::TooShort(b.len()));
        }
        let field = |at: usize, n: usize| &b[at..at + n];
        let date = |at: usize| -> [u8; 16] { b[at..at + 16].try_into().expect("sixteen bytes") };
        let block_size = be16(b, 130).ok_or(Error::TooShort(b.len()))?;
        if usize::from(block_size) != BLOCK {
            return Err(Error::BadBlockSize(u32::from(block_size)));
        }
        Ok(Self {
            record_type: b[0],
            version: b[6],
            flags: b[7],
            system_id: text(field(8, 32)),
            volume_id: text(field(40, 32)),
            volume_blocks: be32(b, 84).unwrap_or(0),
            char_set: field(88, 32).to_vec(),
            album_volumes: be16(b, 122).unwrap_or(0),
            album_sequence: be16(b, 126).unwrap_or(0),
            block_size,
            path_table_size: be32(b, 136).unwrap_or(0),
            path_table_block: be32(b, 148).unwrap_or(0),
            album_id: text(field(190, 128)),
            publisher_id: text(field(318, 128)),
            preparer_id: text(field(446, 128)),
            application_id: text(field(574, 128)),
            copyright_file: text(field(702, 32)),
            abstract_file: text(field(739, 32)),
            bibliographic_file: text(field(776, 32)),
            created: date(813),
            modified: date(830),
            expires: date(847),
            effective: date(864),
            fs_version: b[881],
            application_use: field(883, 512).to_vec(),
        })
    }
}

/// One path table entry.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct PathEntry {
    /// The directory's number, counting from 1.
    pub number: u16,
    /// Extended attribute record length.
    pub xa_len: u8,
    /// First block of the directory.
    pub block: u32,
    /// The parent's number.
    pub parent: u16,
    /// The directory name; the root's is empty.
    pub name: String,
}

/// A directory record.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Entry {
    /// Extended attribute record length in blocks.
    pub xa_len: u8,
    /// First block of the file.
    pub block: u32,
    /// Size in bytes; a Form 2 sector counts as 2048.
    pub size: u32,
    /// Creation date: years since 1900, month, day, hour, minute, second.
    pub date: [u8; 6],
    /// File flags; bit 0 hides the file.
    pub flags: u8,
    /// Interleave: sectors of the file and sectors between, raw.
    pub interleave: [u8; 2],
    /// The disc of the album that holds the file, 0 for this one.
    pub album_sequence: u16,
    /// The name.
    pub name: String,
    /// Owner: group in the high half, user in the low half.
    pub owner: u32,
    /// Attributes: permissions, CD-DA and directory bits.
    pub attributes: u16,
    /// File number, the subheader file byte of its sectors.
    pub file_number: u8,
}

impl Entry {
    /// Whether the directory bit is set.
    #[must_use]
    pub fn is_dir(&self) -> bool {
        self.attributes & ATTR_DIRECTORY != 0
    }

    /// Whether the file is hidden.
    #[must_use]
    pub fn is_hidden(&self) -> bool {
        self.flags & 1 != 0
    }

    /// Whether the CD-DA bit is set.
    #[must_use]
    pub fn is_cdda(&self) -> bool {
        self.attributes & ATTR_CDDA != 0
    }

    fn parse(b: &[u8], at: usize) -> Result<Option<Self>> {
        let len = usize::from(
            *b.get(at)
                .ok_or(Error::BadDirectory("record beyond the block"))?,
        );
        if len == 0 {
            return Ok(None);
        }
        let rec = b
            .get(at..at + len)
            .ok_or(Error::BadDirectory("record crosses the sector"))?;
        let n = usize::from(*rec.get(32).ok_or(Error::BadDirectory("record too short"))?);
        let owner_at = 33 + n + usize::from(n.is_multiple_of(2));
        if len < owner_at + 10 {
            return Err(Error::BadDirectory("record shorter than its name"));
        }
        let name = if n == 1 && rec[33] < 2 {
            String::new()
        } else {
            String::from_utf8_lossy(&rec[33..33 + n]).into_owned()
        };
        let e = Self {
            xa_len: rec[1],
            block: be32(rec, 6).unwrap_or(0),
            size: be32(rec, 14).unwrap_or(0),
            date: rec[18..24].try_into().expect("six bytes"),
            flags: rec[25],
            interleave: [rec[26], rec[27]],
            album_sequence: be16(rec, 30).unwrap_or(0),
            name,
            owner: be32(rec, owner_at).unwrap_or(0),
            attributes: be16(rec, owner_at + 4).unwrap_or(0),
            file_number: rec[owner_at + 8],
        };
        Ok(Some(e))
    }
}

/// An opened disc over the bytes of an image.
#[derive(Debug, Clone)]
pub struct Volume<'a> {
    image: Image<'a>,
    label: Label,
    label_blocks: u32,
    path_table: Vec<PathEntry>,
}

impl<'a> Volume<'a> {
    /// Open an image, read its label records and path table.
    ///
    /// # Errors
    ///
    /// The image size or layout is wrong, the label or the path table is
    /// malformed.
    pub fn parse(bytes: &'a [u8]) -> Result<Self> {
        let image = Image::new(bytes)?;
        let mut label = None;
        let mut n = LABEL_BLOCK;
        let label_blocks = loop {
            let b = image
                .block(n)
                .ok_or(Error::BadLabel("no terminator record"))?;
            if b[1..6] != *b"CD-I " || b[6] != 1 {
                return Err(Error::BadLabel("record without the CD-I standard id"));
            }
            match b[0] {
                255 => break n - LABEL_BLOCK + 1,
                1 | 2 if label.is_none() => label = Some(Label::parse(b)?),
                _ => {}
            }
            n = n
                .checked_add(1)
                .ok_or(Error::BadLabel("no terminator record"))?;
        };
        let label = label.ok_or(Error::BadLabel("no file structure volume descriptor"))?;
        let mut v = Self {
            image,
            label,
            label_blocks,
            path_table: Vec::new(),
        };
        v.path_table = v.read_path_table()?;
        Ok(v)
    }

    /// The label.
    #[must_use]
    pub fn label(&self) -> &Label {
        &self.label
    }

    /// The number of label records, the terminator included.
    #[must_use]
    pub fn label_records(&self) -> u32 {
        self.label_blocks
    }

    /// The sector layout of the image.
    #[must_use]
    pub fn layout(&self) -> SectorLayout {
        self.image.layout()
    }

    /// The image.
    #[must_use]
    pub fn image(&self) -> &Image<'a> {
        &self.image
    }

    /// The path table, root first.
    #[must_use]
    pub fn path_table(&self) -> &[PathEntry] {
        &self.path_table
    }

    fn read_bytes(
        &self,
        block: u32,
        size: u32,
        [unit, gap]: [u8; 2],
        file_number: Option<u8>,
    ) -> Result<Vec<u8>> {
        let unit = u32::from(unit).max(1);
        let gap = u32::from(gap);
        let sectors = size.div_ceil(BLOCK as u32);
        let size = size as usize;
        let mut out = Vec::new();
        for index in 0..sectors {
            let offset = index + (index / unit) * gap;
            let n = block
                .checked_add(offset)
                .ok_or(Error::SectorOutOfRange(block))?;
            let b = if let Some(file) = file_number
                && self.layout() != SectorLayout::Cooked2048
            {
                let sector = self.image.sector(n)?;
                if sector.subheader.is_none_or(|header| header.file != file) {
                    return Err(Error::BadSector(
                        n,
                        "interleaved file number does not match",
                    ));
                }
                sector.data
            } else {
                self.image.block(n).ok_or(Error::SectorOutOfRange(n))?
            };
            let take = (size - out.len()).min(BLOCK);
            out.extend_from_slice(&b[..take]);
        }
        Ok(out)
    }

    fn read_path_table(&self) -> Result<Vec<PathEntry>> {
        let raw = self
            .read_bytes(
                self.label.path_table_block,
                self.label.path_table_size,
                [0, 0],
                None,
            )
            .map_err(|_| Error::BadPathTable("table beyond the image"))?;
        let mut out = Vec::new();
        let mut at = 0;
        while at < raw.len() {
            let n = usize::from(raw[at]);
            let len = 8 + n + (n & 1);
            let head = raw
                .get(at..at + len)
                .ok_or(Error::BadPathTable("entry beyond the table"))?;
            let name = if n == 1 && head[8] == 0 {
                String::new()
            } else {
                String::from_utf8_lossy(&head[8..8 + n]).into_owned()
            };
            let number = u16::try_from(out.len() + 1)
                .map_err(|_| Error::BadPathTable("more than 65535 directories"))?;
            out.push(PathEntry {
                number,
                xa_len: head[1],
                block: be32(head, 2).unwrap_or(0),
                parent: be16(head, 6).unwrap_or(0),
                name,
            });
            at += len;
        }
        let first = out.first().ok_or(Error::BadPathTable("empty table"))?;
        if first.parent != 1 {
            return Err(Error::BadPathTable("root's parent is not 1"));
        }
        for e in &out {
            if usize::from(e.parent) > out.len() || e.parent == 0 {
                return Err(Error::BadPathTable("parent number outside the table"));
            }
        }
        Ok(out)
    }

    fn dir_records(&self, block: u32, size: u32) -> Result<Vec<Entry>> {
        let mut out = Vec::new();
        let mut remaining = size as usize;
        for offset in 0..size.div_ceil(BLOCK as u32) {
            let n = block
                .checked_add(offset)
                .ok_or(Error::SectorOutOfRange(block))?;
            let b = self.image.block(n).ok_or(Error::SectorOutOfRange(n))?;
            let take = remaining.min(BLOCK);
            remaining -= take;
            let sector = &b[..take];
            let mut at = 0;
            while at < sector.len() {
                let Some(entry) = Entry::parse(sector, at)? else {
                    break;
                };
                at += usize::from(sector[at]);
                out.push(entry);
            }
        }
        Ok(out)
    }

    fn dir_at(&self, block: u32) -> Result<(Entry, Vec<Entry>)> {
        let b = self
            .image
            .block(block)
            .ok_or(Error::SectorOutOfRange(block))?;
        let me = Entry::parse(b, 0)?.ok_or(Error::BadDirectory("empty directory"))?;
        if !me.is_dir() {
            return Err(Error::BadDirectory("first record is not a directory"));
        }
        let all = self.dir_records(block, me.size)?;
        if all.len() < 2 {
            return Err(Error::BadDirectory("missing self or parent record"));
        }
        let kids = all.into_iter().skip(2).collect();
        Ok((me, kids))
    }

    /// The root directory's own record and the records inside it.
    ///
    /// # Errors
    ///
    /// The directory is malformed.
    pub fn root(&self) -> Result<(Entry, Vec<Entry>)> {
        let first = self
            .path_table
            .first()
            .ok_or(Error::BadPathTable("empty table"))?;
        self.dir_at(first.block)
    }

    /// The records inside directory `dir`.
    ///
    /// # Errors
    ///
    /// `dir` is not a directory or its records are malformed.
    pub fn read_dir(&self, dir: &Entry) -> Result<Vec<Entry>> {
        if !dir.is_dir() {
            return Err(Error::NotADirectory(dir.name.clone()));
        }
        Ok(self.dir_at(dir.block)?.1)
    }

    /// Every entry below the root, depth first, with its path.
    ///
    /// # Errors
    ///
    /// A directory is malformed or the tree loops.
    pub fn walk(&self) -> Result<Vec<(String, Entry)>> {
        let mut out = Vec::new();
        let mut seen = HashSet::from([self.path_table[0].block]);
        let (_, kids) = self.root()?;
        let mut stack = vec![(0, kids.into_iter())];
        let mut path = String::new();
        while let Some((prefix_len, entries)) = stack.last_mut() {
            let Some(entry) = entries.next() else {
                stack.pop();
                continue;
            };
            path.truncate(*prefix_len);
            if !path.is_empty() {
                path.push('/');
            }
            path.push_str(&entry.name);
            if entry.is_dir() {
                if !seen.insert(entry.block) {
                    return Err(Error::BadDirectory("directory loop"));
                }
                stack.push((path.len(), self.read_dir(&entry)?.into_iter()));
            }
            out.push((path.clone(), entry));
        }
        Ok(out)
    }

    /// The entry at `path`, names separated by `/`, matched without regard
    /// to case.
    ///
    /// # Errors
    ///
    /// The path names nothing or goes through a file.
    pub fn find(&self, path: &str) -> Result<Entry> {
        let (root, mut kids) = self.root()?;
        let mut cur = root;
        let parts: Vec<&str> = path.split('/').filter(|p| !p.is_empty()).collect();
        for (i, part) in parts.iter().enumerate() {
            let hit = kids
                .iter()
                .find(|e| e.name.eq_ignore_ascii_case(part))
                .cloned()
                .ok_or_else(|| Error::NotFound(path.to_owned()))?;
            if i + 1 < parts.len() {
                if !hit.is_dir() {
                    return Err(Error::NotADirectory(parts[..=i].join("/")));
                }
                kids = self.dir_at(hit.block)?.1;
            }
            cur = hit;
        }
        Ok(cur)
    }

    /// The logical file bytes at `path`, skipping extended attributes and
    /// interleave gaps. A Form 2 sector contributes at most 2048 bytes.
    ///
    /// # Errors
    ///
    /// The path names nothing or a directory, a file sector is missing or
    /// invalid, or extraction is unsupported (CD-DA, another disc or invalid
    /// interleave).
    pub fn read_file(&self, path: &str) -> Result<Vec<u8>> {
        let e = self.find(path)?;
        if e.is_dir() {
            return Err(Error::NotAFile(path.to_owned()));
        }
        if e.is_cdda() {
            return Err(Error::UnsupportedFile(
                path.to_owned(),
                "CD-DA audio extraction is unsupported",
            ));
        }
        if e.album_sequence != 0 {
            return Err(Error::UnsupportedFile(
                path.to_owned(),
                "file is on another disc",
            ));
        }
        let [unit, gap] = e.interleave;
        if (unit == 0) != (gap == 0) || (unit != 0 && e.file_number == 0) {
            return Err(Error::UnsupportedFile(
                path.to_owned(),
                "invalid file interleave",
            ));
        }
        let first = e
            .block
            .checked_add(u32::from(e.xa_len))
            .ok_or(Error::SectorOutOfRange(e.block))?;
        self.read_bytes(
            first,
            e.size,
            e.interleave,
            (unit != 0).then_some(e.file_number),
        )
    }
}
