//! XDVDFS, the file system of original Xbox game discs (xboxdevwiki
//! "XDVDFS"). Sectors are 2048 bytes. The volume descriptor is sector 32
//! of the game partition: `MICROSOFT*XBOX*MEDIA` at its start and at
//! 0x7EC, the root directory table's sector and size, and a FILETIME.
//! A directory table is a binary tree of entries: left and right subtree
//! offsets in dwords (0 for none), the start sector, the file size, the
//! attributes, the name length and the name, each entry 4-byte aligned and
//! never crossing a sector; unused bytes are 0xFF. Names compare without
//! regard to ASCII case, as the console does.

use std::collections::HashSet;
use std::fmt;
use std::io::{self, Read, Seek, SeekFrom, Write};

/// Bytes per sector.
pub const SECTOR: u64 = 2048;
/// Sector of the volume descriptor within the game partition.
pub const VOLUME_SECTOR: u64 = 32;
/// The magic at the start and at 0x7EC of the volume descriptor.
pub const MAGIC: [u8; 20] = *b"MICROSOFT*XBOX*MEDIA";
/// Byte offsets of the game partition probed by [`Xiso::open`], in order:
/// a plain XISO (0), and extract-xiso's `GLOBAL_LSEEK_OFFSET`
/// (0x0FD90000), `XGD3_LSEEK_OFFSET` (0x02080000) and `XGD1_LSEEK_OFFSET`
/// (0x18300000, the original Xbox game partition in a full disc image).
pub const PARTITION_OFFSETS: [u64; 4] = [0, 0x0FD9_0000, 0x0208_0000, 0x1830_0000];
/// The directory attribute bit.
pub const ATTR_DIRECTORY: u8 = 0x10;
/// Largest directory table read.
pub const DIR_LIMIT: u32 = 16 << 20;
/// Deepest directory nesting walked.
pub const DEPTH_LIMIT: usize = 64;
/// Most entries [`Xiso::walk`] returns.
pub const WALK_LIMIT: usize = 1 << 20;
/// Bytes [`Xiso::extract`] copies at a time.
pub const CHUNK: usize = 64 << 10;

/// The volume descriptor.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Volume {
    /// Sector of the root directory table.
    pub root_sector: u32,
    /// Bytes of the root directory table.
    pub root_size: u32,
    /// Creation time (Win32 FILETIME).
    pub timestamp: u64,
}

impl Volume {
    /// Parses the 2048-byte volume descriptor sector.
    pub fn parse(sector: &[u8]) -> Option<Volume> {
        if sector.len() < SECTOR as usize || sector[..20] != MAGIC || sector[0x7EC..0x800] != MAGIC
        {
            return None;
        }
        let w =
            |o: usize| u32::from_le_bytes([sector[o], sector[o + 1], sector[o + 2], sector[o + 3]]);
        let mut t = [0u8; 8];
        t.copy_from_slice(&sector[0x1C..0x24]);
        Some(Volume {
            root_sector: w(0x14),
            root_size: w(0x18),
            timestamp: u64::from_le_bytes(t),
        })
    }

    /// The volume descriptor of a partition at `offset` in an in-memory
    /// image prefix, if it holds one.
    pub fn find_in(bytes: &[u8], offset: u64) -> Option<Volume> {
        let start = usize::try_from(offset.checked_add(VOLUME_SECTOR * SECTOR)?).ok()?;
        let end = start.checked_add(SECTOR as usize)?;
        Volume::parse(bytes.get(start..end)?)
    }
}

/// One directory entry.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Entry {
    /// The name as stored.
    pub name_raw: Vec<u8>,
    /// The name, decoded lossily.
    pub name: String,
    /// Attributes (FAT-style; 0x10 is a directory).
    pub attributes: u8,
    /// Start sector of the file data or directory table.
    pub sector: u32,
    /// File size, or directory table size.
    pub size: u32,
}

impl Entry {
    /// Whether it is a directory.
    pub fn is_dir(&self) -> bool {
        self.attributes & ATTR_DIRECTORY != 0
    }

    /// Whether its name equals `name` without regard to ASCII case.
    pub fn is_named(&self, name: &str) -> bool {
        self.name_raw.eq_ignore_ascii_case(name.as_bytes())
    }
}

