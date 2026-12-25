//! The Acorn DFS catalogue in sectors 0 and 1 of a side, and Watford DFS's
//! second catalogue in sectors 2 and 3 (marked by eight 0xAA bytes) that
//! holds 31 more files.
//!
//! Sector 0 holds the first 8 title bytes, then 31 names of 8 bytes (seven
//! name bytes, then the directory letter with bit 7 as the lock). Sector 1
//! holds the last 4 title bytes, the write cycle (BCD), the number of entries
//! times 8, the boot option and the high bits of the sector count, the low
//! byte of the sector count, then 31 entries of 8 bytes: load, exec and length
//! low 16 bits, one byte with their high 2 bits and those of the start sector,
//! and the start sector's low byte.

use crate::disc::SECTOR;
use crate::error::{Error, Result};

/// Files one catalogue holds.
pub const FILES: usize = 31;

/// The `*OPT 4` boot option: what SHIFT-BREAK does with `$.!BOOT`.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Boot {
    /// Nothing.
    None,
    /// `*LOAD $.!BOOT`.
    Load,
    /// `*RUN $.!BOOT`.
    Run,
    /// `*EXEC $.!BOOT`.
    Exec,
}

impl Boot {
    fn from_bits(b: u8) -> Boot {
        match b & 3 {
            0 => Boot::None,
            1 => Boot::Load,
            2 => Boot::Run,
            _ => Boot::Exec,
        }
    }

    /// The option's name.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Boot::None => "none",
            Boot::Load => "load",
            Boot::Run => "run",
            Boot::Exec => "exec",
        }
    }

    /// The `*OPT 4` number.
    #[must_use]
    pub fn number(self) -> u8 {
        match self {
            Boot::None => 0,
            Boot::Load => 1,
            Boot::Run => 2,
            Boot::Exec => 3,
        }
    }
}

/// One file of a catalogue.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Entry {
    /// The directory letter.
    pub dir: char,
    /// The name, trailing spaces removed.
    pub name: String,
    /// Whether the file is locked.
    pub locked: bool,
    /// The load address as the catalogue gives it (18 bits).
    pub load: u32,
    /// The execution address (18 bits).
    pub exec: u32,
    /// The length in bytes (18 bits).
    pub length: u32,
    /// The first sector (10 bits).
    pub start: u32,
}

impl Entry {
    /// The name as the filing system shows it: `D.NAME`.
    #[must_use]
    pub fn full_name(&self) -> String {
        format!("{}.{}", self.dir, self.name)
    }

    /// An 18-bit address widened as DFS does: when its two top bits are set
    /// it names the I/O processor and reads as `0xFFFFxxxx`.
    #[must_use]
    pub fn widen(addr: u32) -> u32 {
        if addr & 0x30000 == 0x30000 {
            0xFFFF_0000 | (addr & 0xFFFF)
        } else {
            addr
        }
    }

    /// The sectors the file occupies.
    #[must_use]
    pub fn sectors(&self) -> u32 {
        self.length.div_ceil(SECTOR as u32)
    }

    /// The file's bytes on `side`, which must be the side the catalogue came
    /// from. A file past the image's end reads as `None`.
    #[must_use]
    pub fn data<'a>(&self, side: &'a [u8]) -> Option<&'a [u8]> {
        let at = self.start as usize * SECTOR;
        side.get(at..at + self.length as usize)
    }
}

/// A side's catalogue.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Catalogue {
    /// The disc title, trailing NULs and spaces removed.
    pub title: String,
    /// The write cycle (BCD as stored).
    pub cycle: u8,
    /// The boot option.
    pub boot: Boot,
    /// Sectors on the side (10 bits).
    pub sectors: u32,
    /// Whether a Watford DFS second catalogue is present.
    pub watford: bool,
    /// The files, the first catalogue's in its order, then Watford's.
    pub entries: Vec<Entry>,
}

