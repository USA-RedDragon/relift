//! The runtime's settings screen with the font every build ships
//! (relift::switch::fonts::menu_font): the C test that draws every page, choice page
//! and the pause sheet, a Japanese and accented game name included, runs
//! against the real font and fails on any character it cannot draw. The font
//! is made from its pinned source, fetched once into the relift cache (CI
//! keeps that folder in a cache keyed by the pinned hashes). Skipped with a
//! note when make or clang is missing.

use std::path::{Path, PathBuf};

fn cache_root() -> PathBuf {
    if let Some(x) = std::env::var_os("XDG_CACHE_HOME").filter(|v| !v.is_empty()) {
        return PathBuf::from(x).join("relift");
    }
    PathBuf::from(std::env::var_os("HOME").expect("HOME is set"))
        .join(".cache")
        .join("relift")
}

#[test]
fn every_word_of_the_settings_screen_draws_with_the_shipped_font() {
    let Some(_) = relift_build::find_tool("clang") else {
        relift_build::skip_test("no clang on PATH");
        return;
    };
    if relift_proc::command("make")
        .arg("--version")
        .output()
        .is_err()
    {
        relift_build::skip_test("no make on PATH");
        return;
    }
    let root = Path::new(env!("CARGO_MANIFEST_DIR"));
    let work = root.join("../target/tmp/menu-font");
    std::fs::create_dir_all(&work).unwrap();
    let fonts =
        relift::switch::fonts::menu_font(&cache_root(), &work).expect("the menu font is made");
    assert!(fonts.join("0.ttf").is_file());
    let build = work.join("rt");
    let out = relift_proc::command("make")
        .arg("-C")
        .arg(root.join("../runtime"))
        .arg(format!("-j{}", relift_proc::workers::jobs().max(1)))
        .arg(format!("BUILD={}", build.display()))
        .arg(build.join("core_tests"))
        .output()
        .expect("make runs");
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let run = relift_proc::command(build.join("core_tests"))
        .arg("menu_every_word")
        .env("RELIFT_TEST_FONTS", &fonts)
        .env("TMPDIR", &work)
        .output()
        .expect("the tests run");
    let text = format!(
        "{}{}",
        String::from_utf8_lossy(&run.stdout),
        String::from_utf8_lossy(&run.stderr)
    );
    assert!(
        run.status.success() && text.contains("1 tests, 0 failed"),
        "{text}"
    );
}
