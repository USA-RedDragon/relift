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

/// The NUL-terminated string at `at`.
pub(crate) fn cstr(b: &[u8], at: usize, what: &'static str) -> Result<String> {
    let tail = b.get(at..).ok_or(Error::Range {
        what,
        offset: at as u64,
        len: 1,
    })?;
    let n = tail.iter().position(|&c| c == 0).ok_or(Error::Range {
        what,
        offset: at as u64,
        len: tail.len() as u64 + 1,
    })?;
    Ok(String::from_utf8_lossy(&tail[..n]).into_owned())
}
