//! Windows CE and Windows Mobile program files: CE PE32 images ([`pe`]), CAB
//! installers ([`cab`]), the binary `.000` and `_setup.xml` setup files
//! ([`setup`]) and the replay of an install into an object store folder
//! ([`install`]). Reads bytes only; nothing is executed.

pub mod cab;
pub mod install;
pub mod pe;
pub mod res;
pub mod setup;

/// Whether the bytes start like a cabinet.
#[must_use]
pub fn is_cab(bytes: &[u8]) -> bool {
    bytes.starts_with(b"MSCF")
}

/// Whether the bytes start like a PE image.
#[must_use]
pub fn is_pe(bytes: &[u8]) -> bool {
    bytes.starts_with(b"MZ")
}
