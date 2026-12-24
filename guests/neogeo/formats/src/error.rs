//! The error types of the readers.

use std::fmt;

/// Why a set is refused: it is not decrypted data.
#[derive(Clone, Debug, PartialEq, Eq)]
#[non_exhaustive]
pub enum Refusal {
    /// The set is declared encrypted or protected; the kind is attached.
    Declared(&'static str),
    /// The set has C ROMs but no S ROM, so the fix data is embedded in the
    /// C ROMs, which is only so for CMC-encrypted sets.
    FixInGraphics,
    /// The P ROM has no `NEO-GEO` signature at `$100`, in either byte
    /// order: it is encrypted, protected or not a P ROM.
    NoProgramSignature,
}

/// A failure to read a set or a disc.
#[derive(Debug, PartialEq, Eq)]
#[non_exhaustive]
pub enum Error {
    /// The set is not decrypted data.
    Refused(Refusal),
    /// The `.neo` container does not start with `NEO\x01`.
    BadMagic,
    /// The data is shorter than its header says; what is attached.
    Truncated(&'static str),
    /// A required ROM is missing; its role is attached.
    Missing(&'static str),
    /// A ROM has an impossible size; the message says which.
    BadSize(String),
    /// A role name that is not one of P, S, M1, V, C with a number.
    BadRole(String),
    /// A cue sheet, ISO 9660 volume or IPL file is malformed.
    Malformed(String),
}

/// The result type of the readers.
pub type Result<T> = std::result::Result<T, Error>;

impl fmt::Display for Refusal {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Refusal::Declared(k) => write!(
                f,
                "refused: the set is declared {k}; relift only accepts decrypted data"
            ),
            Refusal::FixInGraphics => write!(
                f,
                "refused: C ROMs without an S ROM embed the fix data (CMC-encrypted set); \
                 relift only accepts decrypted data with a separate S ROM"
            ),
            Refusal::NoProgramSignature => write!(
                f,
                "refused: no NEO-GEO signature at $100 of the P ROM; it is encrypted, \
                 protected or not a P ROM; relift only accepts decrypted data"
            ),
        }
    }
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::Refused(r) => r.fmt(f),
            Error::BadMagic => write!(f, "malformed: not a .neo container (no NEO\\1 magic)"),
            Error::Truncated(w) => write!(f, "malformed: truncated {w}"),
            Error::Missing(r) => write!(f, "malformed: the set has no {r} ROM"),
            Error::BadSize(m) => write!(f, "malformed: {m}"),
            Error::BadRole(n) => write!(f, "malformed: {n:?} is not a ROM role"),
            Error::Malformed(m) => write!(f, "malformed: {m}"),
        }
    }
}

impl std::error::Error for Error {}
