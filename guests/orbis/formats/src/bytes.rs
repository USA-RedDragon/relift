//! Little-endian field reads with bounds checks.

use crate::error::{Error, Result};

pub(crate) fn slice<'a>(b: &'a [u8], at: u64, len: u64, what: &'static str) -> Result<&'a [u8]> {
    let range = Error::Range {
        what,
        offset: at,
        len,
    };
    let start = usize::try_from(at).map_err(|_| range.clone())?;
    let n = usize::try_from(len).map_err(|_| range.clone())?;
    start
        .checked_add(n)
        .and_then(|end| b.get(start..end))
        .ok_or(range)
}

pub(crate) fn u16_at(b: &[u8], at: u64, what: &'static str) -> Result<u16> {
    let s = slice(b, at, 2, what)?;
    Ok(u16::from_le_bytes([s[0], s[1]]))
}

pub(crate) fn u32_at(b: &[u8], at: u64, what: &'static str) -> Result<u32> {
    let s = slice(b, at, 4, what)?;
    Ok(u32::from_le_bytes([s[0], s[1], s[2], s[3]]))
}

pub(crate) fn u64_at(b: &[u8], at: u64, what: &'static str) -> Result<u64> {
    let s = slice(b, at, 8, what)?;
    let mut a = [0; 8];
    a.copy_from_slice(s);
    Ok(u64::from_le_bytes(a))
}

pub(crate) fn cstr_at(b: &[u8], at: u64, what: &'static str) -> Result<String> {
    let rest = slice(b, at, (b.len() as u64).saturating_sub(at), what)?;
    let end = rest.iter().position(|&c| c == 0).ok_or(Error::Range {
        what,
        offset: at,
        len: rest.len() as u64 + 1,
    })?;
    Ok(String::from_utf8_lossy(&rest[..end]).into_owned())
}
