//! Bounds-checked little-endian reads.

use crate::error::{Error, Result};

pub(crate) fn slice<'a>(b: &'a [u8], o: usize, len: usize, what: &'static str) -> Result<&'a [u8]> {
    let end = o.checked_add(len).ok_or(Error::TooShort(what))?;
    b.get(o..end).ok_or(Error::TooShort(what))
}

pub(crate) fn u8_at(b: &[u8], o: usize, what: &'static str) -> Result<u8> {
    b.get(o).copied().ok_or(Error::TooShort(what))
}

pub(crate) fn u16_at(b: &[u8], o: usize, what: &'static str) -> Result<u16> {
    let s = slice(b, o, 2, what)?;
    Ok(u16::from_le_bytes([s[0], s[1]]))
}

pub(crate) fn u32_at(b: &[u8], o: usize, what: &'static str) -> Result<u32> {
    let s = slice(b, o, 4, what)?;
    Ok(u32::from_le_bytes([s[0], s[1], s[2], s[3]]))
}

pub(crate) fn u64_at(b: &[u8], o: usize, what: &'static str) -> Result<u64> {
    let s = slice(b, o, 8, what)?;
    let mut w = [0; 8];
    w.copy_from_slice(s);
    Ok(u64::from_le_bytes(w))
}

pub(crate) fn cstr(b: &[u8]) -> String {
    let end = b.iter().position(|&c| c == 0).unwrap_or(b.len());
    String::from_utf8_lossy(&b[..end]).into_owned()
}