/// Why an XDVDFS image could not be read.
#[derive(Debug)]
pub enum Error {
    /// Reading the image failed.
    Io(io::Error),
    /// No volume descriptor at any probed offset.
    NotXiso,
    /// A directory table entry is malformed.
    BadEntry {
        /// Sector of the table.
        sector: u32,
        /// Byte offset of the entry in the table.
        offset: usize,
    },
    /// A directory table is larger than [`DIR_LIMIT`].
    DirTooLarge(u32),
    /// Directories nest deeper than [`DEPTH_LIMIT`], or one holds itself.
    Loop(u32),
    /// The walk found more than [`WALK_LIMIT`] entries.
    TooMany,
    /// No entry has this path.
    NotFound(String),
    /// A path component other than the last is a file.
    NotADirectory(String),
    /// The path names a directory where a file was wanted.
    IsADirectory(String),
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::Io(e) => write!(f, "XDVDFS read failed: {e}"),
            Error::NotXiso => f.write_str("no XDVDFS volume descriptor found"),
            Error::BadEntry { sector, offset } => {
                write!(
                    f,
                    "bad XDVDFS entry at {offset:#x} of the table at sector {sector}"
                )
            }
            Error::DirTooLarge(n) => write!(f, "XDVDFS directory table of {n} bytes is too large"),
            Error::Loop(s) => write!(f, "XDVDFS directory at sector {s} nests too deep or loops"),
            Error::TooMany => f.write_str("XDVDFS image holds too many entries"),
            Error::NotFound(p) => write!(f, "{p}: not found in the XDVDFS image"),
            Error::NotADirectory(p) => write!(f, "{p}: not a directory"),
            Error::IsADirectory(p) => write!(f, "{p}: is a directory"),
        }
    }
}

impl std::error::Error for Error {}

impl From<io::Error> for Error {
    fn from(e: io::Error) -> Error {
        Error::Io(e)
    }
}

/// Parses a directory table (the bytes of its sectors) into its entries,
/// sorted by name without regard to case.
pub fn parse_dir(sector: u32, table: &[u8]) -> Result<Vec<Entry>, Error> {
    let mut out = Vec::new();
    if table.len() < 2 || table[..2] == [0xFF, 0xFF] {
        return Ok(out);
    }
    let bad = |offset| Error::BadEntry { sector, offset };
    let mut seen = HashSet::new();
    let mut stack = vec![0usize];
    while let Some(off) = stack.pop() {
        if !seen.insert(off) {
            return Err(bad(off));
        }
        let head = table
            .get(off..off.checked_add(14).ok_or(bad(off))?)
            .ok_or(bad(off))?;
        let left = u16::from_le_bytes([head[0], head[1]]);
        let right = u16::from_le_bytes([head[2], head[3]]);
        if left == 0xFFFF {
            return Err(bad(off));
        }
        let start = u32::from_le_bytes([head[4], head[5], head[6], head[7]]);
        let size = u32::from_le_bytes([head[8], head[9], head[10], head[11]]);
        let attributes = head[12];
        let len = head[13] as usize;
        let name_raw = table
            .get(off + 14..off + 14 + len)
            .ok_or(bad(off))?
            .to_vec();
        if len == 0 {
            return Err(bad(off));
        }
        out.push(Entry {
            name: String::from_utf8_lossy(&name_raw).into_owned(),
            name_raw,
            attributes,
            sector: start,
            size,
        });
        for child in [left, right] {
            if child != 0 {
                stack.push(child as usize * 4);
            }
        }
    }
    out.sort_by_key(|e| e.name_raw.to_ascii_uppercase());
    Ok(out)
}

/// An XDVDFS image open for reading.
#[derive(Debug)]
pub struct Xiso<R> {
    reader: R,
    /// Byte offset of the game partition in the image.
    pub offset: u64,
    /// The volume descriptor.
    pub volume: Volume,
}

fn split(path: &str) -> impl Iterator<Item = &str> {
    path.split(['/', '\\']).filter(|c| !c.is_empty())
}

impl<R: Read + Seek> Xiso<R> {
    /// Opens an image, probing [`PARTITION_OFFSETS`] in order.
    pub fn open(mut reader: R) -> Result<Xiso<R>, Error> {
        for off in PARTITION_OFFSETS {
            if let Some(volume) = Self::probe(&mut reader, off)? {
                return Ok(Xiso {
                    reader,
                    offset: off,
                    volume,
                });
            }
        }
        Err(Error::NotXiso)
    }

    /// Opens an image whose game partition starts at byte `offset`.
    pub fn open_at(mut reader: R, offset: u64) -> Result<Xiso<R>, Error> {
        let volume = Self::probe(&mut reader, offset)?.ok_or(Error::NotXiso)?;
        Ok(Xiso {
            reader,
            offset,
            volume,
        })
    }

    fn probe(reader: &mut R, offset: u64) -> Result<Option<Volume>, Error> {
        let Some(at) = offset.checked_add(VOLUME_SECTOR * SECTOR) else {
            return Ok(None);
        };
        reader.seek(SeekFrom::Start(at))?;
        let mut buf = Vec::new();
        reader.by_ref().take(SECTOR).read_to_end(&mut buf)?;
        Ok(Volume::parse(&buf))
    }

    /// Gives back the reader.
    pub fn into_inner(self) -> R {
        self.reader
    }

    fn seek_sector(&mut self, sector: u32) -> Result<(), Error> {
        let at = self
            .offset
            .checked_add(u64::from(sector) * SECTOR)
            .ok_or(Error::Io(io::ErrorKind::InvalidInput.into()))?;
        self.reader.seek(SeekFrom::Start(at))?;
        Ok(())
    }

    fn read_exact_len(&mut self, len: u64) -> Result<Vec<u8>, Error> {
        let mut buf = Vec::new();
        self.reader.by_ref().take(len).read_to_end(&mut buf)?;
        if buf.len() as u64 != len {
            return Err(Error::Io(io::ErrorKind::UnexpectedEof.into()));
        }
        Ok(buf)
    }

