//! Native C emission through Clang against the shared interpreter oracle.

#[path = "check/clang.rs"]
mod clang;

use clang::{Clang, lifted};
use relift_emit_check::common_parity;

#[test]
fn clang_matches_shared_atomic_and_binary16_corpus() {
    let Some(mut clang) = Clang::new("parity", "-O2", lifted()) else {
        return;
    };
    common_parity(&mut clang).assert("Clang common parity");
}
