//! The PlayStation 4 guest (and, through its profile, the PlayStation 5):
//! a decrypted Sony ELF as a program image and its code lifted into C over
//! the x86-64 frontend for the console's CPU.
//!
//! - [`program`]: the file as a module (loaded segments with relocations
//!   applied, discovery roots, landing pads) and its system library imports
//!   by NID.
//! - [`lift`]: discovery and emission, with a structured report of what did
//!   not lift and which computed transfers go to which import.

mod checkpoint;
pub mod lift;
pub mod native;
pub mod program;

pub use checkpoint::discover_cached;

pub use lift::{
    Discovered, Lifted, Unlifted, discover, discover_ordered, discover_ordered_with, frontend,
    lift, lift_ordered,
};
pub use program::{Import, LOAD_BASE, Program, ProgramError};
pub use relift_analyze::Progress;
