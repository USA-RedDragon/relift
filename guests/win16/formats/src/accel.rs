//! `RT_ACCELERATOR`: a table of five-byte entries.

use crate::error::Result;
use crate::reader::Reader;

/// One accelerator.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Accel {
    /// Flags without the last-entry bit.
    pub flags: u8,
    /// The key: a virtual key code with `VIRTKEY`, else a character.
    pub key: u16,
    /// The command id.
    pub cmd: u16,
}

impl Accel {
    /// The key is a virtual key code.
    pub const VIRTKEY: u8 = 0x01;
    /// The key does not highlight its menu item.
    pub const NOINVERT: u8 = 0x02;
    /// Shift must be down.
    pub const SHIFT: u8 = 0x04;
    /// Control must be down.
    pub const CONTROL: u8 = 0x08;
    /// Alt must be down.
    pub const ALT: u8 = 0x10;
    /// Marks the last entry of the table.
    pub const LAST: u8 = 0x80;
}

/// Read the entries up to the one marked last.
///
/// coverage: win16/resources 9
pub fn parse(data: &[u8]) -> Result<Vec<Accel>> {
    let mut r = Reader::new(data, "accelerator");
    let mut out = Vec::new();
    loop {
        let flags = r.u8()?;
        let key = r.u16()?;
        let cmd = r.u16()?;
        out.push(Accel {
            flags: flags & !Accel::LAST,
            key,
            cmd,
        });
        if flags & Accel::LAST != 0 {
            return Ok(out);
        }
    }
}
