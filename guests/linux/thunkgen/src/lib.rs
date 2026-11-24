//! relift-linux-thunkgen: generates the thunks that let a lifted i386 Linux
//! program call the host's own 64-bit libraries.
//!
//! The generator reads a library's interface twice, once as the guest's
//! compiler sees it (i386) and once as the host's (x86-64), from its
//! headers through clang ([`cparse`]) or from an API registry, computes both
//! data layouts ([`abi`]) and emits C: one thunk per function with the
//! lifted-code signature, converters for every structure whose layout
//! differs, and layout checks compiled for both targets. What the C types
//! cannot say (buffer lengths, directions, callbacks, ownership) comes from
//! the library's annotation file. Design: `.work/design/017-thunkgen.md`.

pub mod abi;
pub mod check;
pub mod cparse;
pub mod ctype;
pub mod model;
pub mod verify;

use std::fmt;

/// A generator error: a message for the user.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Error(pub String);

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(&self.0)
    }
}

impl std::error::Error for Error {}
