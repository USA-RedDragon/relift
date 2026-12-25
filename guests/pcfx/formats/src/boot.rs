//! The boot record: the two sectors at the start of the boot track.
//!
//! Sector 0 starts with the identifier `PC-FX:Hu_CD-ROM`; the rest of it is
//! boot code the firmware does not run from here. Sector 1 is the record
//! the firmware reads to load the program: title, the program's first
//! sector (relative to the track) and length in sectors, the RAM address
//! it is loaded at and the address the CPU starts at, then the maker,
//! volume, version, country and date. All numbers are little-endian.
//!
//! Sources: pcfxtools' `pcfx-cdlink` (MIT) and rcheevos' PC-FX disc hash
//! (MIT), facts only.

use crate::disc::{SectorReader, Track, USER};
use crate::error::{Error, Result};

/// The identifier at the start of sector 0.
pub const ID: &[u8; 15] = b"PC-FX:Hu_CD-ROM";
/// The size of main RAM, where the program is loaded.
pub const RAM: u32 = 2 * 1024 * 1024;

/// A decoded boot record.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Boot {
    /// The track number the record is on.
    pub track: u8,
    /// The LBA of the track's `INDEX 01`, where sector 0 is.
    pub track_lba: u32,
    /// The title (32 bytes, Shift-JIS, decoded and trimmed).
    pub title: String,
    /// The program's first sector, relative to the track.
    pub sector: u32,
    /// The program's length in sectors.
    pub sectors: u32,
    /// The RAM address the program is loaded at.
    pub load: u32,
    /// The address the CPU starts at.
    pub entry: u32,
    /// The maker id (up to 4 ASCII bytes).
    pub maker_id: String,
    /// The maker name (up to 60 bytes, Shift-JIS).
    pub maker: String,
    /// The volume number.
    pub volume: u32,
    /// The version (`0x0100` is 1.00).
    pub version: u16,
    /// The country code.
    pub country: u16,
    /// The date, eight ASCII digits `YYYYMMDD` as written.
    pub date: String,
}

fn le32(b: &[u8], at: usize) -> u32 {
    u32::from_le_bytes([b[at], b[at + 1], b[at + 2], b[at + 3]])
}

fn text(b: &[u8]) -> String {
    let end = b.iter().position(|&c| c == 0).unwrap_or(b.len());
    let (s, _, _) = encoding_rs::SHIFT_JIS.decode(&b[..end]);
    s.chars()
        .map(|c| if c.is_control() { ' ' } else { c })
        .collect::<String>()
        .trim_matches(|c: char| c == ' ' || c == '\u{3000}')
        .to_string()
}

impl Boot {
    /// Decode sector 1 of a boot track whose `INDEX 01` is at `track_lba`.
    ///
    /// # Errors
    ///
    /// The program does not fit in RAM or is empty.
    pub fn parse(track: u8, track_lba: u32, s: &[u8; USER]) -> Result<Boot> {
        let b = Boot {
            track,
            track_lba,
            title: text(&s[..0x20]),
            sector: le32(s, 0x20),
            sectors: le32(s, 0x24),
            load: le32(s, 0x28),
            entry: le32(s, 0x2C),
            maker_id: text(&s[0x30..0x34]),
            maker: text(&s[0x34..0x70]),
            volume: le32(s, 0x70),
            version: u16::from_le_bytes([s[0x74], s[0x75]]),
            country: u16::from_le_bytes([s[0x76], s[0x77]]),
            date: text(&s[0x78..0x80]),
        };
        let bytes = u64::from(b.sectors) * USER as u64;
        if b.sectors == 0 {
            return Err(Error::BadField {
                field: "program length",
                reason: "zero sectors".to_owned(),
            });
        }
        if u64::from(b.load) + bytes > u64::from(RAM) {
            return Err(Error::BadField {
                field: "program extent",
                reason: format!(
                    "{bytes} bytes at ${:08X} run past the end of the 2 MiB RAM",
                    b.load
                ),
            });
        }
        if b.entry < b.load || u64::from(b.entry) >= u64::from(b.load) + bytes {
            return Err(Error::BadField {
                field: "entry",
                reason: format!("${:08X} is outside the loaded program", b.entry),
            });
        }
        Ok(b)
    }

    /// Find the boot track of `disc`: the first data track whose sector at
    /// `INDEX 01` starts with [`ID`], and decode its record.
    ///
    /// # Errors
    ///
    /// No track carries the identifier, a sector cannot be read, or the
    /// record is malformed.
    pub fn find(disc: &impl SectorReader) -> Result<Boot> {
        let mut s = [0u8; USER];
        let tracks: Vec<Track> = disc.tracks().to_vec();
        for t in tracks.iter().filter(|t| t.kind.is_data()) {
            if t.sectors() < 2 {
                continue;
            }
            disc.read_user(t.start_lba, &mut s)?;
            if &s[..ID.len()] != ID {
                continue;
            }
            disc.read_user(t.start_lba + 1, &mut s)?;
            let b = Boot::parse(t.number, t.start_lba, &s)?;
            if b.sector + b.sectors > t.sectors() {
                return Err(Error::BadField {
                    field: "program extent",
                    reason: format!(
                        "sectors {}..{} run past track {} ({} sectors)",
                        b.sector,
                        b.sector + b.sectors,
                        t.number,
                        t.sectors()
                    ),
                });
            }
            return Ok(b);
        }
        Err(Error::NotPcfx)
    }

    /// Read the program the record names: `sectors` sectors from `sector`
    /// of the boot track.
    ///
    /// # Errors
    ///
    /// A sector cannot be read.
    pub fn program(&self, disc: &impl SectorReader) -> Result<Vec<u8>> {
        let mut out = vec![0u8; self.sectors as usize * USER];
        let mut s = [0u8; USER];
        for (i, chunk) in out.chunks_mut(USER).enumerate() {
            disc.read_user(self.track_lba + self.sector + i as u32, &mut s)?;
            chunk.copy_from_slice(&s);
        }
        Ok(out)
    }
}
