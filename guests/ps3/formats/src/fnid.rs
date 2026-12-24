//! Function and variable NIDs (FNIDs): the key an import or export is
//! bound by.

use std::collections::HashMap;

use sha1::{Digest, Sha1};

/// The 16 bytes appended to a symbol name before hashing, as the SDK's
/// public documentation lists them.
pub const SUFFIX: [u8; 16] = [
    0x67, 0x59, 0x65, 0x99, 0x04, 0x25, 0x04, 0x90, 0x56, 0x64, 0x27, 0x49, 0x94, 0x89, 0x74, 0x1A,
];

/// The FNID of a symbol: the first four bytes of SHA-1 over the name and
/// [`SUFFIX`], read as a little-endian word (the value the import tables
/// store big-endian).
pub fn fnid(name: &str) -> u32 {
    let mut h = Sha1::new();
    h.update(name.as_bytes());
    h.update(SUFFIX);
    let d = h.finalize();
    u32::from_le_bytes([d[0], d[1], d[2], d[3]])
}

/// A lookup from FNID back to the symbol names a caller knows.
pub fn index<'a>(names: impl IntoIterator<Item = &'a str>) -> HashMap<u32, &'a str> {
    names.into_iter().map(|n| (fnid(n), n)).collect()
}
