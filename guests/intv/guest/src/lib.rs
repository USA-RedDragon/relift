//! The Intellivision guest: the CP1610 frontend under the console's
//! address map and the units a cartridge's code lifts to (the system ROM
//! when the user gives one and every instruction discovery found in the
//! cartridge, through the pages and banks it reached, as one unit over the
//! 16-bit word address space, the interrupt and reset entries as another).

pub mod program;

pub use relift_intv_analyze::{frontend, io_map, options};
