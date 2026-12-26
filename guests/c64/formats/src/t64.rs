//! T64 tape containers: a 64-byte header, 32-byte directory records and the
//! file bodies. Records whose end address is the well-known bad constant
//! `$C3C6` (written by an early converter) get their length from the next
//! body's offset or the end of the file instead.

use crate::error::{Error, Result};
use crate::petscii;
use crate::prg::Prg;

/// The bad end address an early converter wrote into every record.
pub const BAD_END: u16 = 0xC3C6;

/// One T64 directory record with its file.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Entry {
    /// The entry type: 1 is a normal tape file.
    pub kind: u8,
    /// The CBM file type byte (`$82` PRG, `$81` SEQ).
    pub cbm_type: u8,
    /// The load address.
    pub start: u16,
    /// The end address as the record states it.
    pub end: u16,
    /// The body's offset in the container.
    pub offset: u32,
    /// The file name, without padding.
    pub name: Vec<u8>,
    /// The body bytes.
    pub data: Vec<u8>,
    /// The length was taken from the layout, not from the end address.
    pub fixed_len: bool,
}

impl Entry {
    /// The entry as a program loading at its start address.
    #[must_use]
    pub fn prg(&self) -> Prg {
        Prg {
            load: self.start,
            data: self.data.clone(),
        }
    }
}

/// A T64 container.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct T64 {
    /// The format version (`$0100`, `$0101`, `$0200`).
    pub version: u16,
    /// The directory size in records.
    pub max_entries: u16,
    /// The tape description, without padding.
    pub description: Vec<u8>,
    /// The used records, in directory order.
    pub entries: Vec<Entry>,
}

const HEADER: usize = 64;
const RECORD: usize = 32;

impl T64 {
    /// Read a T64.
    ///
    /// # Errors
    ///
    /// The header is short or unsigned, or a record points outside the file.
    pub fn parse(bytes: &[u8]) -> Result<T64> {
        Error::need("T64", HEADER, bytes.len())?;
        if !bytes.starts_with(b"C64") {
            return Err(Error::Signature("T64"));
        }
        let le16 = |at: usize| u16::from_le_bytes([bytes[at], bytes[at + 1]]);
        let version = le16(32);
        let max_entries = le16(34).max(1);
        let description = petscii::trim(&bytes[40..64], true);
        let dir_end = HEADER + usize::from(max_entries) * RECORD;
        Error::need("T64", dir_end, bytes.len())?;
        let mut raw = Vec::new();
        for i in 0..usize::from(max_entries) {
            let r = &bytes[HEADER + i * RECORD..HEADER + (i + 1) * RECORD];
            if r[0] == 0 {
                continue;
            }
            let start = u16::from_le_bytes([r[2], r[3]]);
            let end = u16::from_le_bytes([r[4], r[5]]);
            let offset = u32::from_le_bytes([r[8], r[9], r[10], r[11]]);
            if offset as usize > bytes.len() {
                return Err(Error::malformed(
                    "T64",
                    format!("record {i} starts at {offset}, past the end"),
                ));
            }
            raw.push((
                r[0],
                r[1],
                start,
                end,
                offset,
                petscii::trim(&r[16..32], true),
            ));
        }
        let mut offsets: Vec<u32> = raw.iter().map(|e| e.4).collect();
        offsets.sort_unstable();
        let mut entries = Vec::new();
        for (kind, cbm_type, start, end, offset, name) in raw {
            let stated = usize::from(end.wrapping_sub(start));
            let next = offsets
                .iter()
                .copied()
                .find(|&o| o > offset)
                .map_or(bytes.len(), |o| o as usize);
            let room = next - offset as usize;
            let (len, fixed_len) = if end == BAD_END || end <= start || stated > room {
                (room, true)
            } else {
                (stated, false)
            };
            if len > 0x1_0000 - usize::from(start) {
                return Err(Error::malformed(
                    "T64",
                    format!("{len} bytes at ${start:04X} run past $FFFF"),
                ));
            }
            let data = bytes[offset as usize..offset as usize + len].to_vec();
            entries.push(Entry {
                kind,
                cbm_type,
                start,
                end,
                offset,
                name,
                data,
                fixed_len,
            });
        }
        Ok(T64 {
            version,
            max_entries,
            description,
            entries,
        })
    }
}
