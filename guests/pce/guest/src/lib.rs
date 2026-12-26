//! The PC Engine and SuperGrafx guest: the HuC6280 frontend under the
//! console's physical map, the units a HuCard's code lifts to (one per ROM
//! bank as one logical page shows it and one per work RAM page and
//! contents, dispatched by the bank the page's MPR shows at run time, and
//! the five interrupt entries) and the program file that runs them on
//! `runtime/guests/pce`.

pub mod program;

pub use program::frontend;
pub use relift_pce_analyze::{io_map, io_map_for, options, options_for};
