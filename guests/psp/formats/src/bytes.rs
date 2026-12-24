use crate::error::{Error, Result};

pub(crate) fn u8_at(b: &[u8], o: usize, what: &'static str) -> Result<u8> {
    b.get(o).copied().ok_or(Error::TooShort(what))
}

pub(crate) fn u16_at(b: &[u8], o: usize, what: &'static str) -> Result<u16> {
    let end = o.checked_add(2).ok_or(Error::TooShort(what))?;
    b.get(o..end)
        .map(|x| u16::from_le_bytes([x[0], x[1]]))
        .ok_or(Error::TooShort(what))
}

pub(crate) fn u32_at(b: &[u8], o: usize, what: &'static str) -> Result<u32> {
    let end = o.checked_add(4).ok_or(Error::TooShort(what))?;
    b.get(o..end)
        .map(|x| u32::from_le_bytes([x[0], x[1], x[2], x[3]]))
        .ok_or(Error::TooShort(what))
}

pub(crate) fn slice<'a>(b: &'a [u8], o: usize, len: usize, what: &'static str) -> Result<&'a [u8]> {
    let end = o.checked_add(len).ok_or(Error::TooShort(what))?;
    b.get(o..end).ok_or(Error::TooShort(what))
}

pub(crate) fn cstr(b: &[u8]) -> String {
    let end = b.iter().position(|&c| c == 0).unwrap_or(b.len());
    String::from_utf8_lossy(&b[..end]).into_owned()
}

pub(crate) fn guard_encrypted(b: &[u8]) -> Result<()> {
    match b.get(..4) {
        Some(b"~PSP") => Err(Error::Encrypted),
        Some(b"~SCE") => Err(Error::SceWrapper),
        _ => Ok(()),
    }
}
