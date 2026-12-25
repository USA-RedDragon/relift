//! TRS-80 DOS `/CMD` load modules: a stream of records, each a type byte,
//! a length byte and that many bytes. A load block (type `0x01`) counts its
//! two address bytes in the length, so lengths 0, 1 and 2 stand for 256,
//! 257 and 258; a transfer address record (type `0x02`) ends the module.

use crate::error::{Error, Result};

/// Object code: a load address and the bytes that go there.
pub const LOAD_BLOCK: u8 = 0x01;
/// The transfer (entry) address; the last record of a module.
pub const TRANSFER: u8 = 0x02;
/// The end of a partitioned data set member.
pub const PDS_MEMBER_END: u8 = 0x04;
/// The load module header: the module's name.
pub const MODULE_HEADER: u8 = 0x05;
/// A partitioned data set header.
pub const PDS_HEADER: u8 = 0x06;
/// A patch name header.
pub const PATCH_NAME: u8 = 0x07;
/// An ISAM directory entry.
pub const ISAM_ENTRY: u8 = 0x08;
/// The end of an ISAM directory entry.
pub const ISAM_END: u8 = 0x0A;
/// A partitioned data set directory entry.
pub const PDS_ENTRY: u8 = 0x0C;
/// The end of a partitioned data set directory entry.
pub const PDS_ENTRY_END: u8 = 0x0E;
/// A yanked load block.
pub const YANKED_BLOCK: u8 = 0x10;
/// A copyright block of text.
pub const COPYRIGHT: u8 = 0x1F;

/// The name the format documents give a record type.
pub fn record_name(kind: u8) -> &'static str {
    match kind {
        LOAD_BLOCK => "load block",
        TRANSFER => "transfer address",
        PDS_MEMBER_END => "end of partitioned data set member",
        MODULE_HEADER => "load module header",
        PDS_HEADER => "partitioned data set header",
        PATCH_NAME => "patch name header",
        ISAM_ENTRY => "ISAM directory entry",
        ISAM_END => "end of ISAM directory entry",
        PDS_ENTRY => "partitioned data set directory entry",
        PDS_ENTRY_END => "end of partitioned data set directory entry",
        YANKED_BLOCK => "yanked load block",
        COPYRIGHT => "copyright block",
        _ => "comment",
    }
}

/// One load block.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Block {
    /// The load address.
    pub address: u16,
    /// The bytes loaded there.
    pub data: Vec<u8>,
}

/// One record other than a load block, as stored.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Record {
    /// The type byte.
    pub kind: u8,
    /// The offset of the type byte in the file.
    pub offset: usize,
    /// The record's bytes after the length byte.
    pub data: Vec<u8>,
}

/// A parsed load module.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Cmd {
    /// The load blocks in file order.
    pub blocks: Vec<Block>,
    /// The transfer address, when the module has one.
    pub transfer: Option<u16>,
    /// The name of the load module header, when present.
    pub name: Option<String>,
    /// The text of the copyright blocks.
    pub copyright: Vec<String>,
    /// Every record that is not a load block, in file order.
    pub records: Vec<Record>,
    /// Bytes after the transfer address record.
    pub trailing: usize,
}

fn text(bytes: &[u8]) -> String {
    bytes
        .iter()
        .map(|&b| {
            if (0x20..0x7F).contains(&b) {
                b as char
            } else {
                ' '
            }
        })
        .collect::<String>()
        .trim_end()
        .to_string()
}

impl Cmd {
    /// Parse a load module.
    ///
    /// # Errors
    ///
    /// The file is empty, a record runs past the end, or a load block or
    /// transfer record is too short to hold its address.
    pub fn parse(bytes: &[u8]) -> Result<Cmd> {
        if bytes.is_empty() {
            return Err(Error::Empty);
        }
        let mut cmd = Cmd::default();
        let mut at = 0;
        while at < bytes.len() {
            let kind = bytes[at];
            let Some(&len) = bytes.get(at + 1) else {
                return Err(Error::Truncated("CMD record length"));
            };
            let start = at + 2;
            if kind == LOAD_BLOCK {
                let total = match len {
                    0..=2 => usize::from(len) + 256,
                    n => usize::from(n),
                };
                let end = start + total;
                if end > bytes.len() {
                    return Err(Error::Truncated("CMD load block"));
                }
                let address = u16::from_le_bytes([bytes[start], bytes[start + 1]]);
                cmd.blocks.push(Block {
                    address,
                    data: bytes[start + 2..end].to_vec(),
                });
                at = end;
                continue;
            }
            let end = start + usize::from(len);
            if end > bytes.len() {
                return Err(Error::Truncated("CMD record"));
            }
            let data = bytes[start..end].to_vec();
            match kind {
                TRANSFER => {
                    if data.len() < 2 {
                        return Err(Error::Malformed(format!(
                            "transfer address record of {} bytes",
                            data.len()
                        )));
                    }
                    cmd.transfer = Some(u16::from_le_bytes([data[0], data[1]]));
                }
                MODULE_HEADER => cmd.name = Some(text(&data)),
                COPYRIGHT => cmd.copyright.push(text(&data)),
                _ => {}
            }
            cmd.records.push(Record {
                kind,
                offset: at,
                data,
            });
            at = end;
            if kind == TRANSFER {
                cmd.trailing = bytes.len() - at;
                break;
            }
        }
        Ok(cmd)
    }

    /// The lowest and highest address the blocks load, inclusive.
    pub fn span(&self) -> Option<(u16, u16)> {
        let mut lo = u32::MAX;
        let mut hi = 0u32;
        for b in self.blocks.iter().filter(|b| !b.data.is_empty()) {
            let s = u32::from(b.address);
            lo = lo.min(s);
            hi = hi.max((s + b.data.len() as u32 - 1).min(0xFFFF));
        }
        (lo != u32::MAX).then_some((lo as u16, hi as u16))
    }

    /// The 64 KiB address space after every block is loaded in file
    /// order, `fill` everywhere else; a block past `0xFFFF` wraps.
    pub fn memory(&self, fill: u8) -> Vec<u8> {
        let mut m = vec![fill; 0x10000];
        for b in &self.blocks {
            for (i, &v) in b.data.iter().enumerate() {
                m[(usize::from(b.address) + i) & 0xFFFF] = v;
            }
        }
        m
    }
}
