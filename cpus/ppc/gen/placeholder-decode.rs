//! Placeholder; `gen/regen.sh` writes the table.

/// A PowerPC encoding.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Encoding {}

/// Every encoding with its fixed bits, its template class and whether only
/// 64-bit implementations have it.
pub(crate) static FORMS: &[(Encoding, u32, u32, &str, bool)] = &[];
