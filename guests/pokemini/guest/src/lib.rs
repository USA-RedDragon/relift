//! The Pokémon Mini guest: the S1C88 frontend under the console's address
//! map, the units a cartridge's code lifts to (the code discovery found in
//! every bank as one unit, the exception entries as another, each form of
//! the code in RAM as one more) and the program file that runs them on
//! `runtime/guests/pokemini` with the BIOS in C.

pub mod frontend;
pub mod program;
