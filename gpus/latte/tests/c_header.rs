//! The runtime's `latte_regs.h` is the table's C header, current.

use std::path::PathBuf;

#[test]
fn the_runtime_header_is_current() {
    let p =
        PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../../runtime/guests/wiiu/latte_regs.h");
    let want = relift_gpu_latte::c_header::c_header();
    if std::env::var_os("RELIFT_BLESS").is_some() {
        relift_cache::write_if_changed(&p, want.as_bytes()).expect("writes the header");
    }
    let have = std::fs::read_to_string(&p).unwrap_or_default();
    assert!(
        have == want,
        "runtime/guests/wiiu/latte_regs.h is stale; run RELIFT_BLESS=1 cargo test -p relift-gpu-latte"
    );
}
