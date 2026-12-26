//! The Windows 3.0 name table (resource type 15): the names the resource
//! compiler gave to numbered resources.

use crate::error::Result;
use crate::reader::Reader;

/// One entry.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct NameEntry {
    /// The resource type id.
    pub kind: u16,
    /// The resource id.
    pub id: u16,
    /// The type's name.
    pub type_name: Vec<u8>,
    /// The resource's name.
    pub id_name: Vec<u8>,
}

/// Read the entries up to the zero length word or the end of the data.
///
/// coverage: win16/resources 15
pub fn parse(data: &[u8]) -> Result<Vec<NameEntry>> {
    let mut out = Vec::new();
    let mut r = Reader::new(data, "name table");
    while r.at < data.len() {
        let start = r.at;
        let len = usize::from(r.u16()?);
        if len == 0 {
            break;
        }
        if len < 2 {
            return Err(r.fail("entry length"));
        }
        r.bytes(len - 2).map_err(|_| r.fail("entry past the end"))?;
        let mut entry = Reader::new(&data[start + 2..r.at], "name table");
        let kind = entry.u16()?;
        let id = entry.u16()?;
        let type_name = entry.sz()?;
        let id_name = entry.sz()?;
        out.push(NameEntry {
            kind,
            id,
            type_name,
            id_name,
        });
    }
    Ok(out)
}
