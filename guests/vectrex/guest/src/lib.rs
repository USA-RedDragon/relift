//! The Vectrex guest: the 6809 frontend under the console's address map and
//! the units a cartridge's code lifts to (one per cartridge bank, one for
//! code the cartridge runs from RAM, one for the user's system ROM when
//! there is one, and the interrupt entry blocks), for the runtime's Vectrex
//! layer.

pub mod program;

pub use relift_vectrex_analyze::{frontend, io_map, options};
