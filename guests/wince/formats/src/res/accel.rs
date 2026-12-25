//! Accelerator tables: 8-byte entries, the last one flagged.

use super::Error;
use super::reader::Reader;

pub const FVIRTKEY: u8 = 0x01;
pub const FNOINVERT: u8 = 0x02;
pub const FSHIFT: u8 = 0x04;
pub const FCONTROL: u8 = 0x08;
pub const FALT: u8 = 0x10;
pub const FLAST: u8 = 0x80;
const MAX_ENTRIES: usize = 1 << 16;

/// One accelerator: flags without the last-entry bit, key and command.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Accel {
    pub flags: u8,
    pub key: u16,
    pub command: u16,
}

/// Decodes a table.
///
/// # Errors
/// [`Error::Truncated`] for a partial entry, [`Error::Malformed`] when the
/// last entry flag never appears, [`Error::Limit`] for too many entries.
pub fn parse(data: &[u8]) -> Result<Vec<Accel>, Error> {
    let mut r = Reader::new(data, "accelerator table");
    let mut out = Vec::new();
    loop {
        if out.len() >= MAX_ENTRIES {
            return Err(Error::Limit {
                what: "accelerators",
            });
        }
        let flags = r.u8()?;
        r.skip(1)?;
        let key = r.u16()?;
        let command = r.u16()?;
        r.skip(2)?;
        out.push(Accel {
            flags: flags & !FLAST,
            key,
            command,
        });
        if flags & FLAST != 0 {
            if r.left() != 0 {
                return Err(r.malformed("data follows the last entry"));
            }
            return Ok(out);
        }
        if r.left() == 0 {
            return Err(r.malformed("the last entry flag is missing"));
        }
    }
}
