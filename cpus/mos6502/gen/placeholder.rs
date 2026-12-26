//! Placeholder written by `cpus/mos6502/gen/regen.sh` before it
//! regenerates, so the crate builds while the generator runs.

/// No template.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Encoding {}

/// No template.
pub(super) fn template(_set: u8, _group: u8, _code: u8) -> Option<super::GenFn> {
    None
}

/// No template.
pub(super) fn template_live(_set: u8, _code: u8) -> Option<super::GenFn> {
    None
}
