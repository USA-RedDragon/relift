//! The in-process code generator for code written at run time
//! (`.work/design/guest-jit.md` section 2.9): translated IR blocks become
//! host machine code through Cranelift, so hot run-time code stops running
//! in the interpreter. The crate makes code bytes only; the runtime owns the
//! executable memory (mapped writable, filled, then made executable, never
//! both at once), the relocations and the unwind registration.
//!
//! iOS forbids code generated at run time: on iOS the crate has no backend
//! ([`available`] is false) and links no Cranelift.

#[cfg(not(target_os = "ios"))]
mod backend;

#[cfg(not(target_os = "ios"))]
pub use backend::{Backend, Error};

/// Whether this build can generate host code at run time.
pub const fn available() -> bool {
    cfg!(not(target_os = "ios"))
}
