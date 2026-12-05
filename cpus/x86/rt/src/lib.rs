//! The part of the x86 frontend (`relift-cpu-x86`) its generated templates
//! build on: the decoder, the register files of both modes, and the
//! template runtime of the cut line with the shared codes and errors
//! ([`lift`]). The templates are split over crates of their own
//! (`cpus/x86/templates`) so that no one rustc holds them all.

pub mod decode;
pub mod lift;
pub mod regs;
pub mod regs64;
