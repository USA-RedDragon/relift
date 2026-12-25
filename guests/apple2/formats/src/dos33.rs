//! The DOS 3.3 (and 3.2) volume: VTOC, catalog chain and file entries. Read only.

use std::collections::BTreeSet;

use crate::error::{Error, Result};
use crate::sector::SectorImage;

/// A catalog entry.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct DosEntry {
    /// The file name, high bits cleared and padding trimmed.
    pub name: String,
    /// The file type letter: `T`, `I`, `A`, `B`, `S`, `R`, `a`, `b`, or `?`.
    pub kind: char,
    /// The raw type byte without the lock bit.
    pub type_byte: u8,
    /// Whether the file is locked.
    pub locked: bool,
    /// Sectors the file uses, as the catalog says.
    pub sectors: u16,
    /// Track of the first track/sector list.
    pub ts_track: u8,
    /// Sector of the first track/sector list.
    pub ts_sector: u8,
}

/// A DOS 3.3 volume's directory.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct DosCatalog {
    /// The volume number of the VTOC.
    pub volume: u8,
    /// The DOS release byte.
    pub release: u8,
    /// Tracks per disk.
    pub tracks: u8,
    /// Sectors per track.
    pub sectors_per_track: u8,
    /// Free sectors by the bitmap.
    pub free_sectors: u32,
    /// Catalog sectors visited.
    pub catalog_sectors: usize,
    /// The live entries in catalog order.
    pub entries: Vec<DosEntry>,
}

/// The facts a probe of a VTOC found.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Probe {
    /// How many checks passed.
    pub score: u32,
    /// What passed or failed.
    pub reasons: Vec<String>,
}

const MAX_CATALOG: usize = 64;

fn vtoc(img: &SectorImage) -> Option<&[u8]> {
    if img.data.len() < 18 * img.per_track * 256 {
        return None;
    }
    Some(img.dos_sector(17, 0))
}

/// Check `img`, read in its own order, for a DOS 3.3 VTOC and catalog.
#[must_use]
pub fn probe(img: &SectorImage) -> Probe {
    let mut p = Probe {
        score: 0,
        reasons: Vec::new(),
    };
    let Some(v) = vtoc(img) else {
        p.reasons.push("image too small for a VTOC".into());
        return p;
    };
    let mut ok = |cond: bool, text: &str| {
        if cond {
            p.score += 1;
            p.reasons.push(format!("VTOC: {text}"));
        }
    };
    let (ct, cs) = (v[1], v[2]);
    ok(v[0] == 4, "byte 0 is 4");
    ok(
        usize::from(ct) < 35 && usize::from(cs) < img.per_track,
        "catalog track and sector are on the disk",
    );
    ok(matches!(v[3], 1..=3), "DOS release 1 to 3");
    ok(v[0x27] == 122, "122 track/sector pairs per list");
    ok(
        usize::from(v[0x35]) == img.per_track && v[0x34] == 35,
        "35 tracks and the image's sectors per track",
    );
    ok(v[0x36] == 0 && v[0x37] == 1, "256 bytes per sector");
    if p.score >= 4 {
        let n = walk(img, v).map_or(0, |c| c.0);
        if n > 0 {
            p.score += 2 + n.min(15) as u32;
            p.reasons
                .push(format!("catalog chain of {n} sector(s) is valid"));
        }
    }
    p
}

fn walk(img: &SectorImage, v: &[u8]) -> Option<(usize, Vec<DosEntry>)> {
    let (mut t, mut s) = (usize::from(v[1]), usize::from(v[2]));
    let mut seen = BTreeSet::new();
    let mut entries = Vec::new();
    let mut n = 0;
    while t != 0 {
        if t >= 35 || s >= img.per_track || !seen.insert((t, s)) || n >= MAX_CATALOG {
            return None;
        }
        let sec = img.dos_sector(t, s);
        n += 1;
        for i in 0..7 {
            let e = &sec[11 + 35 * i..11 + 35 * (i + 1)];
            if e[0] == 0 || e[0] == 0xFF {
                continue;
            }
            if usize::from(e[0]) >= 35 || usize::from(e[1]) >= img.per_track {
                return None;
            }
            let type_byte = e[2] & 0x7F;
            let name: String = e[3..33]
                .iter()
                .map(|&b| char::from(b & 0x7F))
                .collect::<String>()
                .trim_end()
                .to_string();
            if name.chars().any(|c| c.is_control()) {
                return None;
            }
            entries.push(DosEntry {
                name,
                kind: match type_byte {
                    0 => 'T',
                    1 => 'I',
                    2 => 'A',
                    4 => 'B',
                    8 => 'S',
                    0x10 => 'R',
                    0x20 => 'a',
                    0x40 => 'b',
                    _ => '?',
                },
                type_byte,
                locked: e[2] & 0x80 != 0,
                sectors: u16::from_le_bytes([e[33], e[34]]),
                ts_track: e[0],
                ts_sector: e[1],
            });
        }
        (t, s) = (usize::from(sec[1]), usize::from(sec[2]));
    }
    Some((n, entries))
}

/// Read the catalog of a DOS volume.
///
/// # Errors
///
/// The VTOC or the catalog chain is not valid.
pub fn catalog(img: &SectorImage) -> Result<DosCatalog> {
    let v = vtoc(img).ok_or(Error::NoFileSystem)?;
    if probe(img).score < 6 {
        return Err(Error::NoFileSystem);
    }
    let (n, entries) = walk(img, v).ok_or_else(|| Error::Malformed("bad catalog chain".into()))?;
    let free = (0..usize::from(v[0x34]).min(50))
        .map(|t| {
            let b = &v[0x38 + 4 * t..0x38 + 4 * t + 4];
            b[0].count_ones() + b[1].count_ones()
        })
        .sum();
    Ok(DosCatalog {
        volume: v[6],
        release: v[3],
        tracks: v[0x34],
        sectors_per_track: v[0x35],
        free_sectors: free,
        catalog_sectors: n,
        entries,
    })
}
