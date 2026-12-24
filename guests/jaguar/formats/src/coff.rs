//! COFF executables as the Jaguar toolchains write them: magic `$0150`,
//! big-endian, a 20-byte file header, an optional header and 40-byte
//! section headers.

use crate::error::{Error, Result};

/// The file header length.
pub const HEADER_LEN: usize = 20;
/// The section header length.
pub const SECTION_LEN: usize = 40;
/// The Jaguar COFF magic.
pub const MAGIC: u16 = 0x0150;

/// One section header.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Section {
    /// The section name.
    pub name: String,
    /// The load address.
    pub address: u32,
    /// The size in bytes.
    pub size: u32,
    /// Offset of the data in the file (0 for none).
    pub offset: u32,
    /// The section flags.
    pub flags: u32,
    /// Whether the data lies inside the bytes present.
    pub fits: bool,
}

/// A decoded COFF header.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Coff {
    /// The symbol table offset.
    pub symbol_offset: u32,
    /// The symbol count.
    pub symbols: u32,
    /// The file flags.
    pub flags: u16,
    /// The entry address from the optional header, if there is one.
    pub entry: Option<u32>,
    /// The sections.
    pub sections: Vec<Section>,
}

impl Coff {
    /// Whether `bytes` start with the COFF magic.
    pub fn is_present(bytes: &[u8]) -> bool {
        bytes.len() >= 2 && u16::from_be_bytes([bytes[0], bytes[1]]) == MAGIC
    }

    /// Decode the headers.
    ///
    /// # Errors
    ///
    /// The magic is missing or a header is cut short.
    pub fn parse(bytes: &[u8]) -> Result<Coff> {
        if !Coff::is_present(bytes) {
            return Err(Error::Unsupported("no COFF magic".into()));
        }
        if bytes.len() < HEADER_LEN {
            return Err(Error::Truncated("COFF header"));
        }
        let u16be = |at: usize| u16::from_be_bytes([bytes[at], bytes[at + 1]]);
        let u32be = |at: usize| {
            u32::from_be_bytes([bytes[at], bytes[at + 1], bytes[at + 2], bytes[at + 3]])
        };
        let count = usize::from(u16be(2));
        let opt = usize::from(u16be(16));
        let first = HEADER_LEN + opt;
        if bytes.len() < first + count * SECTION_LEN {
            return Err(Error::Truncated("COFF section headers"));
        }
        let entry = (opt >= 20).then(|| u32be(HEADER_LEN + 16));
        let sections = (0..count)
            .map(|i| {
                let at = first + i * SECTION_LEN;
                let raw = &bytes[at..at + 8];
                let end = raw.iter().position(|&b| b == 0).unwrap_or(8);
                let size = u32be(at + 16);
                let offset = u32be(at + 20);
                Section {
                    name: String::from_utf8_lossy(&raw[..end]).into_owned(),
                    address: u32be(at + 12),
                    size,
                    offset,
                    flags: u32be(at + 36),
                    fits: offset == 0 || u64::from(offset) + u64::from(size) <= bytes.len() as u64,
                }
            })
            .collect();
        Ok(Coff {
            symbol_offset: u32be(8),
            symbols: u32be(12),
            flags: u16be(18),
            entry,
            sections,
        })
    }
}
