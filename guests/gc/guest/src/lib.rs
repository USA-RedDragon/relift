//! The GameCube guest, spike stage (`.work/design/gc-wii-guests.md`):
//! the HLE boot of a DOL and a bus for running lifted code on the IR
//! interpreter. The runtime's device layer (`runtime/guests/gc`) replaces
//! the bus once the PowerPC runtime CPU layer exists.

pub mod boot;
pub mod bus;
