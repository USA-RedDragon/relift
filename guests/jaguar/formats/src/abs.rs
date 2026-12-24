//! DRI ABS executables: magic `$601A` (28-byte header) or `$601B` (36-byte
//! header), all fields big-endian.

use crate::error::{Error, Result};

/// The `$601A` header length.
pub const HEADER_601A: usize = 28;
/// The `$601B` header length.
pub const HEADER_601B: usize = 36;

/// A decoded ABS header.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Abs {
    /// Whether the magic is `$601B`.
    pub long_header: bool,
    /// Text segment size in bytes.
    pub text: u32,
    /// Data segment size in bytes.
    pub data: u32,
    /// Bss size in bytes.
    pub bss: u32,
    /// Symbol table size in bytes.
    pub symbols: u32,
    /// The address the text loads at, which is also the entry.
    pub text_start: u32,
    /// The data start address of a `$601B` header, if any.
    pub data_start: Option<u32>,
    /// The bss start address of a `$601B` header, if any.
    pub bss_start: Option<u32>,
    /// Offset of the text in the file.
    pub payload_offset: usize,
    /// Whether text and data fit in the bytes present.
    pub fits: bool,
}

impl Abs {
    /// Whether `bytes` start with an ABS magic.
    pub fn is_present(bytes: &[u8]) -> bool {
        matches!(bytes, [0x60, 0x1A | 0x1B, ..])
    }

    /// Decode the header.
    ///
    /// # Errors
    ///
    /// The magic is missing or the header is cut short.
    pub fn parse(bytes: &[u8]) -> Result<Abs> {
        if !Abs::is_present(bytes) {
            return Err(Error::Unsupported("no ABS magic".into()));
        }
        let long_header = bytes[1] == 0x1B;
        let len = if long_header {
            HEADER_601B
        } else {
            HEADER_601A
        };
        if bytes.len() < len {
            return Err(Error::Truncated("ABS header"));
        }
        let u32be = |at: usize| {
            u32::from_be_bytes([bytes[at], bytes[at + 1], bytes[at + 2], bytes[at + 3]])
        };
        let text = u32be(2);
        let data = u32be(6);
        let need = (len as u64) + u64::from(text) + u64::from(data);
        Ok(Abs {
            long_header,
            text,
            data,
            bss: u32be(10),
            symbols: u32be(14),
            text_start: u32be(22),
            data_start: long_header.then(|| u32be(28)),
            bss_start: long_header.then(|| u32be(32)),
            payload_offset: len,
            fits: need <= bytes.len() as u64,
        })
    }
}
