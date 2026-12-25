//! JV3 disk images: a header block of 2901 three-byte sector entries
//! (track, sector, flags) and a write-protect byte, 0x2200 bytes in all,
//! then the sector data in entry order with no marks or gaps. A second
//! header block may follow the data of the first.
//!
//! The flag byte: bit 7 double density, bits 6-5 the data address mark,
//! bit 4 the side, bit 3 a CRC error, bit 2 a non-IBM sector, bits 1-0 the
//! size. A used entry's size code is the IBM code xor 1 (128 bytes = 1,
//! 256 = 0, 512 = 3, 1024 = 2); a free entry (track `0xFF`) uses xor 2.

use crate::disk::{Dam, Sector};
use crate::error::{Error, Result};

/// Entries in one header block.
pub const ENTRIES: usize = 2901;
/// The offset of the write-protect byte in a header block.
pub const WRITE_PROTECT: usize = ENTRIES * 3;
/// The length of a header block.
pub const HEADER_LEN: usize = 0x2200;
/// The track of a free entry.
pub const FREE: u8 = 0xFF;

/// Double density (MFM).
pub const FLAG_DENSITY: u8 = 0x80;
/// The data address mark bits.
pub const FLAG_DAM: u8 = 0x60;
/// Side 1.
pub const FLAG_SIDE: u8 = 0x10;
/// The sector was read with a CRC error.
pub const FLAG_CRC_ERROR: u8 = 0x08;
/// A non-IBM sector (a WD1771 length the size code cannot give).
pub const FLAG_NON_IBM: u8 = 0x04;
/// The size code bits.
pub const FLAG_SIZE: u8 = 0x03;

/// The data length of an entry's flags: used entries xor the IBM size
/// code with 1, free entries with 2.
pub fn sector_len(flags: u8, free: bool) -> usize {
    let code = (flags & FLAG_SIZE) ^ if free { 2 } else { 1 };
    128 << code
}

/// The data address mark of a used entry's flags.
pub fn dam(flags: u8) -> Dam {
    let bits = flags & FLAG_DAM;
    if flags & FLAG_DENSITY != 0 {
        if bits == 0x20 {
            Dam::Deleted
        } else {
            Dam::Normal
        }
    } else {
        match bits {
            0x20 => Dam::Fa,
            0x40 => Dam::F9,
            0x60 => Dam::Deleted,
            _ => Dam::Normal,
        }
    }
}

/// One header block.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Block {
    /// The offset of the header block in the image.
    pub offset: usize,
    /// The write-protect byte: `0xFF` writable, `0` protected.
    pub write_protect: u8,
    /// Used entries.
    pub used: usize,
}

/// A JV3 image.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Jv3 {
    /// The header blocks, one or two.
    pub blocks: Vec<Block>,
    /// Every used sector in entry order.
    pub sectors: Vec<Sector>,
    /// Sectors flagged non-IBM, whose real length is unknown.
    pub non_ibm: usize,
}

impl Jv3 {
    /// Whether the image is write protected (first header's byte is 0).
    pub fn write_protected(&self) -> bool {
        self.blocks.first().is_some_and(|b| b.write_protect == 0)
    }

    /// Parse a JV3 image.
    ///
    /// # Errors
    ///
    /// The image is shorter than a header block, its write-protect byte is
    /// not `0` or `0xFF`, or a used entry's data runs past the end.
    pub fn parse(bytes: &[u8]) -> Result<Jv3> {
        if bytes.is_empty() {
            return Err(Error::Empty);
        }
        if bytes.len() < HEADER_LEN {
            return Err(Error::Truncated("JV3 header block"));
        }
        let mut jv3 = Jv3 {
            blocks: Vec::new(),
            sectors: Vec::new(),
            non_ibm: 0,
        };
        let mut at = 0;
        while jv3.blocks.len() < 2 && at + HEADER_LEN <= bytes.len() {
            let head = &bytes[at..at + HEADER_LEN];
            let wp = head[WRITE_PROTECT];
            if wp != 0 && wp != 0xFF {
                if jv3.blocks.is_empty() {
                    return Err(Error::Malformed(format!(
                        "JV3 write-protect byte ${wp:02X} is neither 0 nor $FF"
                    )));
                }
                break;
            }
            let mut data = at + HEADER_LEN;
            let mut used = 0;
            let mut full = true;
            for e in head[..WRITE_PROTECT].as_chunks::<3>().0 {
                let (track, sector, flags) = (e[0], e[1], e[2]);
                let free = track == FREE;
                let len = sector_len(flags, free);
                if free {
                    full = false;
                    data += len;
                    continue;
                }
                if data + len > bytes.len() {
                    return Err(Error::Truncated("JV3 sector data"));
                }
                used += 1;
                if flags & FLAG_NON_IBM != 0 {
                    jv3.non_ibm += 1;
                }
                let side = u8::from(flags & FLAG_SIDE != 0);
                jv3.sectors.push(Sector {
                    track,
                    side,
                    id_track: track,
                    id_side: side,
                    sector,
                    size_code: (flags & FLAG_SIZE) ^ 1,
                    double_density: flags & FLAG_DENSITY != 0,
                    dam: dam(flags),
                    id_crc_ok: true,
                    data_crc_ok: flags & FLAG_CRC_ERROR == 0,
                    offset: data,
                    data: bytes[data..data + len].to_vec(),
                });
                data += len;
            }
            jv3.blocks.push(Block {
                offset: at,
                write_protect: wp,
                used,
            });
            if !full {
                break;
            }
            at = data;
        }
        Ok(jv3)
    }
}
