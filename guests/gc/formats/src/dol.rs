//! The DOL, the executable of the GameCube and the Wii: a 0x100-byte
//! header of seven text and eleven data sections (file offset, load
//! address, size, each a big-endian word table), the BSS address and size,
//! and the entry point, followed by the section bytes.

use std::fmt;

/// Number of text sections a DOL can hold.
pub const TEXT_SECTIONS: usize = 7;
/// Number of data sections a DOL can hold.
pub const DATA_SECTIONS: usize = 11;
/// Size of the header; the first section starts at or after it.
pub const HEADER_SIZE: usize = 0x100;

/// One section that the file holds (size above zero).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Section {
    /// Whether it is a text (code) section.
    pub text: bool,
    /// Its slot: 0..7 for text, 0..11 for data.
    pub slot: usize,
    /// Offset of its bytes in the file.
    pub offset: u32,
    /// The virtual address it loads at.
    pub addr: u32,
    /// Its size in bytes.
    pub size: u32,
}

/// A parsed DOL. The section bytes stay in the file the caller holds.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Dol {
    /// The sections with a size above zero, text first, in slot order.
    pub sections: Vec<Section>,
    /// The BSS address.
    pub bss_addr: u32,
    /// The BSS size.
    pub bss_size: u32,
    /// The entry point.
    pub entry: u32,
}

/// Why a file is not a DOL.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Error {
    /// The file is shorter than the header.
    Short(usize),
    /// A section's bytes lie outside the file or inside the header.
    SectionOutside {
        /// Whether it is a text section.
        text: bool,
        /// Its slot.
        slot: usize,
    },
    /// Two sections load at overlapping addresses.
    Overlap(u32, u32),
    /// No text section holds the entry point.
    EntryOutsideText(u32),
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::Short(n) => write!(f, "{n} bytes is shorter than a DOL header"),
            Error::SectionOutside { text, slot } => write!(
                f,
                "{} section {slot} lies outside the file",
                if *text { "text" } else { "data" }
            ),
            Error::Overlap(a, b) => {
                write!(f, "sections at {a:#010x} and {b:#010x} overlap")
            }
            Error::EntryOutsideText(e) => {
                write!(f, "the entry point {e:#010x} is in no text section")
            }
        }
    }
}

impl std::error::Error for Error {}

fn word(b: &[u8], off: usize) -> u32 {
    u32::from_be_bytes([b[off], b[off + 1], b[off + 2], b[off + 3]])
}

impl Dol {
    /// Parses the header of `file` and checks that every section lies in
    /// the file, no two overlap, and the entry is in a text section.
    pub fn parse(file: &[u8]) -> Result<Dol, Error> {
        Self::parse_header(file, file.len())
    }

    /// The disc only records a start offset, so check the header against
    /// the available extent before reading through the last section.
    pub(crate) fn parse_header(file: &[u8], available: usize) -> Result<Dol, Error> {
        if file.len() < HEADER_SIZE {
            return Err(Error::Short(file.len()));
        }
        let mut sections = Vec::new();
        for (text, count, first) in [(true, TEXT_SECTIONS, 0), (false, DATA_SECTIONS, 7)] {
            for slot in 0..count {
                let i = first + slot;
                let s = Section {
                    text,
                    slot,
                    offset: word(file, i * 4),
                    addr: word(file, 0x48 + i * 4),
                    size: word(file, 0x90 + i * 4),
                };
                if s.size == 0 {
                    continue;
                }
                let end = u64::from(s.offset) + u64::from(s.size);
                if (s.offset as usize) < HEADER_SIZE || end > available as u64 {
                    return Err(Error::SectionOutside { text, slot });
                }
                sections.push(s);
            }
        }
        let mut by_addr: Vec<&Section> = sections.iter().collect();
        by_addr.sort_by_key(|s| s.addr);
        for w in by_addr.windows(2) {
            if u64::from(w[0].addr) + u64::from(w[0].size) > u64::from(w[1].addr) {
                return Err(Error::Overlap(w[0].addr, w[1].addr));
            }
        }
        let entry = word(file, 0xE0);
        let in_text = sections
            .iter()
            .any(|s| s.text && entry >= s.addr && entry - s.addr < s.size);
        if !in_text {
            return Err(Error::EntryOutsideText(entry));
        }
        Ok(Dol {
            sections,
            bss_addr: word(file, 0xD8),
            bss_size: word(file, 0xDC),
            entry,
        })
    }

    /// The bytes of `s` in `file` (the file this DOL was parsed from).
    pub fn bytes<'a>(&self, file: &'a [u8], s: &Section) -> &'a [u8] {
        &file[s.offset as usize..(s.offset + s.size) as usize]
    }
}
