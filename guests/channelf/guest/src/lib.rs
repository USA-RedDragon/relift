//! The Fairchild Channel F guest: the F8 frontend under the board's address
//! map, the units a console's code lifts to (the BIOS PSUs and the
//! cartridge as one unit over the 64 KiB space, the interrupt entry as
//! another) and the program file that runs them on
//! `runtime/guests/channelf`.

pub mod program;

pub use relift_channelf_analyze::{frontend, io_map, options};
