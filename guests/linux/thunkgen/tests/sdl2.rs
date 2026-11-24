//! SDL2 through the generated thunks: the committed sources are what the
//! generator writes now from the pinned headers, and the scenario run
//! through them on the host gives the same report as the native i386 build
//! against the real i386 libSDL2, with SDL's dummy drivers
//! (`runtime/guests/linux/thunks/tests/sdl2_check.sh`).
//!
//! Needs zig (`RELIFT_ZIG`), the pinned SDL2 headers in `RELIFT_THUNKGEN_SDL2`
//! (`scripts/ci/thunkgen-headers.sh guests/linux/thunkgen/libs/sdl2.toml <dir>`),
//! a host C compiler, and host and i386 libSDL2
//! (`LIB32`, default `/usr/lib32` or `/usr/lib/i386-linux-gnu`).
//! Without them each test reports a skip; with `RELIFT_REQUIRE_NATIVE` set
//! (CI) a skip is a failure.

use std::path::{Path, PathBuf};

use relift_linux_thunkgen::config::Config;
use relift_linux_thunkgen::{Env, check_pins, generate};

fn root() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR")).join("../../..")
}

fn skip(why: &str) {
    assert!(
        std::env::var_os("RELIFT_REQUIRE_NATIVE").is_none(),
        "RELIFT_REQUIRE_NATIVE is set and {why}"
    );
    eprintln!("skipped: {why}");
}

fn zig() -> PathBuf {
    std::env::var_os("RELIFT_ZIG").map_or_else(|| PathBuf::from("zig"), PathBuf::from)
}

fn have_zig(zig: &Path) -> bool {
    relift_proc::command(zig)
        .arg("version")
        .output()
        .is_ok_and(|o| o.status.success())
}

fn config() -> Config {
    let text =
        std::fs::read_to_string(root().join("guests/linux/thunkgen/libs/sdl2.toml")).unwrap();
    Config::parse(&text).unwrap()
}

/// The pinned headers, or why they are not usable.
fn headers(cfg: &Config) -> Result<Env, String> {
    let zig = zig();
    if !have_zig(&zig) {
        return Err("zig does not run".into());
    }
    let Some(include) = std::env::var_os("RELIFT_THUNKGEN_SDL2") else {
        return Err("RELIFT_THUNKGEN_SDL2 names no header directory".into());
    };
    let env = Env {
        zig,
        include: include.to_string_lossy().into_owned(),
        work: Path::new(env!("CARGO_TARGET_TMPDIR")).join("thunkgen-sdl2"),
    };
    check_pins(cfg, &env).map_err(|e| e.0)?;
    Ok(env)
}

#[test]
fn committed_sources_are_fresh() {
    let cfg = config();
    let env = match headers(&cfg) {
        Ok(e) => e,
        Err(why) => return skip(&why),
    };
    for f in generate(&cfg, &env).unwrap() {
        let path = root()
            .join("runtime/guests/linux/thunks/gen/sdl2")
            .join(&f.name);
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
    let cfg = config();
    let env = match headers(&cfg) {
        Ok(e) => e,
        Err(why) => return skip(&why),
    };
    let dirs = ["/usr/lib32", "/usr/lib/i386-linux-gnu"];
    let lib32 = std::env::var("LIB32").ok().or_else(|| {
        dirs.iter()
            .find(|d| Path::new(d).join("libSDL2-2.0.so.0").exists())
            .map(|d| d.to_string())
    });
    let Some(lib32) = lib32.filter(|d| Path::new(d).join("libSDL2-2.0.so.0").exists()) else {
        return skip(&format!("no i386 libSDL2-2.0.so.0 under {dirs:?} or LIB32"));
    };
    let out = Path::new(env!("CARGO_TARGET_TMPDIR")).join("thunkgen-sdl2-check");
    let st = relift_proc::command(root().join("runtime/guests/linux/thunks/tests/sdl2_check.sh"))
        .arg(&out)
        .env("ZIG", &env.zig)
        .env("LIB32", &lib32)
        .status()
        .unwrap();
    assert!(st.success(), "the thunks differ from native i386 SDL2");
}
