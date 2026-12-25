//! `PARAM.SFO`.
//!
//! Header: the bytes `00 50 53 46` (NUL then `PSF`), a version word (`0x101`),
//! the offset of the key table, the offset of the data table and the entry
//! count. Then one 16-byte index entry per key: key offset (`u16`, from the
//! key table), format (`u16`: `0x0004` UTF-8 without terminator, `0x0204`
//! UTF-8 with terminator, `0x0404` `u32`), used length, maximum length and
//! data offset (`u32` each, from the data table). Keys are NUL-terminated
//! ASCII names such as `TITLE`, `DISC_ID`, `CATEGORY`, `PSP_SYSTEM_VER`.

use std::fmt;

/// A failure to read a `PARAM.SFO`.
#[derive(Debug, PartialEq, Eq)]
#[non_exhaustive]
pub enum Error {
    /// The input ends before the named structure does.
    TooShort(&'static str),
    /// The magic of the named structure is wrong.
    BadMagic(&'static str),
    /// The structure is malformed.
    Invalid(&'static str),
}

/// The result type of the SFO reader.
pub type Result<T> = std::result::Result<T, Error>;

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::TooShort(what) => write!(f, "truncated {what}"),
            Error::BadMagic(what) => write!(f, "bad magic in {what}"),
            Error::Invalid(why) => write!(f, "invalid: {why}"),
        }
    }
}

impl std::error::Error for Error {}

fn slice<'a>(b: &'a [u8], o: usize, len: usize, what: &'static str) -> Result<&'a [u8]> {
    let end = o.checked_add(len).ok_or(Error::TooShort(what))?;
    b.get(o..end).ok_or(Error::TooShort(what))
}

fn u16_at(b: &[u8], o: usize, what: &'static str) -> Result<u16> {
    let s = slice(b, o, 2, what)?;
    Ok(u16::from_le_bytes([s[0], s[1]]))
}

fn u32_at(b: &[u8], o: usize, what: &'static str) -> Result<u32> {
    let s = slice(b, o, 4, what)?;
    Ok(u32::from_le_bytes([s[0], s[1], s[2], s[3]]))
}

fn cstr(b: &[u8]) -> String {
    let end = b.iter().position(|&c| c == 0).unwrap_or(b.len());
    String::from_utf8_lossy(&b[..end]).into_owned()
}

/// A value of one entry.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Value {
    /// A UTF-8 string (format `0x0004` or `0x0204`), terminator removed.
    Str(String),
    /// A 32-bit integer (format `0x0404`).
    Int(u32),
    /// Bytes of a format this reader does not know.
    Raw(u16, Vec<u8>),
}

/// A parsed `PARAM.SFO`.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Sfo {
    /// The version word.
    pub version: u32,
    /// The entries in index order.
    pub entries: Vec<(String, Value)>,
}

impl Sfo {
    /// Parses an SFO.
    ///
    /// # Errors
    ///
    /// The bytes are not an SFO.
    pub fn parse(b: &[u8]) -> Result<Self> {
        if b.len() < 20 {
            return Err(Error::TooShort("SFO header"));
        }
        if b[..4] != *b"\0PSF" {
            return Err(Error::BadMagic("SFO"));
        }
        let version = u32_at(b, 4, "SFO header")?;
        let keys = u32_at(b, 8, "SFO header")? as usize;
        let data = u32_at(b, 12, "SFO header")? as usize;
        let count = u32_at(b, 16, "SFO header")? as usize;
        if keys > b.len() || data > b.len() {
            return Err(Error::Invalid("SFO table offsets outside the file"));
        }
        let mut entries = Vec::new();
        for i in 0..count {
            let e = 20 + 16 * i;
            let key_off = usize::from(u16_at(b, e, "SFO index")?);
            let fmt = u16_at(b, e + 2, "SFO index")?;
            let len = u32_at(b, e + 4, "SFO index")? as usize;
            let max = u32_at(b, e + 8, "SFO index")? as usize;
            let off = u32_at(b, e + 12, "SFO index")? as usize;
            if len > max {
                return Err(Error::Invalid("SFO entry longer than its maximum"));
            }
            let key = cstr(b.get(keys + key_off..).ok_or(Error::TooShort("SFO key"))?);
            let raw = slice(b, data + off, len, "SFO data")?;
            let value = match fmt {
                0x0004 | 0x0204 => Value::Str(cstr(raw)),
                0x0404 if len == 4 => Value::Int(u32_at(raw, 0, "SFO data")?),
                _ => Value::Raw(fmt, raw.to_vec()),
            };
            entries.push((key, value));
        }
        Ok(Self { version, entries })
    }

    /// The value of a key.
    pub fn get(&self, key: &str) -> Option<&Value> {
        self.entries.iter().find(|(k, _)| k == key).map(|(_, v)| v)
    }

    /// A string value.
    pub fn str(&self, key: &str) -> Option<&str> {
        match self.get(key)? {
            Value::Str(s) => Some(s),
            _ => None,
        }
    }

    /// An integer value.
    pub fn int(&self, key: &str) -> Option<u32> {
        match self.get(key)? {
            Value::Int(n) => Some(*n),
            _ => None,
        }
    }
}
