//! The 2IMG container: a 64-byte header, then the image data, an optional
//! comment and an optional creator block.

use crate::error::{Error, Result};

/// The header size this reader takes.
pub const HEADER_LEN: usize = 64;

/// The data format field.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum DataFormat {
    /// Sectors in DOS 3.3 order.
    Dos,
    /// Sectors in ProDOS order.
    Prodos,
    /// Nibblized tracks.
    Nib,
}

impl DataFormat {
    /// The name used in output.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            DataFormat::Dos => "dos",
            DataFormat::Prodos => "prodos",
            DataFormat::Nib => "nib",
        }
    }
}

/// A parsed 2IMG header and its places in the file.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct TwoImg {
    /// The four-character creator id.
    pub creator: String,
    /// The header size field.
    pub header_size: u16,
    /// The format version.
    pub version: u16,
    /// The data format.
    pub format: DataFormat,
    /// Whether the image is locked.
    pub locked: bool,
    /// The DOS volume number when the flags say it is valid.
    pub dos_volume: Option<u8>,
    /// 512-byte blocks (ProDOS order), or 0.
    pub blocks: u32,
    /// Offset of the image data.
    pub data_offset: usize,
    /// Length of the image data.
    pub data_len: usize,
    /// The comment, when there is one.
    pub comment: Option<String>,
    /// The creator-specific block's offset and length, when present.
    pub creator_block: Option<(usize, usize)>,
}

fn le32(b: &[u8], at: usize) -> u32 {
    u32::from_le_bytes([b[at], b[at + 1], b[at + 2], b[at + 3]])
}

fn check(what: &str, off: u64, len: u64, file_len: usize) -> Result<()> {
    if off.checked_add(len).is_none_or(|e| e > file_len as u64) {
        return Err(Error::Bounds {
            what: what.to_string(),
            offset: off,
            len,
            file_len: file_len as u64,
        });
    }
    Ok(())
}

impl TwoImg {
    /// Whether `bytes` start with the 2IMG magic.
    #[must_use]
    pub fn is_2img(bytes: &[u8]) -> bool {
        bytes.starts_with(b"2IMG")
    }

    /// Parse and bounds-check a 2IMG file.
    ///
    /// # Errors
    ///
    /// The header is short, a field is out of range, or the data, comment or
    /// creator block lies outside the file.
    pub fn parse(bytes: &[u8]) -> Result<TwoImg> {
        if !TwoImg::is_2img(bytes) {
            return Err(Error::Malformed("not a 2IMG file".into()));
        }
        if bytes.len() < HEADER_LEN {
            return Err(Error::Malformed("shorter than the 2IMG header".into()));
        }
        let header_size = u16::from_le_bytes([bytes[8], bytes[9]]);
        if usize::from(header_size) < HEADER_LEN {
            return Err(Error::Malformed(format!("header size {header_size}")));
        }
        let format = match le32(bytes, 12) {
            0 => DataFormat::Dos,
            1 => DataFormat::Prodos,
            2 => DataFormat::Nib,
            n => return Err(Error::Unsupported(format!("2IMG data format {n}"))),
        };
        let flags = le32(bytes, 16);
        let blocks = le32(bytes, 20);
        let data_offset = le32(bytes, 24);
        let mut data_len = le32(bytes, 28);
        if data_len == 0 && blocks != 0 {
            data_len = blocks.saturating_mul(512);
        }
        check(
            "data",
            u64::from(data_offset),
            u64::from(data_len),
            bytes.len(),
        )?;
        check("header", 0, u64::from(header_size), bytes.len())?;
        let (co, cl) = (le32(bytes, 32), le32(bytes, 36));
        let comment = if cl != 0 {
            check("comment", u64::from(co), u64::from(cl), bytes.len())?;
            Some(String::from_utf8_lossy(&bytes[co as usize..(co + cl) as usize]).into_owned())
        } else {
            None
        };
        let (ro, rl) = (le32(bytes, 40), le32(bytes, 44));
        let creator_block = if rl != 0 {
            check("creator block", u64::from(ro), u64::from(rl), bytes.len())?;
            Some((ro as usize, rl as usize))
        } else {
            None
        };
        Ok(TwoImg {
            creator: String::from_utf8_lossy(&bytes[4..8]).into_owned(),
            header_size,
            version: u16::from_le_bytes([bytes[10], bytes[11]]),
            format,
            locked: flags & 0x8000_0000 != 0,
            dos_volume: (flags & 0x100 != 0).then_some((flags & 0xFF) as u8),
            blocks,
            data_offset: data_offset as usize,
            data_len: data_len as usize,
            comment,
            creator_block,
        })
    }

    /// The image data of `bytes`, which must be the file this was parsed from.
    #[must_use]
    pub fn data<'a>(&self, bytes: &'a [u8]) -> &'a [u8] {
        &bytes[self.data_offset..self.data_offset + self.data_len]
    }
}