impl Catalogue {
    /// Read the catalogue at the start of `side`.
    ///
    /// # Errors
    ///
    /// The side is shorter than the catalogue, the file count is not a
    /// multiple of 8 or above 31 files, the sector count is below 2, or a file
    /// runs past the sector count.
    /// coverage: bbc/formats dfs.catalogue dfs.title dfs.cycle dfs.boot dfs.entry dfs.lock dfs.watford
    pub fn parse(side: &[u8]) -> Result<Catalogue> {
        if side.len() < 2 * SECTOR {
            return Err(Error::BadSize(side.len()));
        }
        let (s0, s1) = (&side[..SECTOR], &side[SECTOR..2 * SECTOR]);
        let mut title_bytes = Vec::with_capacity(12);
        title_bytes.extend_from_slice(&s0[..8]);
        title_bytes.extend_from_slice(&s1[..4]);
        let title = text(&title_bytes);
        let sectors = u32::from(s1[7]) | (u32::from(s1[6] & 3) << 8);
        if sectors < 2 {
            return Err(Error::BadCatalogue(format!("{sectors} sectors")));
        }
        let mut entries = list(s0, s1, sectors)?;
        let watford = side.len() >= 4 * SECTOR && side[2 * SECTOR..2 * SECTOR + 8] == [0xAA; 8];
        if watford {
            let (w0, w1) = (&side[2 * SECTOR..3 * SECTOR], &side[3 * SECTOR..4 * SECTOR]);
            entries.extend(list(w0, w1, sectors)?);
        }
        Ok(Catalogue {
            title,
            cycle: s1[4],
            boot: Boot::from_bits(s1[6] >> 4),
            sectors,
            watford,
            entries,
        })
    }

    /// The file `name` (`D.NAME`, or `NAME` in `$`), case-insensitively as
    /// DFS matches.
    #[must_use]
    pub fn find(&self, name: &str) -> Option<&Entry> {
        let (dir, base) = match name.as_bytes() {
            [d, b'.', ..] if d.is_ascii() => (char::from(*d), &name[2..]),
            _ => ('$', name),
        };
        self.entries
            .iter()
            .find(|e| e.dir.eq_ignore_ascii_case(&dir) && e.name.eq_ignore_ascii_case(base))
    }
}

fn list(s0: &[u8], s1: &[u8], sectors: u32) -> Result<Vec<Entry>> {
    let n = s1[5];
    if !n.is_multiple_of(8) || usize::from(n / 8) > FILES {
        return Err(Error::BadCatalogue(format!("entry count byte {n:#04x}")));
    }
    let mut out = Vec::with_capacity(usize::from(n / 8));
    for i in 0..usize::from(n / 8) {
        let name = &s0[8 + i * 8..16 + i * 8];
        let info = &s1[8 + i * 8..16 + i * 8];
        let mixed = info[6];
        let entry = Entry {
            dir: char::from(name[7] & 0x7F),
            name: text(&name[..7].iter().map(|b| b & 0x7F).collect::<Vec<_>>()),
            locked: name[7] & 0x80 != 0,
            load: u32::from(u16::from_le_bytes([info[0], info[1]]))
                | (u32::from((mixed >> 2) & 3) << 16),
            exec: u32::from(u16::from_le_bytes([info[2], info[3]]))
                | (u32::from((mixed >> 6) & 3) << 16),
            length: u32::from(u16::from_le_bytes([info[4], info[5]]))
                | (u32::from((mixed >> 4) & 3) << 16),
            start: u32::from(info[7]) | (u32::from(mixed & 3) << 8),
        };
        let end = entry.start + entry.sectors();
        if entry.start < 2 || end > sectors {
            return Err(Error::FileOutside {
                name: entry.full_name(),
                end,
                sectors,
            });
        }
        out.push(entry);
    }
    Ok(out)
}

fn text(bytes: &[u8]) -> String {
    let end = bytes.iter().position(|&b| b == 0).unwrap_or(bytes.len());
    bytes[..end]
        .iter()
        .map(|&b| {
            if (0x20..0x7F).contains(&b) {
                char::from(b)
            } else {
                '?'
            }
        })
        .collect::<String>()
        .trim_end()
        .to_string()
}
