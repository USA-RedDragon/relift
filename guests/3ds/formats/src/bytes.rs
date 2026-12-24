//! Bounds-checked little-endian reads.

use crate::error::{Error, Result};

/// `len` bytes of `bytes` at `offset`.
pub(crate) fn slice<'a>(
    bytes: &'a [u8],
    what: &'static str,
    offset: u64,
    len: u64,
) -> Result<&'a [u8]> {
    let range = offset
        .checked_add(len)
        .filter(|end| *end <= bytes.len() as u64)
        .map(|end| offset as usize..end as usize);
    match range {
        Some(r) => Ok(&bytes[r]),
        None => Err(Error::Range {
            what,
            offset,
            len,
            file_len: bytes.len(),
        }),
    }
}

/// The byte at `at`.
pub(crate) fn u8_at(bytes: &[u8], what: &'static str, at: u64) -> Result<u8> {
    Ok(slice(bytes, what, at, 1)?[0])
}

/// The halfword at `at`.
pub(crate) fn u16_at(bytes: &[u8], what: &'static str, at: u64) -> Result<u16> {
    let b = slice(bytes, what, at, 2)?;
    Ok(u16::from_le_bytes([b[0], b[1]]))
}

/// The word at `at`.
pub(crate) fn u32_at(bytes: &[u8], what: &'static str, at: u64) -> Result<u32> {
    let b = slice(bytes, what, at, 4)?;
    Ok(u32::from_le_bytes([b[0], b[1], b[2], b[3]]))
}

/// The doubleword at `at`.
pub(crate) fn u64_at(bytes: &[u8], what: &'static str, at: u64) -> Result<u64> {
    let b = slice(bytes, what, at, 8)?;
    let mut w = [0; 8];
    w.copy_from_slice(b);
    Ok(u64::from_le_bytes(w))
}

/// A fixed-size array at `at`.
pub(crate) fn array_at<const N: usize>(
    bytes: &[u8],
    what: &'static str,
    at: u64,
) -> Result<[u8; N]> {
    let b = slice(bytes, what, at, N as u64)?;
    let mut w = [0; N];
    w.copy_from_slice(b);
    Ok(w)
}

/// The text up to the first NUL, as Latin-1 characters.
pub(crate) fn ascii(bytes: &[u8]) -> String {
    bytes
        .iter()
        .take_while(|b| **b != 0)
        .map(|b| *b as char)
        .collect()
}

/// The UTF-16LE text up to the first NUL; unpaired surrogates become U+FFFD.
pub(crate) fn utf16(bytes: &[u8]) -> String {
    let units = bytes
        .as_chunks::<2>()
        .0
        .iter()
        .map(|c| u16::from_le_bytes(*c))
        .take_while(|u| *u != 0);
    char::decode_utf16(units)
        .map(|c| c.unwrap_or('\u{fffd}'))
        .collect()
}

/// `value` rounded up to a multiple of the power of two `align`.
pub(crate) fn align_up(value: u64, align: u64) -> u64 {
    value.wrapping_add(align - 1) & !(align - 1)
}
