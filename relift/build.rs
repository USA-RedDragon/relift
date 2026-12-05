//! Bakes the hash of the lifting sources into the binary
//! (`RELIFT_LIFT_HASH`), so the analysis and emit caches are keyed on what
//! decides their content and not on the whole executable.

#[path = "lift_hash.rs"]
mod lift_hash;

use std::path::Path;

fn main() {
    let manifest = std::env::var_os("CARGO_MANIFEST_DIR").expect("cargo sets CARGO_MANIFEST_DIR");
    let root = Path::new(&manifest)
        .parent()
        .expect("the relift crate sits in the workspace");
    println!("cargo:rerun-if-changed=lift_hash.rs");
    for c in lift_hash::CRATES
        .iter()
        .chain(lift_hash::GLUE)
        .chain(lift_hash::GLUE_FILES)
    {
        println!("cargo:rerun-if-changed=../{c}");
    }
    let h = lift_hash::hash(root).expect("the lifting sources can be read");
    let hex: String = h.iter().map(|b| format!("{b:02x}")).collect();
    println!("cargo:rustc-env=RELIFT_LIFT_HASH={hex}");
}
