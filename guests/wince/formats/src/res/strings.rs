//! String tables: a block holds 16 counted UTF-16 strings; the id of string
//! `i` of block `b` is `(b - 1) * 16 + i`.

use super::Error;
use super::reader::Reader;

/// One non-empty string of a table.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Entry {
    pub id: u32,
    pub text: String,
}

/// Decodes one block; empty slots are skipped.
///
/// # Errors
/// [`Error::Malformed`] for block 0, [`Error::Truncated`] when a count runs
/// past the data, [`Error::Malformed`] for invalid UTF-16.
pub fn parse_block(block: u16, data: &[u8]) -> Result<Vec<Entry>, Error> {
    if block == 0 {
        return Err(Error::Malformed {
            what: "string table",
            why: "block 0 does not exist",
        });
    }
    let mut r = Reader::new(data, "string table");
    let mut out = Vec::new();
    for i in 0..16u32 {
        let n = usize::from(r.u16()?);
        if n == 0 {
            continue;
        }
        out.push(Entry {
            id: (u32::from(block) - 1) * 16 + i,
            text: r.wstr_counted(n)?,
        });
    }
    Ok(out)
}
