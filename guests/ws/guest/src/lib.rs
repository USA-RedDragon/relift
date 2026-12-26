//! The WonderSwan and WonderSwan Color guest: the frontend of its V30MZ
//! code under the machine's address map and the units a cartridge lifts
//! to, one per 64 KiB ROM bank, so that the same `CS:IP` in a banked window
//! names one block per bank.

pub mod frontend;
pub mod program;
