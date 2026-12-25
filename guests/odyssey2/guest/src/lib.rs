//! The Odyssey 2 / Videopac guest: the MCS-48 frontend under the console's
//! address map, the units a console's code lifts to (the BIOS and the
//! cartridge pages discovery reached as one unit over the 4 KiB program
//! space, the interrupt entries as another) and the program file that runs
//! them on `runtime/guests/odyssey2`.

pub mod program;

pub use relift_odyssey2_analyze::{frontend, io_map, options};
