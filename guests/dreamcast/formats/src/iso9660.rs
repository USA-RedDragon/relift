//! An ISO9660 reader over a [`Disc`]. Extents are absolute LBAs, as on a
//! GD-ROM, where the volume sits in the high-density data track.

use crate::disc::Disc;
use crate::error::{Error, Result};
use crate::sector::SECTOR_COOKED;

const DESCRIPTOR_SECTOR: u32 = 16;
const MAX_DIRECTORY_BYTES: u32 = 16 << 20;

/// A directory record.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Entry {
    /// The identifier with any `;version` suffix removed.
    pub name: String,
    /// The absolute LBA of the first sector of the extent.
    pub lba: u32,
    /// The extent length in bytes.
    pub size: u32,
    /// Whether the record is a directory.
    pub directory: bool,
}

/// An ISO9660 volume.
#[derive(Clone, Debug)]
pub struct Iso9660<'d, 'a> {
    disc: &'d Disc<'a>,
    /// The volume identifier, trailing spaces removed.
    pub volume_id: String,
    /// The root directory record.
    pub root: Entry,
}

fn u32_le(b: &[u8], at: usize) -> u32 {
    u32::from_le_bytes([b[at], b[at + 1], b[at + 2], b[at + 3]])
}

fn text(b: &[u8]) -> String {
    String::from_utf8_lossy(b)
        .trim_end_matches([' ', '\0'])
        .to_string()
}

fn record(b: &[u8]) -> Result<Entry> {
    if b.len() < 34 {
        return Err(Error::Iso("short directory record"));
    }
    let name_len = usize::from(b[32]);
    let id = b
        .get(33..33 + name_len)
        .ok_or(Error::Iso("directory record name overruns"))?;
    let name = match id {
        [0] => ".".to_string(),
        [1] => "..".to_string(),
        _ => {
            let s = String::from_utf8_lossy(id).into_owned();
            s.split(';').next().unwrap_or("").to_string()
        }
    };
    Ok(Entry {
        name,
        lba: u32_le(b, 2),
        size: u32_le(b, 10),
        directory: b[25] & 2 != 0,
    })
}

impl<'d, 'a> Iso9660<'d, 'a> {
    /// Opens the volume of the disc's boot data track.
    pub fn open(disc: &'d Disc<'a>) -> Result<Self> {
        let track = disc.boot_track()?;
        let pvd = disc.user(track.lba + DESCRIPTOR_SECTOR)?;
        if pvd.len() < SECTOR_COOKED || pvd[0] != 1 || &pvd[1..6] != b"CD001" {
            return Err(Error::NotIso9660);
        }
        if u32::from(pvd[128]) | u32::from(pvd[129]) << 8 != SECTOR_COOKED as u32 {
            return Err(Error::Iso("logical block size is not 2048"));
        }
        let root = record(&pvd[156..190])?;
        if !root.directory {
            return Err(Error::Iso("root record is not a directory"));
        }
        Ok(Iso9660 {
            disc,
            volume_id: text(&pvd[40..72]),
            root,
        })
    }

    /// The entries of a directory, including `.` and `..`.
    pub fn list(&self, dir: &Entry) -> Result<Vec<Entry>> {
        if !dir.directory {
            return Err(Error::NotDirectory(dir.name.clone()));
        }
        if dir.size > MAX_DIRECTORY_BYTES {
            return Err(Error::Iso("directory is implausibly large"));
        }
        let bytes = self.disc.read(dir.lba, dir.size as usize)?;
        let mut out = Vec::new();
        let mut at = 0;
        while at < bytes.len() {
            let len = usize::from(bytes[at]);
            if len == 0 {
                at = (at / SECTOR_COOKED + 1) * SECTOR_COOKED;
                continue;
            }
            let rec = bytes
                .get(at..at + len)
                .ok_or(Error::Iso("directory record overruns its extent"))?;
            out.push(record(rec)?);
            at += len;
        }
        Ok(out)
    }

    /// Looks a path up without regard to case. A `;1` suffix on any
    /// component is ignored; a leading slash is optional.
    pub fn lookup(&self, path: &str) -> Result<Entry> {
        let mut cur = self.root.clone();
        for part in path.split('/').filter(|p| !p.is_empty()) {
            let want = part.split(';').next().unwrap_or("");
            if !cur.directory {
                return Err(Error::NotDirectory(cur.name));
            }
            cur = self
                .list(&cur)?
                .into_iter()
                .find(|e| e.name.eq_ignore_ascii_case(want))
                .ok_or_else(|| Error::NotFound(path.to_string()))?;
        }
        Ok(cur)
    }

    /// The bytes of a file entry.
    pub fn read(&self, file: &Entry) -> Result<Vec<u8>> {
        if file.directory {
            return Err(Error::NotFound(file.name.clone()));
        }
        self.disc.read(file.lba, file.size as usize)
    }

    /// The bytes of the file at `path`.
    pub fn read_path(&self, path: &str) -> Result<Vec<u8>> {
        self.read(&self.lookup(path)?)
    }
}
