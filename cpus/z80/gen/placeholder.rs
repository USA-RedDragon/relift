//! Placeholder written by `cpus/z80/gen/regen.sh` before it regenerates, so
//! the crate builds while the generator runs.

use super::tab::Tab;

/// No template.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Encoding {}

/// No template.
pub(super) fn template(_group: u8, _code: u8) -> Option<&'static Tab> {
    None
}

/// No live template.
pub(super) fn template_live(_group: u8, _code: u8) -> Option<&'static Tab> {
    None
}
