//! Placeholder written by `cpus/v810/gen/regen.sh` before it regenerates, so
//! the crate builds while the generator runs.

use super::GenFn;
use crate::{Encoding as E, Variant};

/// No template.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Template {}

/// No template.
pub(super) fn template(_v: Variant, _e: E) -> Option<GenFn> {
    None
}

/// No entry template.
pub(super) fn entry(_v: Variant, _k: u8) -> Option<GenFn> {
    None
}
