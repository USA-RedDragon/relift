//! The Nintendo 64 guest: the VR4300 frontend for the runtime's N64 layer
//! (`runtime/guests/n64/run`), the RSP frontend for its RSP layer
//! (`runtime/cpus/rsp`) and a ROM, discovered by
//! `relift-n64-analyze`, lifted into one unit per segment with the program
//! files that bind each unit when the machine loads its bytes.

pub mod frontend;
pub mod program;
pub mod rsp;

/// The optimization of lifted CPU code in a dev build (`relift run`): -O1
/// runs a frame about twice as fast as -O0 and within a few percent of -O2,
/// which builds the most. A release build uses
/// `RELEASE_LIFTED_OPT`.
pub const LIFTED_OPT: &str = "-O1";

/// The optimization of lifted RSP code: its vector instructions are lane
/// helpers that cost nothing only once inlined, and an RSP task runs them
/// for every vertex and every audio sample.
pub const RSP_OPT: &str = "-O2";
