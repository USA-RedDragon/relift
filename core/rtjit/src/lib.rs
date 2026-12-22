//! The in-process code generator for code written at run time
//! (`.work/design/guest-jit.md` section 2.9): translated IR blocks become
//! host machine code through Cranelift, so run-time code runs compiled, not
//! in the interpreter. The crate makes position-independent code bytes and
//! the map from code offsets to guest instructions ([`lower::Compiled`]);
//! the program's engine library (`cpus/rtcode`) places them in memory that
//! is mapped writable, filled, then made executable, never both at once,
//! and the runtime catches faults in them and names the instruction from
//! the map.
//!
//! iOS forbids code generated at run time: on iOS the crate has no backend
//! ([`available`] is false) and links no Cranelift.

#[cfg(not(target_os = "ios"))]
mod backend;
#[cfg(not(target_os = "ios"))]
pub mod lower;
#[cfg(not(target_os = "ios"))]
pub mod slow;

#[cfg(not(target_os = "ios"))]
pub use backend::{Backend, CodeWithLocations, Error};

/// Whether this build can generate host code at run time.
pub const fn available() -> bool {
    cfg!(not(target_os = "ios"))
}

#[cfg(all(test, not(target_os = "ios")))]
mod tests;
