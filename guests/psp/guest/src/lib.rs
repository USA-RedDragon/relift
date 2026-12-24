//! The PlayStation Portable guest: the Allegrex frontend, the table of
//! firmware functions the runtime serves (by library and NID), and a
//! decrypted ELF or PRX module lifted into C.

pub mod frontend;
pub mod hle;
pub mod program;
