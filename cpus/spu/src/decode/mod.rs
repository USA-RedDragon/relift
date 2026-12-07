//! Decoding SPU words with the table generated from the model's decode
//! clauses (`generated.rs`).

// coverage: ps3/modules spu.isa.ldst spu.isa.const spu.isa.int spu.isa.shift spu.isa.cmp spu.isa.branch
// coverage: ps3/modules spu.isa.halt spu.isa.hint spu.isa.control spu.isa.channel spu.isa.fp
// coverage: ps3/modules spu.isa.dfp-optional
mod generated;

pub use generated::Encoding;

/// Why a word did not decode.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum DecodeError {
    /// No clause of the model takes the word.
    Unallocated(u32),
}

impl core::fmt::Display for DecodeError {
    fn fmt(&self, f: &mut core::fmt::Formatter<'_>) -> core::fmt::Result {
        match self {
            DecodeError::Unallocated(w) => {
                write!(f, "{w:#010x} is not an instruction of the model")
            }
        }
    }
}

impl core::error::Error for DecodeError {}

/// The encoding of `word`.
///
/// # Errors
///
/// The word is no instruction of the model.
pub fn decode(word: u32) -> Result<Encoding, DecodeError> {
    generated::FORMS
        .iter()
        .find(|(_, mask, value, _)| word & mask == *value)
        .map(|f| f.0)
        .ok_or(DecodeError::Unallocated(word))
}

/// The template class of `enc` (`ldst`, `const`, `int`, `shift`).
pub fn class(enc: Encoding) -> &'static str {
    generated::FORMS
        .iter()
        .find(|f| f.0 == enc)
        .map(|f| f.3)
        .unwrap_or("")
}

/// Every encoding with its fixed bits.
pub fn forms() -> impl Iterator<Item = (Encoding, u32, u32)> {
    generated::FORMS.iter().map(|f| (f.0, f.1, f.2))
}
