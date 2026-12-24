//! The lifting templates generated from the Sail model, and the template
//! state `St` they run against.
//!
//! A template lifts one instruction at the block's address (`b.pc()`)
//! into IR. An exception the instruction may raise at run time is an
//! exception site: the first lift leaves the block through a guard with
//! code [`rt::SITE`] plus the site number when the site's condition holds,
//! and a second lift with [`St::take`](rt::St) set to that site takes the
//! exception there, through the shared exception template of its vector
//! ([`EXC_FORMS`]). A fault while that template stacks the frame is a site
//! of its own ([`rt::XSITE`]).

mod generated;
pub mod rt;
mod tab;

pub use generated::{EXC_FORMS, Encoding, FORMS};

use relift_ir::Builder;

/// Why a template refused to lift.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum LiftError {
    /// An undefined encoding.
    Undefined(Encoding),
    /// An encoding whose behaviour the model leaves unpredictable.
    Unpredictable(Encoding),
    /// An instruction the templates do not lift.
    Unsupported(Encoding),
}

impl core::fmt::Display for LiftError {
    fn fmt(&self, f: &mut core::fmt::Formatter<'_>) -> core::fmt::Result {
        match self {
            LiftError::Undefined(e) => write!(f, "undefined encoding (template {:#06x})", e.0),
            LiftError::Unpredictable(e) => {
                write!(f, "unpredictable encoding (template {:#06x})", e.0)
            }
            LiftError::Unsupported(e) => write!(f, "unsupported (template {:#06x})", e.0),
        }
    }
}

impl std::error::Error for LiftError {}

/// A template: the operation word (or vector number), the builder and the
/// template state.
pub type GenFn = fn(u32, &mut Builder, &mut rt::St) -> Result<(), LiftError>;

/// The template of operation word `word`.
#[must_use]
pub fn template(word: u16) -> GenFn {
    crate::decode(word).template()
}

/// The shared exception template of vector `vector`.
#[must_use]
pub fn exc_template(vector: u8) -> Option<GenFn> {
    EXC_FORMS
        .iter()
        .find(|(m, v, _)| vector & m == *v)
        .map(|x| x.2)
}
