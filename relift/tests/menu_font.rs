//! Check the shipped settings font against its pinned sources and draw the real
//! menu with it, including a Japanese and accented game name.

use std::path::{Path, PathBuf};

use relift_switch_formats::bfttf::FontType;

fn cache_root() -> PathBuf {
    if let Some(x) = std::env::var_os("XDG_CACHE_HOME").filter(|v| !v.is_empty()) {
        return PathBuf::from(x).join("relift");
    }
    PathBuf::from(std::env::var_os("HOME").expect("HOME is set"))
        .join(".cache")
        .join("relift")
}

#[test]
fn shipped_font_matches_pinned_sources() {
    let root = Path::new(env!("CARGO_MANIFEST_DIR"));
    let work = root.join("../target/tmp/menu-font");
    let fonts = work.join("fonts");
    match std::fs::remove_file(fonts.join("fallback.stamp")) {
        Ok(()) => (),
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => (),
        Err(e) => panic!("cannot invalidate the test font cache: {e}"),
    }
    let standard = FontType::Standard;
    assert_eq!(
        relift::switch::fonts::fallback(&cache_root(), &fonts, &[standard])
            .expect("the menu font is regenerated"),
        [standard]
    );
    let runtime = root.join("../runtime");
    let shipped = runtime.join("assets/settings");
    for name in ["0.ttf", "GAME-FONT-NOTICES", "NotoCJK-LICENSE"] {
        assert!(
            std::fs::read(fonts.join(name)).unwrap() == std::fs::read(shipped.join(name)).unwrap(),
            "the runtime copy of {name} is stale; see runtime/assets/settings/README.md"
        );
    }
    let mut settings = configulator::Configulator::<relift::settings::Settings>::new()
        .load()
        .unwrap();
    settings.runtime_dir = runtime;
    relift::build::menu_font(&settings, &work.join("staged"))
        .expect("the build accepts the shipped font's SHA-256");
}

#[test]
fn every_word_of_the_settings_screen_draws_with_the_shipped_font() {
    let Some(clang) = relift_build::find_tool("clang") else {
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
    let runtime = root.join("../runtime");
    let work = root.join("../target/tmp/menu-font");
    std::fs::create_dir_all(&work).unwrap();
    let build = work.join("rt");
    let out = relift_proc::command("make")
        .arg("-C")
        .arg(&runtime)
        .arg(format!("CC={}", clang.display()))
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
        .arg("menu_every_word_it_shows_is_drawable_by_the_font")
        .current_dir(&runtime)
        .env("RELIFT_TEST_FONTS", runtime.join("assets/settings"))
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
    for font in [
        runtime.join("assets/settings/0.ttf"),
        root.join("../launcher/web/assets/fonts/NotoSans-Bold.ttf"),
    ] {
        let run = relift_proc::command(build.join("core_tests"))
            .arg("menu_graphics_hints_use_drawable_symbols")
            .current_dir(&runtime)
            .env("RELIFT_TEST_HINT_FONT", &font)
            .env("TMPDIR", &work)
            .output()
            .expect("the Graphics hint test runs");
        let text = format!(
            "{}{}",
            String::from_utf8_lossy(&run.stdout),
            String::from_utf8_lossy(&run.stderr)
        );
        assert!(
            run.status.success() && text.contains("1 tests, 0 failed"),
            "{}: {text}",
            font.display()
        );
    }
}
