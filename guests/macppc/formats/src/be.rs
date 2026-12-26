//! Bounds-checked big-endian reads.

use crate::error::{Error, Result};

/// The bytes `at..at + len` of `b`, or [`Error::Truncated`] naming `what`.
pub(crate) fn slice<'a>(
    b: &'a [u8],
    at: usize,
    len: usize,
    what: &'static str,
) -> Result<&'a [u8]> {
    at.checked_add(len)
        .and_then(|end| b.get(at..end))
        .ok_or(Error::Truncated(what))
}

/// The big-endian `u16` at `at`.
pub(crate) fn u16(b: &[u8], at: usize, what: &'static str) -> Result<u16> {
    let s = slice(b, at, 2, what)?;
    Ok(u16::from_be_bytes([s[0], s[1]]))
}

/// The big-endian `u32` at `at`.
pub(crate) fn u32(b: &[u8], at: usize, what: &'static str) -> Result<u32> {
    let s = slice(b, at, 4, what)?;
    Ok(u32::from_be_bytes([s[0], s[1], s[2], s[3]]))
}

/// The four bytes at `at`.
pub(crate) fn tag(b: &[u8], at: usize, what: &'static str) -> Result<[u8; 4]> {
    let s = slice(b, at, 4, what)?;
    Ok([s[0], s[1], s[2], s[3]])
}

/// The NUL-terminated string at `at`, read as Mac Roman bytes mapped to
/// Latin-1 for display (ASCII stays ASCII).
pub(crate) fn cstr(b: &[u8], at: usize, what: &'static str) -> Result<String> {
    let rest = b.get(at..).ok_or(Error::Truncated(what))?;
    let end = rest
        .iter()
        .position(|&c| c == 0)
        .ok_or(Error::Truncated(what))?;
    Ok(text(&rest[..end]))
}

/// Bytes as display text: ASCII as is, other bytes as Latin-1.
pub(crate) fn text(b: &[u8]) -> String {
    b.iter().map(|&c| char::from(c)).collect()
}

/// A fixed-size field holding a NUL-padded string.
pub(crate) fn padded(b: &[u8]) -> String {
    let end = b.iter().position(|&c| c == 0).unwrap_or(b.len());
    text(&b[..end])
}
