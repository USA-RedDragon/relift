//! `RT_STRING`: a block of 16 length-prefixed strings.

use crate::error::{Error, Result};
use crate::reader::Reader;

/// One string of a block.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct StringEntry {
    /// The string id: `(block id - 1) * 16 + index`.
    pub id: u16,
    /// The string's bytes (ANSI, no length byte).
    pub text: Vec<u8>,
}

impl StringEntry {
    /// The text with bytes above 0x7F replaced.
    #[must_use]
    pub fn lossy(&self) -> String {
        String::from_utf8_lossy(&self.text).into_owned()
    }
}

/// Read the block whose resource id is `block` (from 1). Empty slots are
/// left out.
///
/// coverage: win16/resources 6
pub fn parse(block: u16, data: &[u8]) -> Result<Vec<StringEntry>> {
    if block == 0 || block > 4096 {
        return Err(Error::BadPayload {
            kind: "string",
            what: "block id",
        });
    }
    let mut r = Reader::new(data, "string");
    let mut out = Vec::new();
    for i in 0..16u16 {
        let n = usize::from(r.u8()?);
        let text = r.bytes(n)?;
        if n > 0 {
            out.push(StringEntry {
                id: (block - 1) * 16 + i,
                text: text.to_vec(),
            });
        }
    }
    Ok(out)
}
