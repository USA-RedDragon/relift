//! `param.sfo`, the PS4 application parameter file (`sce_sys/param.sfo`):
//! a table of named text and integer values such as `TITLE`, `TITLE_ID`
//! and `CONTENT_ID`. The PS5 keeps the same data in [`crate::param`].
//!
//! The layout, all little-endian: a 20-byte header (magic `\0PSF`, version,
//! key table offset, data table offset, entry count), then 16 bytes per
//! entry (key offset in the key table as u16, format as u16, used length,
//! reserved length, data offset in the data table). Format 0x0204 is a
//! NUL-terminated UTF-8 string, 0x0004 the same without the terminator and
//! 0x0404 a 32-bit integer.

use crate::error::{Error, Result};

/// The magic the file starts with.
pub const MAGIC: [u8; 4] = *b"\0PSF";

/// One value of the table.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Value {
    /// A string (formats 0x0004 and 0x0204), without its terminator.
    Text(String),
    /// A 32-bit integer (format 0x0404).
    Int(u32),
}

/// A parsed `param.sfo`: its entries in table order.
#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub struct Sfo {
    /// The key and value of each entry.
    pub entries: Vec<(String, Value)>,
}

fn bad<T>(what: impl Into<String>) -> Result<T> {
    Err(Error::Sfo(what.into()))
}

fn u16_at(b: &[u8], at: usize) -> Option<u16> {
    Some(u16::from_le_bytes(b.get(at..at + 2)?.try_into().ok()?))
}

fn u32_at(b: &[u8], at: usize) -> Option<u32> {
    Some(u32::from_le_bytes(b.get(at..at + 4)?.try_into().ok()?))
}

impl Sfo {
    /// Reads a `param.sfo`.
    ///
    /// # Errors
    ///
    /// The magic is wrong or an entry points outside the file.
    /// coverage: orbis/formats param.sfo
    pub fn parse(b: &[u8]) -> Result<Sfo> {
        if !b.starts_with(&MAGIC) {
            return bad("not a PSF file (no \\0PSF magic)");
        }
        let (Some(keys), Some(data), Some(count)) = (u32_at(b, 8), u32_at(b, 12), u32_at(b, 16))
        else {
            return bad("truncated header");
        };
        if u64::from(count) * 16 + 20 > b.len() as u64 {
            return bad(format!("{count} entries do not fit in the file"));
        }
        let mut entries = Vec::new();
        for i in 0..count as usize {
            let at = 20 + 16 * i;
            let (Some(key), Some(fmt), Some(len), Some(off)) = (
                u16_at(b, at),
                u16_at(b, at + 2),
                u32_at(b, at + 4),
                u32_at(b, at + 12),
            ) else {
                return bad(format!("entry {i} is truncated"));
            };
            let key_at = keys as usize + usize::from(key);
            let Some(name) = b.get(key_at..).and_then(|k| k.split(|&c| c == 0).next()) else {
                return bad(format!("entry {i}'s key is outside the file"));
            };
            let name = String::from_utf8_lossy(name).into_owned();
            let start = data as usize + off as usize;
            let Some(bytes) = b.get(start..start + len as usize) else {
                return bad(format!("{name}'s value is outside the file"));
            };
            let value = match fmt {
                0x0404 => match bytes.try_into() {
                    Ok(w) => Value::Int(u32::from_le_bytes(w)),
                    Err(_) => return bad(format!("{name} is an integer of {len} bytes")),
                },
                0x0004 | 0x0204 => {
                    let text = bytes.split(|&c| c == 0).next().unwrap_or(bytes);
                    Value::Text(String::from_utf8_lossy(text).into_owned())
                }
                other => return bad(format!("{name} has format {other:#06x}")),
            };
            entries.push((name, value));
        }
        Ok(Sfo { entries })
    }

    /// The value of `key`.
    pub fn get(&self, key: &str) -> Option<&Value> {
        self.entries.iter().find(|(k, _)| k == key).map(|(_, v)| v)
    }

    /// The text value of `key`.
    pub fn text(&self, key: &str) -> Option<&str> {
        match self.get(key)? {
            Value::Text(t) => Some(t),
            Value::Int(_) => None,
        }
    }

    /// The file holding these entries: keys and values in table order,
    /// text as format 0x0204 with its terminator, padded to 4 bytes.
    pub fn to_bytes(&self) -> Vec<u8> {
        let mut keys = Vec::new();
        let mut data = Vec::new();
        let mut table = Vec::new();
        for (k, v) in &self.entries {
            let key = keys.len() as u16;
            keys.extend_from_slice(k.as_bytes());
            keys.push(0);
            let off = data.len() as u32;
            let (fmt, bytes) = match v {
                Value::Int(n) => (0x0404u16, n.to_le_bytes().to_vec()),
                Value::Text(t) => {
                    let mut b = t.as_bytes().to_vec();
                    b.push(0);
                    (0x0204, b)
                }
            };
            let len = bytes.len() as u32;
            data.extend_from_slice(&bytes);
            while !data.len().is_multiple_of(4) {
                data.push(0);
            }
            let max = data.len() as u32 - off;
            table.extend_from_slice(&key.to_le_bytes());
            table.extend_from_slice(&fmt.to_le_bytes());
            table.extend_from_slice(&len.to_le_bytes());
            table.extend_from_slice(&max.to_le_bytes());
            table.extend_from_slice(&off.to_le_bytes());
        }
        while !keys.len().is_multiple_of(4) {
            keys.push(0);
        }
        let key_start = 20 + table.len() as u32;
        let data_start = key_start + keys.len() as u32;
        let mut out = MAGIC.to_vec();
        out.extend_from_slice(&0x0101u32.to_le_bytes());
        out.extend_from_slice(&key_start.to_le_bytes());
        out.extend_from_slice(&data_start.to_le_bytes());
        out.extend_from_slice(&(self.entries.len() as u32).to_le_bytes());
        out.extend_from_slice(&table);
        out.extend_from_slice(&keys);
        out.extend_from_slice(&data);
        out
    }
}
