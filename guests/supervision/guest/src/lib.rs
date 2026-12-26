//! The Watara Supervision guest: the 65SC02 frontend under the console's
//! address map, the units a cartridge's code lifts to (one per bank as the
//! window shows it and one for the fixed region, dispatched by the bank the
//! window shows at run time, and the interrupt entries) and the program file
//! that runs them on `runtime/guests/supervision`.

pub mod program;

pub use relift_supervision_analyze::{VARIANT, frontend, io_map, options};
