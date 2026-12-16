//! Bakes the hash of the lifting sources into the binary
//! (`RELIFT_LIFT_HASH`), so the analysis and emit caches are keyed on what
//! decides their content and not on the whole executable, and packs the C
//! runtime sources into `$OUT_DIR/runtime.pack` (`runtime_pack.rs`), so a
//! relift without its source tree beside it still builds programs.

#[path = "lift_hash.rs"]
mod lift_hash;
#[path = "src/runtime_pack.rs"]
#[allow(dead_code, reason = "build.rs uses only the writer")]
mod runtime_pack;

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
        .chain(lift_hash::LINUX_GLUE_FILES)
    {
        println!("cargo:rerun-if-changed=../{c}");
    }
    let h = lift_hash::hash(root).expect("the lifting sources can be read");
    let hex: String = h.iter().map(|b| format!("{b:02x}")).collect();
    println!("cargo:rustc-env=RELIFT_LIFT_HASH={hex}");
    for c in lift_hash::GC_CRATES {
        println!("cargo:rerun-if-changed=../{c}");
    }
    let gc = lift_hash::gc_hash(root).expect("the GameCube lifting sources can be read");
    let gc_hex: String = gc.iter().map(|b| format!("{b:02x}")).collect();
    println!("cargo:rustc-env=RELIFT_LIFT_HASH_GC={hex}{gc_hex}");
    let out =
        Path::new(&std::env::var_os("OUT_DIR").expect("cargo sets OUT_DIR")).join("runtime.pack");
    println!("cargo:rerun-if-changed=../runtime");
    println!("cargo:rerun-if-changed=src/runtime_pack.rs");
    let pack = runtime_pack::pack(&root.join("runtime")).expect("the runtime sources can be read");
    relift_cache::write_if_changed(&out, &pack).expect("the runtime pack can be written");
    let h = lift_hash::linux_hash(root).expect("the Linux lifting sources can be read");
    let hex: String = h.iter().map(|b| format!("{b:02x}")).collect();
    println!("cargo:rustc-env=RELIFT_LIFT_HASH_LINUX={hex}");
    for c in lift_hash::switch_crates(root).expect("the Switch crates can be listed") {
        println!("cargo:rerun-if-changed=../{c}");
    }
    let h = lift_hash::switch_hash(root).expect("the Switch lifting sources can be read");
    let hex: String = h.iter().map(|b| format!("{b:02x}")).collect();
    println!("cargo:rustc-env=RELIFT_LIFT_HASH_SWITCH={hex}");
}
