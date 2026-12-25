//! The 64-byte QDOS file header, as a directory entry stores it and as the
//! `XTcc` trailer and the ZIP extra field 0xfb4a carry it off the QL.

use crate::error::{Error, Result};

/// The length of a header and of a directory entry.
pub const HEADER_LEN: usize = 64;
/// The longest file name a header holds.
pub const NAME_MAX: usize = 36;

/// The file type byte.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum FileType {
    /// 0: data, loaded with `LBYTES` or read through a channel.
    Data,
    /// 1: an executable job, started with `EXEC`; the data space is set.
    Exec,
    /// 2: a relocatable object file.
    Relocatable,
    /// 3: a loader relocatable file.
    Loader,
    /// 255: a directory.
    Directory,
    /// Any other value.
    Other(u8),
}

impl FileType {
    /// The type of a type byte.
    #[must_use]
    pub fn from_byte(b: u8) -> Self {
        match b {
            0 => FileType::Data,
            1 => FileType::Exec,
            2 => FileType::Relocatable,
            3 => FileType::Loader,
            255 => FileType::Directory,
            n => FileType::Other(n),
        }
    }

    /// The type byte.
    #[must_use]
    pub fn byte(self) -> u8 {
        match self {
            FileType::Data => 0,
            FileType::Exec => 1,
            FileType::Relocatable => 2,
            FileType::Loader => 3,
            FileType::Directory => 255,
            FileType::Other(n) => n,
        }
    }

    /// A short lower-case name.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            FileType::Data => "data",
            FileType::Exec => "exec",
            FileType::Relocatable => "relocatable",
            FileType::Loader => "loader",
            FileType::Directory => "directory",
            FileType::Other(_) => "other",
        }
    }
}

/// A QDOS file header. All fields are big-endian on the medium.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct FileHeader {
    /// The length field as stored: in a directory entry it counts the
    /// 64-byte header in front of the data.
    pub length: u32,
    /// The access byte.
    pub access: u8,
    /// The file type.
    pub kind: FileType,
    /// The data space an executable job asks for.
    pub data_space: u32,
    /// The second information long word.
    pub extra: u32,
    /// The name bytes (QL character set), at most 36.
    pub name: Vec<u8>,
    /// The update date, seconds since 1961-01-01.
    pub update: u32,
    /// The version number.
    pub version: u16,
    /// The file id word.
    pub file_id: u16,
    /// The backup date, seconds since 1961-01-01.
    pub backup: u32,
}

fn be32(b: &[u8], at: usize) -> u32 {
    u32::from_be_bytes([b[at], b[at + 1], b[at + 2], b[at + 3]])
}

fn be16(b: &[u8], at: usize) -> u16 {
    u16::from_be_bytes([b[at], b[at + 1]])
}

impl FileHeader {
    /// Read a header from the first 64 bytes of `b`.
    ///
    /// coverage: ql/formats hdr.fields
    ///
    /// # Errors
    ///
    /// Fewer than 64 bytes, or a name length over 36.
    pub fn parse(b: &[u8]) -> Result<Self> {
        if b.len() < HEADER_LEN {
            return Err(Error::BadHeader(format!("{} bytes, need 64", b.len())));
        }
        let n = usize::from(be16(b, 0x0e));
        if n > NAME_MAX {
            return Err(Error::BadHeader(format!("name length {n} over 36")));
        }
        Ok(FileHeader {
            length: be32(b, 0),
            access: b[4],
            kind: FileType::from_byte(b[5]),
            data_space: be32(b, 6),
            extra: be32(b, 0x0a),
            name: b[0x10..0x10 + n].to_vec(),
            update: be32(b, 0x34),
            version: be16(b, 0x38),
            file_id: be16(b, 0x3a),
            backup: be32(b, 0x3c),
        })
    }

