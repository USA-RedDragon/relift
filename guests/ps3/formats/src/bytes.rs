//! Big-endian field reads with bounds checks.

use crate::error::{Error, Result};

pub(crate) fn slice<'a>(
    b: &'a [u8],
    at: usize,
    len: usize,
    what: &'static str,
) -> Result<&'a [u8]> {
    at.checked_add(len)
        .and_then(|end| b.get(at..end))
        .ok_or(Error::Range {
            what,
            offset: at as u64,
            len: len as u64,
        })
}

pub(crate) fn u8_at(b: &[u8], at: usize, what: &'static str) -> Result<u8> {
    Ok(slice(b, at, 1, what)?[0])
}

pub(crate) fn u16_at(b: &[u8], at: usize, what: &'static str) -> Result<u16> {
    let s = slice(b, at, 2, what)?;
    Ok(u16::from_be_bytes([s[0], s[1]]))
}

pub(crate) fn u32_at(b: &[u8], at: usize, what: &'static str) -> Result<u32> {
    let s = slice(b, at, 4, what)?;
    Ok(u32::from_be_bytes([s[0], s[1], s[2], s[3]]))
}

pub(crate) fn u64_at(b: &[u8], at: usize, what: &'static str) -> Result<u64> {
    let s = slice(b, at, 8, what)?;
    let mut a = [0; 8];
    a.copy_from_slice(s);
    Ok(u64::from_be_bytes(a))
}
