//! zlib through the generated thunks: the committed sources are what the
//! generator writes now, and the scenario run through them on the host gives
//! the same report as the native i386 build against the real i386 libz
//! (`runtime/guests/linux/thunks/tests/zlib_check.sh`). Needs zig, a host C
//! compiler and an i386 libz.so.1 (`/usr/lib32`); without the i386 library
//! the comparison is reported and left out.

use std::path::{Path, PathBuf};

use relift_linux_thunkgen::config::Config;
use relift_linux_thunkgen::{Env, check_pins, generate};

/// True when zig runs.
fn have_zig(zig: &Path) -> bool {
    relift_proc::command(zig)
        .arg("version")
        .output()
        .is_ok_and(|o| o.status.success())
}

fn root() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR")).join("../../..")
}

#[test]
fn committed_sources_are_fresh() {
    let root = root();
    let text = std::fs::read_to_string(root.join("guests/linux/thunkgen/libs/z.toml")).unwrap();
    let cfg = Config::parse(&text).unwrap();
    let env = Env {
        zig: std::env::var_os("RELIFT_ZIG").map_or_else(|| PathBuf::from("zig"), PathBuf::from),
        include: std::env::var("RELIFT_THUNKGEN_INCLUDE").unwrap_or_else(|_| "/usr/include".into()),
        work: Path::new(env!("CARGO_TARGET_TMPDIR")).join("thunkgen-z"),
    };
    if !have_zig(&env.zig) {
        eprintln!("skipped: no zig");
        return;
    }
    if let Err(e) = check_pins(&cfg, &env) {
        eprintln!("skipped: {e}");
        return;
    }
    for f in generate(&cfg, &env).unwrap() {
        let path = root.join("runtime/guests/linux/thunks/gen/z").join(&f.name);
        let old = std::fs::read_to_string(&path).unwrap_or_default();
        assert!(
            old == f.text,
            "{} is stale; run relift-thunkgen",
            path.display()
        );
    }
}

#[test]
fn thunks_match_native_i386() {
    let lib32 = std::env::var("LIB32").unwrap_or_else(|_| "/usr/lib32".into());
    if !Path::new(&lib32).join("libz.so.1").exists() {
        eprintln!("skipped: no i386 libz.so.1 under {lib32}");
        return;
    }
    let zig = std::env::var_os("RELIFT_ZIG").map_or_else(|| PathBuf::from("zig"), PathBuf::from);
    if !have_zig(&zig) {
        eprintln!("skipped: no zig");
        return;
    }
    let out = Path::new(env!("CARGO_TARGET_TMPDIR")).join("thunkgen-zlib-check");
    let st = relift_proc::command(root().join("runtime/guests/linux/thunks/tests/zlib_check.sh"))
        .arg(&out)
        .env("ZIG", &zig)
        .status()
        .unwrap();
    assert!(st.success(), "the thunks differ from native i386 zlib");
}
