//! The generator's i386 and x86-64 layouts agree with clang's for every
//! named record of the wrapped libraries' headers: through the generated
//! `_Static_assert`s compiled for each target, and against clang's record
//! layout dump (which also covers bitfields). Needs `zig` (or `RELIFT_ZIG`)
//! and the libraries' headers: the pinned ones the generator reads where a
//! library has them (`RELIFT_THUNKGEN_ZLIB`, `RELIFT_THUNKGEN_SDL2`), else
//! the development headers under `RELIFT_THUNKGEN_INCLUDE` (default
//! `/usr/include`). A distribution's own SDL2 headers are no use here: their
//! `SDL_config.h` includes a per-architecture file only the host target
//! finds. Without the headers each test reports a skip, and with
//! `RELIFT_REQUIRE_NATIVE` set (CI) a skip is a failure.

use std::path::{Path, PathBuf};

use relift_linux_thunkgen::abi::{I386, X86_64};
use relift_linux_thunkgen::cparse::{self, Input};
use relift_linux_thunkgen::{check, verify};

fn zig() -> PathBuf {
    std::env::var_os("RELIFT_ZIG").map_or_else(|| PathBuf::from("zig"), PathBuf::from)
}

fn skip(why: &str) {
    assert!(
        std::env::var_os("RELIFT_REQUIRE_NATIVE").is_none(),
        "RELIFT_REQUIRE_NATIVE is set and {why}"
    );
    eprintln!("skipped: {why}");
}

/// The header directory of a library: its pinned headers in `pinned` when
/// that variable is set, else the system's.
fn include(pinned: Option<&str>) -> String {
    pinned
        .and_then(|v| std::env::var(v).ok())
        .or_else(|| std::env::var("RELIFT_THUNKGEN_INCLUDE").ok())
        .unwrap_or_else(|| "/usr/include".into())
}

fn run(pinned: Option<&str>, headers: &[&str], own: &[&str], defines: &[&str], min: usize) {
    let inc = include(pinned);
    if !Path::new(&inc).join(headers[0]).exists() {
        return skip(&format!("{headers:?} are not under {inc}"));
    }
    let zig = zig();
    if !relift_proc::command(&zig)
        .arg("version")
        .output()
        .is_ok_and(|o| o.status.success())
    {
        return skip("zig does not run");
    }
    let headers: Vec<String> = headers.iter().map(|s| s.to_string()).collect();
    let own: Vec<String> = own.iter().map(|o| format!("{inc}/{o}")).collect();
    let defines: Vec<String> = defines.iter().map(|s| s.to_string()).collect();
    let dirs = [inc.clone()];
    let work = Path::new(env!("CARGO_TARGET_TMPDIR"))
        .join("thunkgen")
        .join(headers[0].replace('/', "_"));
    for abi in [I386, X86_64] {
        let inp = Input {
            zig: &zig,
            target: abi.triple,
            include_dirs: &dirs,
            defines: &defines,
            headers: &headers,
            own: &own,
            work: &work,
        };
        let json = cparse::dump(&inp).unwrap();
        let api = cparse::parse(&json, &own).unwrap();
        let (body, n, skipped) = check::asserts(abi, &api);
        cparse::clang(&inp, None, &body).unwrap();
        assert!(
            n >= min,
            "{}: only {n} records checked for {headers:?}",
            abi.name
        );
        let dump = verify::parse_dump(&verify::clang_dump(&inp).unwrap());
        let (d, diffs) = verify::compare(abi, &api, &dump);
        assert!(
            diffs.is_empty(),
            "{} differences:\n{}",
            diffs.len(),
            diffs.join("\n")
        );
        eprintln!(
            "{} {headers:?}: {n} records asserted, {d} against the dump, {} functions, {} records not modeled",
            abi.name,
            api.funcs.len(),
            skipped.len()
        );
        for s in skipped.iter().take(5) {
            eprintln!("  not modeled: {s}");
        }
    }
}

#[test]
fn zlib() {
    run(
        Some("RELIFT_THUNKGEN_ZLIB"),
        &["zlib.h"],
        &["zlib.h", "zconf.h"],
        &[],
        3,
    );
}

#[test]
fn sdl2() {
    run(
        Some("RELIFT_THUNKGEN_SDL2"),
        &["SDL2/SDL.h"],
        &["SDL2/"],
        &[
            "SDL_DISABLE_IMMINTRIN_H",
            "SDL_DISABLE_MMINTRIN_H",
            "SDL_DISABLE_XMMINTRIN_H",
            "SDL_DISABLE_EMMINTRIN_H",
            "SDL_DISABLE_PMMINTRIN_H",
        ],
        80,
    );
}

#[test]
fn alsa() {
    run(None, &["alsa/asoundlib.h"], &["alsa/"], &[], 80);
}

#[test]
fn x11() {
    run(None, &["X11/Xlib.h", "X11/Xutil.h"], &["X11/"], &[], 80);
}

#[test]
fn gl() {
    run(None, &["GL/gl.h"], &["GL/"], &[], 0);
}
