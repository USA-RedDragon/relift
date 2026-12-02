//! A committed `relift.toml` that pins the game: `relift import` accepts the
//! matching dump, refuses another one with the differing fields, and keeps
//! the machine-local state out of the project file.

mod tiny;

fn import(dir: &std::path::Path, cache: &str) -> std::process::Output {
    tiny::relift(dir, &["--cache-dir", cache, "import", "../dump"])
}

fn setup(name: &str) -> (std::path::PathBuf, std::path::PathBuf, String) {
    let root = tiny::scratch(name);
    let dir = tiny::dump(&root);
    let cache = root.join("cache").display().to_string();
    (root, dir, cache)
}

fn write(dir: &std::path::Path, text: &str) {
    relift_cache::write_if_changed(&dir.join("relift.toml"), text.as_bytes()).expect("write");
}

#[test]
fn a_matching_pin_imports_and_keeps_the_file_free_of_local_state() {
    let (_root, dir, cache) = setup("import-pin-ok");
    let first = import(&dir, &cache);
    assert!(
        first.status.success(),
        "{}",
        String::from_utf8_lossy(&first.stderr)
    );
    let text = std::fs::read_to_string(dir.join("relift.toml")).expect("relift.toml");
    assert!(text.contains("[[game.module]]"), "{text}");
    for key in ["import_dir", "dump_toc", "dump ="] {
        assert!(!text.contains(key), "{text}");
    }
    let again = import(&dir, &cache);
    assert!(
        again.status.success(),
        "{}",
        String::from_utf8_lossy(&again.stderr)
    );
    assert_eq!(
        std::fs::read_to_string(dir.join("relift.toml")).expect("read"),
        text
    );
    if relift_build::find_tool("clang").is_some() {
        let out = tiny::relift(&dir, &["--cache-dir", &cache, "-j", "4", "build"]);
        assert!(
            out.status.success(),
            "{}",
            String::from_utf8_lossy(&out.stderr)
        );
    }
}

#[test]
fn a_pin_of_another_build_is_refused_with_the_differences() {
    let (_root, dir, cache) = setup("import-pin-bad");
    let first = import(&dir, &cache);
    assert!(
        first.status.success(),
        "{}",
        String::from_utf8_lossy(&first.stderr)
    );
    let text = std::fs::read_to_string(dir.join("relift.toml")).expect("relift.toml");
    let pinned = text.replace("version = 0", "version = 7").replace(
        "build_id = \"0000000000000000",
        "build_id = \"e0f3000000000000",
    );
    assert_ne!(pinned, text, "{text}");
    write(&dir, &pinned);
    let out = import(&dir, &cache);
    assert!(!out.status.success());
    let e = String::from_utf8_lossy(&out.stderr);
    assert!(e.contains("this project is for title "), "{e}");
    assert!(e.contains("v7 (main build e0f30000...)"), "{e}");
    assert!(e.contains("import the matching version"), "{e}");
    assert!(e.contains("  version: project 7, dump 0"), "{e}");
    assert!(e.contains("  main build id: project e0f3"), "{e}");
    assert_eq!(
        std::fs::read_to_string(dir.join("relift.toml")).expect("read"),
        pinned
    );
}
