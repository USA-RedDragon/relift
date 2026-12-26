use std::path::{Path, PathBuf};

/// The files Ruffle's `build_playerglobal` writes for a build without
/// `known_stubs`. `prebuilt/` holds copies of them, made by relift's
/// `scripts/vendor-ruffle.sh` from Ruffle's own ActionScript sources, so a
/// build needs neither Java nor `asc.jar`, which are not vendored.
const PREBUILT: [&str; 4] = [
    "playerglobal_avm1.swf",
    "playerglobal_avm2.swf",
    "native_table.rs",
    "playerglobal_import.abc",
];

fn main() {
    if cfg!(feature = "known_stubs") {
        panic!(
            "The `known_stubs` feature needs a playerglobal built with known stubs by Ruffle's \
             build_playerglobal and asc.jar, which this vendored copy does not include"
        );
    }

    let out_dir = PathBuf::from(std::env::var_os("OUT_DIR").unwrap());
    let prebuilt = Path::new("prebuilt");
    for name in PREBUILT {
        let from = prebuilt.join(name);
        std::fs::copy(&from, out_dir.join(name)).unwrap_or_else(|error| {
            panic!(
                "Failed to copy {}: {error}; regenerate core/prebuilt with scripts/vendor-ruffle.sh",
                from.display()
            )
        });
        println!("cargo:rerun-if-changed={}", from.display());
    }

    println!(
        "cargo:rustc-env=RUFFLE_PLAYERGLOBAL_ABC_PATH={}/playerglobal_import.abc",
        out_dir.to_str().unwrap()
    );
}
