//! Placeholder written by `cpus/m68k/gen/regen.sh` before it regenerates, so
//! the crate builds while the generator runs.

use super::GenFn;

/// A template's id.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Encoding(pub u16);

/// No form.
pub static FORMS: &[(u16, u16, &str, u32, GenFn)] = &[];

/// No exception template.
pub static EXC_FORMS: &[(u16, u16, GenFn)] = &[];
