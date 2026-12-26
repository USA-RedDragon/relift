//! The Commodore 64 guest: the 6510 frontend under the console's address
//! map, and the units the discovered code lifts to: one per source the PLA
//! shows (BASIC, KERNAL, ROML, ROMH) whose entries the program gives to the
//! runtime as `rl_c64_code`, and ordinary units for RAM code and the
//! interrupt entry blocks. There is no stage or run loop yet.

pub mod program;

pub use relift_c64_analyze::{VARIANT, frontend, io_map, options};
