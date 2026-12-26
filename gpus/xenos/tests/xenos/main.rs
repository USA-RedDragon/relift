//! The Xenos tests: decode and disassembly goldens, the differential test
//! against Mesa's a2xx decoder, and the interpreter's known-answer tests,
//! sharing one set of hand encoders.

mod common;
mod decode;
mod interp;
mod mesa;
