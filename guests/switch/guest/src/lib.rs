//! The Switch guest, over `relift-switch-formats` and `relift-cpu-arm64`.

pub mod codemem;
pub mod cpu;
pub mod nvndriver;
pub mod program;

/// Whether lifted Switch code sets write marks (`relift_emit::Options::write_marks`):
/// the runtime's NVN layer learns which guest pages the CPU wrote from them.
/// The runtime declares the same in `rl_guest_desc.write_marks`
/// (`runtime/guests/switch/svc.c`); the two must agree.
pub const WRITE_MARKS: bool = true;
