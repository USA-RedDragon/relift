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
                write!(f, "{w:#010x} ({e:?}) is not on this profile's CPU")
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
    let on = |cpus: &str| match cpus {
        "xenon" => profile.is_64(),
        "750" => !profile.is_64(),
        _ => true,
    };
    let mut seen = None;
    for (enc, mask, value, _, cpus) in generated::FORMS {
        if word & mask == *value {
            if on(cpus) && (profile.has_vmx128() || !class(*enc).starts_with("vmx128")) {
                return Ok(*enc);
            }
            seen.get_or_insert(*enc);
        }
    }
    Err(match seen {
        Some(enc) => DecodeError::NotOnProfile(word, enc),
        None => DecodeError::Unallocated(word),
    })
}

/// Every encoding `profile`'s CPU has, in table order.
pub fn forms_for(profile: Profile) -> Vec<Encoding> {
    let on = |cpus: &str| match cpus {
        "xenon" => profile.is_64(),
        "750" => !profile.is_64(),
        _ => true,
    };
    generated::FORMS
        .iter()
        .filter(|(enc, _, _, _, cpus)| {
            on(cpus) && (profile.has_vmx128() || !class(*enc).starts_with("vmx128"))
        })
        .map(|f| f.0)
        .collect()
}

/// The template class of `enc` (`int`, `branch`, `cr`, `ldst`, `system`,
/// `fp`, `fpldst`, `ps`, `psldst`).
pub fn class(enc: Encoding) -> &'static str {
    generated::FORMS
        .iter()
        .find(|f| f.0 == enc)
        .map(|f| f.3)
        .unwrap_or("")
}
