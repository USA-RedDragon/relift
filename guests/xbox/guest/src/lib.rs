//! The original Xbox guest: an XBE as a program image and its code lifted
//! into C over the 32-bit x86 frontend.
//!
//! - [`program`]: the XBE as a module (memory image, sections, discovery
//!   roots) and its kernel import slots by ordinal.
//! - [`lift`]: discovery and emission, with a structured report of what
//!   did not lift.

pub mod lift;
pub mod program;

pub use lift::{
    Discovered, Lifted, Unlifted, discover, discover_ordered, frontend, lift, lift_ordered,
};
pub use program::{Import, Program, ProgramError};
