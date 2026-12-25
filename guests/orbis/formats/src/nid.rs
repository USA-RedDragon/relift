//! NIDs: the 64-bit keys PS4 and PS5 modules import and export symbols
//! by, and the symbol name form `NID#library#module` they are written in.
//!
//! A NID is the first eight bytes of SHA-1 over the symbol name and
//! [`SUFFIX`], read little-endian. Its text form is eleven characters of
//! the console's base64 alphabet ([`ALPHABET`]): the 64 bits, most
//! significant first, then two zero bits. Library and module ids after the
//! `#` signs use the same alphabet as plain base-64 numbers, most
//! significant digit first.

use sha1::{Digest, Sha1};

/// The 16 bytes appended to a symbol name before hashing, a public naming
/// constant of the console's toolchain (not key material).
pub const SUFFIX: [u8; 16] = [
    0x51, 0x8D, 0x64, 0xA6, 0x35, 0xDE, 0xD8, 0xC1, 0xE6, 0xB0, 0x39, 0xB1, 0xC3, 0xE5, 0x52, 0x30,
];

/// The digits of NID text and of library and module ids.
pub const ALPHABET: &[u8; 64] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+-";

/// Length of a NID's text form.
pub const TEXT_LEN: usize = 11;

/// The NID of a symbol name.
/// coverage: orbis/formats nid.hash
pub fn nid(name: &str) -> u64 {
    let mut h = Sha1::new();
    h.update(name.as_bytes());
    h.update(SUFFIX);
    let d = h.finalize();
    let mut a = [0; 8];
    a.copy_from_slice(&d[..8]);
    u64::from_le_bytes(a)
}

fn digit(c: u8) -> Option<u64> {
    ALPHABET.iter().position(|&a| a == c).map(|p| p as u64)
}

/// The text form of a NID.
pub fn encode(nid: u64) -> String {
    let wide = u128::from(nid) << 2;
    (0..TEXT_LEN)
        .map(|i| ALPHABET[((wide >> (6 * (TEXT_LEN - 1 - i))) & 63) as usize] as char)
        .collect()
}

/// The NID a text form names, when it is eleven alphabet characters whose
/// last two bits are zero.
pub fn decode(text: &str) -> Option<u64> {
    let b = text.as_bytes();
    if b.len() != TEXT_LEN {
        return None;
    }
    let mut wide: u128 = 0;
    for &c in b {
        wide = (wide << 6) | u128::from(digit(c)?);
    }
    if wide & 3 != 0 {
        return None;
    }
    u64::try_from(wide >> 2).ok()
}

/// A library or module id written after a `#`.
pub fn decode_id(text: &str) -> Option<u16> {
    if text.is_empty() || text.len() > 3 {
        return None;
    }
    let mut v: u64 = 0;
    for &c in text.as_bytes() {
        v = (v << 6) | digit(c)?;
    }
    u16::try_from(v).ok()
}

/// The text of a library or module id.
pub fn encode_id(id: u16) -> String {
    let mut v = u64::from(id);
    let mut out = Vec::new();
    loop {
        out.push(ALPHABET[(v & 63) as usize]);
        v >>= 6;
        if v == 0 {
            break;
        }
    }
    out.reverse();
    String::from_utf8_lossy(&out).into_owned()
}

/// A symbol name in `NID#library#module` form, split.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct NidName {
    /// The NID.
    pub nid: u64,
    /// The library id.
    pub library: u16,
    /// The module id.
    pub module: u16,
}

impl NidName {
    /// Splits `name`; `None` when it is not in `NID#library#module` form.
    pub fn parse(name: &str) -> Option<NidName> {
        let mut parts = name.split('#');
        let nid = decode(parts.next()?)?;
        let library = decode_id(parts.next()?)?;
        let module = decode_id(parts.next()?)?;
        if parts.next().is_some() {
            return None;
        }
        Some(NidName {
            nid,
            library,
            module,
        })
    }

    /// The name's text form.
    pub fn text(&self) -> String {
        format!(
            "{}#{}#{}",
            encode(self.nid),
            encode_id(self.library),
            encode_id(self.module)
        )
    }
}
