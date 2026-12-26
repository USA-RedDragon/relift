use crate::error::{Error, Result};

pub(crate) fn be16(b: &[u8], o: usize, what: &'static str) -> Result<u16> {
    b.get(o..o + 2)
        .map(|s| u16::from_be_bytes([s[0], s[1]]))
        .ok_or(Error::Truncated(what))
}

pub(crate) fn be32(b: &[u8], o: usize, what: &'static str) -> Result<u32> {
    b.get(o..o + 4)
        .map(|s| u32::from_be_bytes([s[0], s[1], s[2], s[3]]))
        .ok_or(Error::Truncated(what))
}

pub(crate) fn tag(b: &[u8], o: usize, what: &'static str) -> Result<[u8; 4]> {
    b.get(o..o + 4)
        .map(|s| [s[0], s[1], s[2], s[3]])
        .ok_or(Error::Truncated(what))
}

pub(crate) fn pstring(b: &[u8], o: usize, what: &'static str) -> Result<(String, usize)> {
    let len = *b.get(o).ok_or(Error::Truncated(what))? as usize;
    let s = b.get(o + 1..o + 1 + len).ok_or(Error::Truncated(what))?;
    Ok((fs_mac::mac_roman::mac_roman_to_utf8(s), o + 1 + len))
}

pub(crate) fn fixed_pstring(b: &[u8], o: usize, cap: usize, what: &'static str) -> Result<String> {
    let area = b.get(o..o + cap).ok_or(Error::Truncated(what))?;
    let len = (area[0] as usize).min(cap - 1);
    Ok(fs_mac::mac_roman::mac_roman_to_utf8(&area[1..1 + len]))
}

pub(crate) fn code_str(t: [u8; 4]) -> String {
    let bytes: Vec<u8> = t.iter().map(|&b| if b < 0x20 { b' ' } else { b }).collect();
    fs_mac::mac_roman::mac_roman_to_utf8(&bytes)
}
