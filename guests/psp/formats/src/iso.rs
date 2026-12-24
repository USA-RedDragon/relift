//! ISO 9660 UMD images: 2048-byte sectors, the primary volume descriptor at
//! sector 16, directory records with both-endian extents. Names compare
//! case-insensitively and the `;1` version suffix is ignored.

use std::io::{Read, Seek, SeekFrom};

use crate::error::{Error, Result};
use crate::tree::Tree;

const SECTOR: u64 = 2048;
const MAX_DIR: u64 = 4 << 20;

/// A directory entry.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Entry {
    /// The name without a version suffix.
    pub name: String,
    /// Whether it is a directory.
    pub dir: bool,
    /// First sector.
    pub lba: u32,
    /// Size in bytes.
    pub size: u32,
}

/// An ISO 9660 image over a seekable reader.
#[derive(Debug)]
pub struct Iso<R> {
    r: R,
    len: u64,
    root: Entry,
}

fn both32(b: &[u8]) -> Result<u32> {
    let le = u32::from_le_bytes([b[0], b[1], b[2], b[3]]);
    let be = u32::from_be_bytes([b[4], b[5], b[6], b[7]]);
    if le == be {
        Ok(le)
    } else {
        Err(Error::Invalid("inconsistent both-endian field"))
    }
}

fn record(b: &[u8]) -> Result<Entry> {
    if b.len() < 34 {
        return Err(Error::TooShort("directory record"));
    }
    let name_len = usize::from(b[32]);
    let raw = b
        .get(33..33 + name_len)
        .ok_or(Error::TooShort("directory record name"))?;
    if b[25] & 0x80 != 0 || b[26] != 0 || b[27] != 0 {
        return Err(Error::Unsupported("multi-extent or interleaved file"));
    }
    let name = match raw {
        [0] => ".".to_string(),
        [1] => "..".to_string(),
        _ => {
            let s = String::from_utf8_lossy(raw);
            s.split(';').next().unwrap_or("").to_string()
        }
    };
    Ok(Entry {
        name,
        dir: b[25] & 2 != 0,
        lba: both32(&b[2..10])?
            .checked_add(u32::from(b[1]))
            .ok_or(Error::Invalid("extent wraps"))?,
        size: both32(&b[10..18])?,
    })
}

impl<R: Read + Seek> Iso<R> {
    /// Opens an image and reads its primary volume descriptor.
    ///
    /// # Errors
    ///
    /// The reader holds no ISO 9660 volume.
    pub fn open(mut r: R) -> Result<Self> {
        let len = r.seek(SeekFrom::End(0))?;
        let mut iso = Self {
            r,
            len,
            root: Entry {
                name: String::new(),
                dir: true,
                lba: 0,
                size: 0,
            },
        };
        for lba in 16..32u32 {
            let s = iso.read_at(u64::from(lba) * SECTOR, SECTOR)?;
            if &s[1..6] != b"CD001" || s[6] != 1 {
                return Err(Error::BadMagic("ISO 9660 volume descriptor"));
            }
            match s[0] {
                1 => {
                    if s[128..130] != [0, 8] {
                        return Err(Error::Unsupported("logical block size is not 2048"));
                    }
                    let mut root = record(&s[156..190])?;
                    if !root.dir {
                        return Err(Error::Invalid("root is not a directory"));
                    }
                    root.name.clear();
                    iso.root = root;
                    return Ok(iso);
                }
                255 => break,
                _ => {}
            }
        }
        Err(Error::Invalid("no primary volume descriptor"))
    }

    fn read_at(&mut self, at: u64, n: u64) -> Result<Vec<u8>> {
        if at.checked_add(n).is_none_or(|e| e > self.len) {
            return Err(Error::TooShort("ISO extent"));
        }
        self.r.seek(SeekFrom::Start(at))?;
        let mut v = vec![0u8; usize::try_from(n).map_err(|_| Error::Invalid("extent too large"))?];
        self.r.read_exact(&mut v)?;
        Ok(v)
    }

    fn entries(&mut self, dir: &Entry) -> Result<Vec<Entry>> {
        if !dir.dir || u64::from(dir.size) > MAX_DIR {
            return Err(Error::Invalid("not a directory or too large"));
        }
        let data = self.read_at(u64::from(dir.lba) * SECTOR, u64::from(dir.size))?;
        let mut out = Vec::new();
        for sector in data.chunks(SECTOR as usize) {
            let mut b = sector;
            while b.first().is_some_and(|&n| n != 0) {
                let len = usize::from(b[0]);
                let rec = b.get(..len).ok_or(Error::TooShort("directory record"))?;
                let e = record(rec)?;
                if e.name != "." && e.name != ".." {
                    out.push(e);
                }
                b = &b[len..];
            }
        }
        Ok(out)
    }

    /// The entries of a directory path (`""` or `"/"` is the root).
    ///
    /// # Errors
    ///
    /// The path is not a directory of the image.
    pub fn list_dir(&mut self, path: &str) -> Result<Vec<Entry>> {
        let dir = self.find(path)?;
        self.entries(&dir)
    }

    /// The entry at a path.
    ///
    /// # Errors
    ///
    /// [`Error::NotFound`] when a component is missing.
    pub fn find(&mut self, path: &str) -> Result<Entry> {
        let mut cur = self.root.clone();
        for part in path.split(['/', '\\']).filter(|p| !p.is_empty()) {
            let want = part.split(';').next().unwrap_or("");
            cur = self
                .entries(&cur)?
                .into_iter()
                .find(|e| e.name.eq_ignore_ascii_case(want))
                .ok_or_else(|| Error::NotFound(path.to_string()))?;
        }
        Ok(cur)
    }

    /// The bytes of the file at a path.
    ///
    /// # Errors
    ///
    /// The path is missing or a directory.
    pub fn read_file(&mut self, path: &str) -> Result<Vec<u8>> {
        let e = self.find(path)?;
        if e.dir {
            return Err(Error::Invalid("path is a directory"));
        }
        self.read_at(u64::from(e.lba) * SECTOR, u64::from(e.size))
    }

    fn walk(&mut self, dir: &Entry, prefix: &str, out: &mut Vec<String>) -> Result<()> {
        for e in self.entries(dir)? {
            let path = format!("{prefix}{}", e.name);
            if e.dir {
                self.walk(&e, &format!("{path}/"), out)?;
            } else {
                out.push(path);
            }
        }
        Ok(())
    }
}

impl<R: Read + Seek> Tree for Iso<R> {
    fn read(&mut self, path: &str) -> Result<Vec<u8>> {
        self.read_file(path)
    }

    fn files(&mut self) -> Result<Vec<String>> {
        let mut out = Vec::new();
        let root = self.root.clone();
        self.walk(&root, "", &mut out)?;
        out.sort();
        Ok(out)
    }
}