    fn table(&mut self, sector: u32, size: u32) -> Result<Vec<Entry>, Error> {
        if size == 0 {
            return Ok(Vec::new());
        }
        if size > DIR_LIMIT {
            return Err(Error::DirTooLarge(size));
        }
        self.seek_sector(sector)?;
        let bytes = self.read_exact_len(u64::from(size))?;
        parse_dir(sector, &bytes)
    }

    /// The root directory's entries.
    pub fn root(&mut self) -> Result<Vec<Entry>, Error> {
        let v = self.volume;
        self.table(v.root_sector, v.root_size)
    }

    /// A directory's entries.
    pub fn read_dir(&mut self, dir: &Entry) -> Result<Vec<Entry>, Error> {
        if !dir.is_dir() {
            return Err(Error::NotADirectory(dir.name.clone()));
        }
        self.table(dir.sector, dir.size)
    }

    /// The entry at `path` (components split at `/` or `\`, any case);
    /// `None` for the root itself.
    pub fn lookup(&mut self, path: &str) -> Result<Option<Entry>, Error> {
        let mut entries = self.root()?;
        let mut found: Option<Entry> = None;
        let mut depth = 0;
        for comp in split(path) {
            if let Some(f) = &found {
                if !f.is_dir() {
                    return Err(Error::NotADirectory(path.to_string()));
                }
                depth += 1;
                if depth > DEPTH_LIMIT {
                    return Err(Error::Loop(f.sector));
                }
                entries = self.read_dir(&f.clone())?;
            }
            let e = entries
                .iter()
                .find(|e| e.is_named(comp))
                .cloned()
                .ok_or_else(|| Error::NotFound(path.to_string()))?;
            found = Some(e);
        }
        Ok(found)
    }

    /// The entries of the directory at `path` (`""` or `"/"` for the root).
    pub fn list(&mut self, path: &str) -> Result<Vec<Entry>, Error> {
        match self.lookup(path)? {
            None => self.root(),
            Some(e) if e.is_dir() => self.read_dir(&e),
            Some(_) => Err(Error::NotADirectory(path.to_string())),
        }
    }

    /// Every entry of the image with its `/`-separated path, directories
    /// before their contents, siblings sorted by name.
    pub fn walk(&mut self) -> Result<Vec<(String, Entry)>, Error> {
        let mut out = Vec::new();
        let mut open = HashSet::new();
        let root = self.root()?;
        self.walk_into(String::new(), root, 0, &mut open, &mut out)?;
        Ok(out)
    }

    fn walk_into(
        &mut self,
        prefix: String,
        entries: Vec<Entry>,
        depth: usize,
        open: &mut HashSet<u32>,
        out: &mut Vec<(String, Entry)>,
    ) -> Result<(), Error> {
        for e in entries {
            if out.len() >= WALK_LIMIT {
                return Err(Error::TooMany);
            }
            let path = if prefix.is_empty() {
                e.name.clone()
            } else {
                format!("{prefix}/{}", e.name)
            };
            out.push((path.clone(), e.clone()));
            if e.is_dir() && e.size != 0 {
                if depth >= DEPTH_LIMIT || !open.insert(e.sector) {
                    return Err(Error::Loop(e.sector));
                }
                let children = self.read_dir(&e)?;
                self.walk_into(path, children, depth + 1, open, out)?;
                open.remove(&e.sector);
            }
        }
        Ok(())
    }

    fn file(&mut self, path: &str) -> Result<Entry, Error> {
        match self.lookup(path)? {
            Some(e) if !e.is_dir() => Ok(e),
            Some(_) | None => Err(Error::IsADirectory(path.to_string())),
        }
    }

    /// The bytes of the file at `path`.
    pub fn read_file(&mut self, path: &str) -> Result<Vec<u8>, Error> {
        let e = self.file(path)?;
        self.read_entry(&e)
    }

    /// The bytes of a file entry.
    pub fn read_entry(&mut self, e: &Entry) -> Result<Vec<u8>, Error> {
        self.seek_sector(e.sector)?;
        self.read_exact_len(u64::from(e.size))
    }

    /// Copies a file entry's bytes to `out` in chunks; returns the count.
    pub fn extract(&mut self, e: &Entry, out: &mut impl Write) -> Result<u64, Error> {
        self.seek_sector(e.sector)?;
        let mut left = u64::from(e.size);
        let mut buf = vec![0u8; CHUNK];
        while left > 0 {
            let want = left.min(CHUNK as u64) as usize;
            let got = self.reader.read(&mut buf[..want])?;
            if got == 0 {
                return Err(Error::Io(io::ErrorKind::UnexpectedEof.into()));
            }
            out.write_all(&buf[..got])?;
            left -= got as u64;
        }
        Ok(u64::from(e.size))
    }

    /// Copies the file at `path` to `out`; returns the count.
    pub fn extract_path(&mut self, path: &str, out: &mut impl Write) -> Result<u64, Error> {
        let e = self.file(path)?;
        self.extract(&e, out)
    }
}
