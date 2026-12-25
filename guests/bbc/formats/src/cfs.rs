//! Cassette filing system blocks and the files they make up.
//!
//! A block is the sync byte 0x2A, a name of 1 to 10 characters ended by a
//! NUL, the load and execution addresses (32 bits, little-endian), the block
//! number and data length (16 bits), a flag byte (bit 7 last block, bit 6
//! empty block, bit 0 locked), four spare bytes, the header CRC (big-endian,
//! over the name to the spare bytes), the data and, when there is data, the
//! data CRC (big-endian).

use crate::crc16;
use crate::error::{Error, Result};

/// The byte that starts every block.
pub const SYNC: u8 = 0x2A;
/// The longest file name.
pub const NAME_MAX: usize = 10;

/// One tape block.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Block {
    /// The file name.
    pub name: String,
    /// The load address.
    pub load: u32,
    /// The execution address.
    pub exec: u32,
    /// The block number within the file.
    pub number: u16,
    /// The flag byte.
    pub flag: u8,
    /// The data.
    pub data: Vec<u8>,
    /// Whether the header CRC matches.
    pub header_crc_ok: bool,
    /// Whether the data CRC matches (true for a block with no data).
    pub data_crc_ok: bool,
}

impl Block {
    /// Whether this is the file's last block.
    #[must_use]
    pub fn last(&self) -> bool {
        self.flag & 0x80 != 0
    }

    /// Whether the file is locked (can only be `*RUN`).
    #[must_use]
    pub fn locked(&self) -> bool {
        self.flag & 0x01 != 0
    }
}

/// A file assembled from consecutive blocks of one name.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct TapeFile {
    /// The file name.
    pub name: String,
    /// The load address of block 0.
    pub load: u32,
    /// The execution address of block 0.
    pub exec: u32,
    /// The blocks, in tape order.
    pub blocks: usize,
    /// The data of every block, joined.
    pub data: Vec<u8>,
    /// Whether the blocks run 0, 1, 2... and the last one says so.
    pub complete: bool,
    /// Whether every CRC matches.
    pub crc_ok: bool,
    /// Whether the file is locked.
    pub locked: bool,
}

/// Read every block from a byte stream: each starts at the next sync byte.
///
/// # Errors
///
/// A block is cut short by the end of the stream or has a name that never
/// ends.
/// coverage: bbc/formats cfs.block cfs.crc
pub fn blocks(stream: &[u8]) -> Result<Vec<Block>> {
    let mut out = Vec::new();
    let mut at = 0;
    while let Some(off) = stream[at..].iter().position(|&b| b == SYNC) {
        let start = at + off + 1;
        let index = out.len();
        let bad = |why: &str| Error::BadBlock {
            index,
            why: why.to_string(),
        };
        let rest = &stream[start..];
        let nul = rest
            .iter()
            .take(NAME_MAX + 1)
            .position(|&b| b == 0)
            .ok_or_else(|| bad("the name has no end within 10 characters"))?;
        let h = nul + 1;
        let head_len = h + 4 + 4 + 2 + 2 + 1 + 4;
        if rest.len() < head_len + 2 {
            return Err(bad("the header is cut short"));
        }
        let le32 = |i: usize| u32::from_le_bytes([rest[i], rest[i + 1], rest[i + 2], rest[i + 3]]);
        let load = le32(h);
        let exec = le32(h + 4);
        let number = u16::from_le_bytes([rest[h + 8], rest[h + 9]]);
        let len = usize::from(u16::from_le_bytes([rest[h + 10], rest[h + 11]]));
        let flag = rest[h + 12];
        let header_crc = u16::from_be_bytes([rest[head_len], rest[head_len + 1]]);
        let data_at = head_len + 2;
        let (data, data_crc_ok, end) = if len == 0 {
            (Vec::new(), true, data_at)
        } else {
            if rest.len() < data_at + len + 2 {
                return Err(bad("the data is cut short"));
            }
            let data = rest[data_at..data_at + len].to_vec();
            let crc = u16::from_be_bytes([rest[data_at + len], rest[data_at + len + 1]]);
            (data.clone(), crc16(&data) == crc, data_at + len + 2)
        };
        out.push(Block {
            name: rest[..nul].iter().map(|&b| char::from(b)).collect(),
            load,
            exec,
            number,
            flag,
            data,
            header_crc_ok: crc16(&rest[..head_len]) == header_crc,
            data_crc_ok,
        });
        at = start + end;
    }
    Ok(out)
}

/// Group blocks into files: a new file starts at block 0 or a new name.
#[must_use]
/// coverage: bbc/formats cfs.file
pub fn files(blocks: &[Block]) -> Vec<TapeFile> {
    let mut out: Vec<TapeFile> = Vec::new();
    let mut next: u16 = 0;
    let mut open = false;
    let mut ended = false;
    for b in blocks {
        let continues = open && b.number != 0 && out.last().is_some_and(|f| f.name == b.name);
        if !continues {
            if let Some(f) = out.last_mut() {
                f.complete &= ended;
            }
            out.push(TapeFile {
                name: b.name.clone(),
                load: b.load,
                exec: b.exec,
                blocks: 0,
                data: Vec::new(),
                complete: b.number == 0,
                crc_ok: true,
                locked: false,
            });
            next = b.number;
        }
        let Some(f) = out.last_mut() else { continue };
        f.complete &= b.number == next;
        f.crc_ok &= b.header_crc_ok && b.data_crc_ok;
        f.locked |= b.locked();
        f.blocks += 1;
        f.data.extend_from_slice(&b.data);
        next = b.number.wrapping_add(1);
        ended = b.last();
        open = !ended;
    }
    if let Some(f) = out.last_mut() {
        f.complete &= ended;
    }
    out
}