    /// The 64 header bytes.
    #[must_use]
    pub fn to_bytes(&self) -> [u8; HEADER_LEN] {
        let mut b = [0u8; HEADER_LEN];
        b[0..4].copy_from_slice(&self.length.to_be_bytes());
        b[4] = self.access;
        b[5] = self.kind.byte();
        b[6..10].copy_from_slice(&self.data_space.to_be_bytes());
        b[0x0a..0x0e].copy_from_slice(&self.extra.to_be_bytes());
        let n = self.name.len().min(NAME_MAX);
        b[0x0e..0x10].copy_from_slice(&(n as u16).to_be_bytes());
        b[0x10..0x10 + n].copy_from_slice(&self.name[..n]);
        b[0x34..0x38].copy_from_slice(&self.update.to_be_bytes());
        b[0x38..0x3a].copy_from_slice(&self.version.to_be_bytes());
        b[0x3a..0x3c].copy_from_slice(&self.file_id.to_be_bytes());
        b[0x3c..0x40].copy_from_slice(&self.backup.to_be_bytes());
        b
    }

    /// The name as text: printable ASCII kept, other bytes as `?`.
    #[must_use]
    pub fn name_text(&self) -> String {
        self.name
            .iter()
            .map(|&c| {
                if (0x20..0x7f).contains(&c) {
                    char::from(c)
                } else {
                    '?'
                }
            })
            .collect()
    }

    /// The data length of a directory entry: the stored length less the
    /// header in front of the data, or 0 when shorter.
    #[must_use]
    pub fn data_len(&self) -> u32 {
        self.length.saturating_sub(HEADER_LEN as u32)
    }
}

/// The data space of a host file that ends with an `XTcc` trailer: the
/// four bytes `XTcc` and a big-endian data space, the last eight bytes.
///
/// coverage: ql/formats hdr.xtcc
#[must_use]
pub fn xtcc(bytes: &[u8]) -> Option<u32> {
    let n = bytes.len();
    if n < 8 || &bytes[n - 8..n - 4] != b"XTcc" {
        return None;
    }
    Some(be32(bytes, n - 4))
}

/// `bytes` with an `XTcc` trailer for `data_space`.
#[must_use]
pub fn with_xtcc(bytes: &[u8], data_space: u32) -> Vec<u8> {
    let mut v = bytes.to_vec();
    v.extend_from_slice(b"XTcc");
    v.extend_from_slice(&data_space.to_be_bytes());
    v
}

/// The extra field id of SMS/QDOS file headers in a ZIP archive.
pub const ZIP_QDOS_ID: u16 = 0xfb4a;

/// The QDOS header in a ZIP entry's extra field, if it has one: the block
/// 0xfb4a with `QZHD`, or `QDOS` and four more bytes, then 64 header bytes.
///
/// coverage: ql/formats hdr.zip
///
/// # Errors
///
/// The block is there but too short or carries an unknown signature.
pub fn zip_extra(extra: &[u8]) -> Result<Option<FileHeader>> {
    let mut at = 0;
    while at + 4 <= extra.len() {
        let id = u16::from_le_bytes([extra[at], extra[at + 1]]);
        let size = usize::from(u16::from_le_bytes([extra[at + 2], extra[at + 3]]));
        let body = extra
            .get(at + 4..at + 4 + size)
            .ok_or_else(|| Error::BadHeader(format!("extra block at {at} runs past the end")))?;
        if id == ZIP_QDOS_ID {
            let skip = match body.get(0..4) {
                Some(b"QZHD") => 4,
                Some(b"QDOS") => 8,
                _ => {
                    return Err(Error::BadHeader(
                        "ZIP QDOS block has no QZHD or QDOS".into(),
                    ));
                }
            };
            let h = body
                .get(skip..)
                .ok_or_else(|| Error::BadHeader("ZIP QDOS block too short".into()))?;
            return FileHeader::parse(h).map(Some);
        }
        at += 4 + size;
    }
    Ok(None)
}
