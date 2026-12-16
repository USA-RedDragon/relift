//! The GameCube guest (`.work/design/gc-wii-guests.md`): the Gekko
//! frontend for the runtime's GameCube layer (`runtime/guests/gc`), the HLE
//! boot of a DOL, and a bus for running lifted code on the IR interpreter
//! (the reference the emitted code is checked against).

pub mod boot;
pub mod bus;
pub mod disc;
pub mod frontend;
pub mod program;
pub mod trace;
