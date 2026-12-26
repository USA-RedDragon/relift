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
    let mut seen = None;
    for (enc, mask, value, class, cpus) in generated::FORMS {
        if word & mask == *value {
            if on_profile(profile, *enc, class, cpus) {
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

/// Whether `profile`'s CPU has `enc`, of template class `class`, which the
/// generator tags for `cpus` (`any`, `xenon` for the 64-bit
/// implementations and VMX, `750` for the 32-bit ones). The paired singles
/// and `dcbz_l` need the 750CL extensions, the data stream hints the 7400's
/// streams; VMX needs VMX, its left and
/// right loads and stores the Cell PPE's, and VMX128 Xenon's.
fn on_profile(profile: Profile, enc: Encoding, class: &str, cpus: &str) -> bool {
    if class.starts_with("vmx128") {
        return profile.has_vmx128();
    }
    if class.starts_with("vmx") {
        if LEFT_RIGHT.contains(&enc) {
            return profile.has_vmx_left_right();
        }
        return profile.has_vmx();
    }
    if class == "stream" {
        return profile.has_data_streams();
    }
    if matches!(class, "ps" | "psldst") || enc == Encoding::Dcbzl {
        return profile.has_paired_singles();
    }
    match cpus {
        "xenon" => profile.is_64(),
        "750" => !profile.is_64(),
        _ => true,
    }
}

/// The Cell PPE's VMX loads and stores of one side of an unaligned
/// quadword, which AltiVec does not define.
const LEFT_RIGHT: &[Encoding] = &[
    Encoding::Lvlx,
    Encoding::Lvlxl,
    Encoding::Lvrx,
    Encoding::Lvrxl,
    Encoding::Stvlx,
    Encoding::Stvlxl,
    Encoding::Stvrx,
    Encoding::Stvrxl,
];

/// Every encoding `profile`'s CPU has, in table order.
pub fn forms_for(profile: Profile) -> Vec<Encoding> {
    generated::FORMS
        .iter()
        .filter(|(enc, _, _, class, cpus)| on_profile(profile, *enc, class, cpus))
        .map(|f| f.0)
        .collect()
}

/// The template class of `enc` (`int`, `branch`, `cr`, `ldst`, `system`,
/// `stream`, `fp`, `fpldst`, `ps`, `psldst`, `vmx`, `vmxfp`, `vmxldst`,
/// `vmx128`).
pub fn class(enc: Encoding) -> &'static str {
    generated::FORMS
        .iter()
        .find(|f| f.0 == enc)
        .map(|f| f.3)
        .unwrap_or("")
}
