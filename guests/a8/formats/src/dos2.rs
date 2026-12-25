//! The Atari DOS 2.0 and 2.5 file system on a [`Disk`]: the VTOC (sector
//! 360, with DOS 2.5's second VTOC in sector 1024 on enhanced density), the
//! directory (sectors 361-368, eight 16-byte entries each) and the file
//! sector chains. The last three bytes of every file sector hold the file
//! number (upper six bits), the 10-bit next sector and the bytes used.

use std::collections::BTreeSet;

use crate::atr::Disk;
use crate::error::{Error, Result, le16};

/// The VTOC sector.
pub const VTOC: u32 = 360;
/// The first directory sector.
pub const DIR_FIRST: u32 = 361;
/// The directory sectors.
pub const DIR_SECTORS: u32 = 8;
/// DOS 2.5's second VTOC, on enhanced density.
pub const VTOC2: u32 = 1024;
/// The byte of the VTOC where the free-sector bitmap starts.
pub const BITMAP_AT: usize = 10;

/// Directory flag bit 0: open for output.
pub const FLAG_OPEN: u8 = 0x01;
/// Directory flag bit 1: created by DOS 2.
pub const FLAG_DOS2: u8 = 0x02;
/// Directory flag bit 5: locked.
pub const FLAG_LOCKED: u8 = 0x20;
/// Directory flag bit 6: in use.
pub const FLAG_IN_USE: u8 = 0x40;
/// Directory flag bit 7: deleted.
pub const FLAG_DELETED: u8 = 0x80;

/// The volume table of contents.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Vtoc {
    /// Byte 0: the DOS code (2 for DOS 2.0 and 2.5).
    pub dos: u8,
    /// Bytes 1-2: the sectors DOS can allocate.
    pub total: u16,
    /// Bytes 3-4: the free sectors.
    pub free: u16,
    /// Whether each sector, from 0, is free: from the VTOC bitmap for
    /// sectors 0-719 and from the second VTOC for 720-1023.
    pub map: Vec<bool>,
    /// DOS 2.5's free sectors above 719 (second VTOC bytes 122-123).
    pub free_high: Option<u16>,
}

impl Vtoc {
    /// Whether sector `n` is free.
    #[must_use]
    pub fn is_free(&self, n: u32) -> bool {
        self.map.get(n as usize).copied().unwrap_or(false)
    }

    /// The free sectors the bitmap marks.
    #[must_use]
    pub fn free_in_map(&self) -> usize {
        self.map.iter().filter(|f| **f).count()
    }
}

fn bits(bytes: &[u8], first: usize, out: &mut Vec<bool>) {
    for (i, b) in bytes.iter().enumerate() {
        for bit in 0..8 {
            let n = first + i * 8 + bit;
            if out.len() <= n {
                out.resize(n + 1, false);
            }
            out[n] = b & (0x80 >> bit) != 0;
        }
    }
}

/// Read the VTOC, and the second VTOC of an enhanced-density disk.
///
/// # Errors
///
/// The disk has no sector 360.
pub fn vtoc(disk: &Disk) -> Result<Vtoc> {
    let s = disk.sector(VTOC)?;
    let mut map = Vec::new();
    bits(&s[BITMAP_AT..100], 0, &mut map);
    let mut free_high = None;
    if disk.sector_size == 128 && disk.count >= VTOC2 && disk.count == 1040 {
        let v2 = disk.sector(VTOC2)?;
        bits(&v2[84..122], 720, &mut map);
        free_high = Some(le16(v2, 122));
    }
    Ok(Vtoc {
        dos: s[0],
        total: le16(s, 1),
        free: le16(s, 3),
        map,
        free_high,
    })
}

/// One directory entry.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Entry {
    /// The entry's number, 0-63: the file number its sectors carry.
    pub index: u8,
    /// The flags byte.
    pub flags: u8,
    /// The sector count.
    pub sectors: u16,
    /// The first sector.
    pub start: u16,
    /// The name, trailing spaces removed.
    pub name: String,
    /// The extension, trailing spaces removed.
    pub ext: String,
}

impl Entry {
    /// Whether the entry holds a live file.
    #[must_use]
    pub fn in_use(&self) -> bool {
        self.flags & FLAG_IN_USE != 0 && self.flags & FLAG_DELETED == 0
    }

