//! The resident and non-resident name tables, the module reference table
//! and the imported name table: length-prefixed strings.

use crate::error::{Error, Result};
use crate::le16;

/// One name with its ordinal. The first name of the resident table is the
/// module name and the first of the non-resident table its description;
/// both carry ordinal 0.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Name {
    /// The name's bytes (ANSI, not NUL-terminated).
    pub name: Vec<u8>,
    /// The ordinal.
    pub ordinal: u16,
}

impl Name {
    /// The name as text, bytes above 0x7F replaced.
    #[must_use]
    pub fn text(&self) -> String {
        String::from_utf8_lossy(&self.name).into_owned()
    }
}

/// Read a name table, which ends at a zero length byte or at the end of `b`.
///
/// coverage: win16/formats names.resident names.nonresident names.module-name names.description
pub fn parse_names(b: &[u8], table: &'static str) -> Result<Vec<Name>> {
    let mut out = Vec::new();
    let mut at = 0;
    while at < b.len() {
        let n = usize::from(b[at]);
        if n == 0 {
            break;
        }
        let end = at + 1 + n;
        if end + 2 > b.len() {
            return Err(Error::BadName(table));
        }
        out.push(Name {
            name: b[at + 1..end].to_vec(),
            ordinal: le16(b, end),
        });
        at = end + 2;
    }
    Ok(out)
}

/// The bytes of a name table, ending in a zero byte.
#[must_use]
pub fn write_names(names: &[Name]) -> Vec<u8> {
    let mut out = Vec::new();
    for n in names {
        out.push(n.name.len() as u8);
        out.extend_from_slice(&n.name);
        out.extend_from_slice(&n.ordinal.to_le_bytes());
    }
    out.push(0);
    out
}

/// The length-prefixed string at `offset` of the imported name table.
///
/// coverage: win16/formats imports.module-refs imports.names
pub fn imported(table: &[u8], offset: u16) -> Result<Vec<u8>> {
    let at = usize::from(offset);
    let n = usize::from(*table.get(at).ok_or(Error::BadImport(offset))?);
    table
        .get(at + 1..at + 1 + n)
        .map(<[u8]>::to_vec)
        .ok_or(Error::BadImport(offset))
}
