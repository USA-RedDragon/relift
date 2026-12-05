//! Decoding PowerPC words with the table generated from the model's decode
//! clauses (`generated.rs`), for a CPU profile.

mod generated;

pub use generated::Encoding;

use crate::Profile;

/// Why a word did not decode.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum DecodeError {
    /// No clause of the model takes the word.
    Unallocated(u32),
    /// The word is an instruction the profile's CPU does not have.
    NotOnProfile(u32, Encoding),
}

impl core::fmt::Display for DecodeError {
    fn fmt(&self, f: &mut core::fmt::Formatter<'_>) -> core::fmt::Result {
        match self {
            DecodeError::Unallocated(w) => {
                write!(f, "{w:#010x} is not an instruction of the model")
            }
            DecodeError::NotOnProfile(w, e) => {
                write!(f, "{w:#010x} ({e:?}) is not on a 32-bit implementation")
            }
        }
    }
}

impl core::error::Error for DecodeError {}

/// The encoding of `word` on `profile`.
///
/// # Errors
///
/// The word is no instruction of the model, or one the profile lacks.
pub fn decode(word: u32, profile: Profile) -> Result<Encoding, DecodeError> {
    let (enc, _, _, _, ppc64) = generated::FORMS
        .iter()
        .find(|(_, mask, value, _, _)| word & mask == *value)
        .ok_or(DecodeError::Unallocated(word))?;
    if *ppc64 && !profile.is_64() {
        return Err(DecodeError::NotOnProfile(word, *enc));
    }
    Ok(*enc)
}

/// The template class of `enc` (`int`, `branch`, `cr`, `ldst`, `system`).
pub fn class(enc: Encoding) -> &'static str {
    generated::FORMS
        .iter()
        .find(|f| f.0 == enc)
        .map(|f| f.3)
        .unwrap_or("")
}