    /// Whether the file is locked.
    #[must_use]
    pub fn locked(&self) -> bool {
        self.flags & FLAG_LOCKED != 0
    }

    /// `NAME.EXT`, or `NAME` with no extension.
    #[must_use]
    pub fn file_name(&self) -> String {
        if self.ext.is_empty() {
            self.name.clone()
        } else {
            format!("{}.{}", self.name, self.ext)
        }
    }
}

fn text(b: &[u8]) -> String {
    b.iter()
        .map(|c| match c {
            0x20..=0x7E => char::from(*c),
            _ => '?',
        })
        .collect::<String>()
        .trim_end()
        .to_string()
}

/// The directory up to the first entry never used (flags 0), deleted
/// entries included.
///
/// # Errors
///
/// The disk has no directory sectors.
pub fn directory(disk: &Disk) -> Result<Vec<Entry>> {
    let mut out = Vec::new();
    for s in 0..DIR_SECTORS {
        let sec = disk.sector(DIR_FIRST + s)?;
        for e in 0..8 {
            let b = &sec[e * 16..e * 16 + 16];
            if b[0] == 0 {
                return Ok(out);
            }
            out.push(Entry {
                index: (s * 8) as u8 + e as u8,
                flags: b[0],
                sectors: le16(b, 1),
                start: le16(b, 3),
                name: text(&b[5..13]),
                ext: text(&b[13..16]),
            });
        }
    }
    Ok(out)
}

/// The link bytes at the end of a file sector.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Link {
    /// The file number, the upper six bits of the first link byte.
    pub file: u8,
    /// The next sector, 0 at the end of the file.
    pub next: u16,
    /// The data bytes used in this sector.
    pub used: usize,
}

impl Link {
    /// Read the link at the end of a sector.
    #[must_use]
    pub fn of(sector: &[u8]) -> Link {
        let n = sector.len();
        let used = if n == 128 {
            usize::from(sector[n - 1] & 0x7F)
        } else {
            usize::from(sector[n - 1])
        };
        Link {
            file: sector[n - 3] >> 2,
            next: (u16::from(sector[n - 3] & 3) << 8) | u16::from(sector[n - 2]),
            used,
        }
    }

    /// The three link bytes.
    #[must_use]
    pub fn encode(&self) -> [u8; 3] {
        [
            (self.file << 2) | ((self.next >> 8) as u8 & 3),
            self.next as u8,
            self.used as u8,
        ]
    }
}

/// A file read through its chain.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct File {
    /// The file's bytes.
    pub data: Vec<u8>,
    /// The sectors of the chain, in order.
    pub chain: Vec<u32>,
}

/// Read the file of `entry` by following its sector chain.
///
/// # Errors
///
/// A sector of the chain carries another file number, says more bytes than
/// it holds, points outside the disk or back into the chain.
pub fn read(disk: &Disk, entry: &Entry) -> Result<File> {
    let mut seen = BTreeSet::new();
    let mut data = Vec::new();
    let mut chain = Vec::new();
    let mut at = u32::from(entry.start);
    while at != 0 {
        if !seen.insert(at) {
            return Err(Error::BadChain {
                sector: at,
                what: "the chain comes back to this sector".into(),
            });
        }
        let s = disk.sector(at).map_err(|_| Error::BadChain {
            sector: at,
            what: format!("not on a disk of {} sectors", disk.count),
        })?;
        let link = Link::of(s);
        if link.file != entry.index {
            return Err(Error::BadChain {
                sector: at,
                what: format!("file number {} where {} is wanted", link.file, entry.index),
            });
        }
        let room = s.len() - 3;
        if link.used > room {
            return Err(Error::BadChain {
                sector: at,
                what: format!("{} bytes used of {room}", link.used),
            });
        }
        data.extend_from_slice(&s[..link.used]);
        chain.push(at);
        at = u32::from(link.next);
    }
    Ok(File { data, chain })
}

/// Read the live file named `name` (`NAME.EXT`, any case).
///
/// # Errors
///
/// There is no such file, or reading it fails.
pub fn find(disk: &Disk, name: &str) -> Result<File> {
    let dir = directory(disk)?;
    let e = dir
        .iter()
        .find(|e| e.in_use() && e.file_name().eq_ignore_ascii_case(name))
        .ok_or_else(|| Error::NotFound(name.to_string()))?;
    read(disk, e)
}
