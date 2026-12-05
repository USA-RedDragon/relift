//! Placeholder until the generator runs.

use crate::decode::{Encoding, Feature};
use crate::lift::sail::GenFn;

/// The generated template of `enc`, if there is one.
pub(crate) fn template(_enc: Encoding) -> Option<GenFn> {
    None
}

/// The generated template of the part of `enc` that `word` is in, if there is one.
pub(crate) fn part(_enc: Encoding, _word: u32) -> Option<(GenFn, Option<Feature>)> {
    None
}

/// The template of `enc` for another address layout, if there is one.
pub(crate) fn layout(_enc: Encoding, _word: u32, _bits: u8, _tbi: bool) -> Option<GenFn> {
    None
}
