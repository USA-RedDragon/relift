//! The MZ stub in front of every NE file.

use crate::error::{Error, Result};
use crate::{le16, le32};

/// Bytes of the MZ header up to and including `e_lfanew`.
pub const MZ_HEADER_LEN: usize = 0x40;

/// The fields of the MZ header the NE reader needs.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Mz {
    /// `e_lfarlc`: offset of the DOS relocation table (0x40 or more in a
    /// file with a new header).
    pub reloc_table: u16,
    /// `e_lfanew`: offset of the NE header.
    pub new_header: u32,
}

/// Read the MZ header.
///
/// coverage: win16/formats mz.signature mz.lfanew mz.lfarlc
pub fn parse(b: &[u8]) -> Result<Mz> {
    if b.len() < MZ_HEADER_LEN {
        return Err(Error::TooShort(b.len()));
    }
    if &b[..2] != b"MZ" {
        return Err(Error::NotMz);
    }
    let new_header = le32(b, 0x3c);
    if (new_header as usize) < MZ_HEADER_LEN || new_header as usize + 2 > b.len() {
        return Err(Error::NewHeaderOutOfRange(new_header));
    }
    Ok(Mz {
        reloc_table: le16(b, 0x18),
        new_header,
    })
}
