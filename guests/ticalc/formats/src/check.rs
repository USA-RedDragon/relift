//! Checksums and byte readers shared by the file readers.

use crate::error::{Error, Result};

/// The low 16 bits of the sum of `bytes`: the checksum of every TI file part.
#[must_use]
pub fn sum16(bytes: &[u8]) -> u16 {
    bytes
        .iter()
        .fold(0u16, |a, b| a.wrapping_add(u16::from(*b)))
}

pub(crate) fn le16(b: &[u8], at: usize, what: &'static str) -> Result<u16> {
    let s = b.get(at..at + 2).ok_or(Error::Truncated(what))?;
    Ok(u16::from_le_bytes([s[0], s[1]]))
}

pub(crate) fn le32(b: &[u8], at: usize, what: &'static str) -> Result<u32> {
    let s = b.get(at..at + 4).ok_or(Error::Truncated(what))?;
    Ok(u32::from_le_bytes([s[0], s[1], s[2], s[3]]))
}

pub(crate) fn slice<'a>(
    b: &'a [u8],
    at: usize,
    len: usize,
    what: &'static str,
) -> Result<&'a [u8]> {
    at.checked_add(len)
        .and_then(|e| b.get(at..e))
        .ok_or(Error::Truncated(what))
}

pub(crate) fn name(b: &[u8]) -> String {
    let end = b.iter().position(|c| *c == 0).unwrap_or(b.len());
    String::from_utf8_lossy(&b[..end]).into_owned()
}
