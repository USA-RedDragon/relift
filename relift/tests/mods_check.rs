//! `relift mods check` (no game data) and `relift mods verify` (the
//! player's dump) on the tiny program's project. Skipped with a note when
//! clang is not on `PATH`.

mod tiny;

use std::path::{Path, PathBuf};

fn put(path: &Path, text: &str) {
    std::fs::create_dir_all(path.parent().expect("parent")).expect("dir");
    relift_cache::write_if_changed(path, text.as_bytes()).expect("write");
}

struct Project {
    root: PathBuf,
    dir: PathBuf,
    cache: String,
    manifest: String,
}

impl Project {
    /// The tiny program imported, with one bundled mod hooking `main+0x30`
    /// that reads the int setting `speed`.
    fn new(name: &str) -> Option<Project> {
        if relift_build::find_tool("clang").is_none() {
            relift_build::skip_test("no clang on PATH");
            return None;
        }
        let root = tiny::scratch(name);
        let dir = tiny::dump(&root);
        let cache = root.join("cache").display().to_string();
        let out = tiny::relift(&dir, &["--cache-dir", &cache, "import", "../dump"]);
        assert!(
            out.status.success(),
            "{}",
            String::from_utf8_lossy(&out.stderr)
        );
        let manifest = std::fs::read_to_string(dir.join("relift.toml")).expect("relift.toml");
        let p = Project {
            root,
            dir,
            cache,
            manifest,
        };
        p.mods(
            "[settings.speed]\ntype = \"int\"\ndefault = 1\nmin = 1\nmax = 4\n",
            "#include <relift/mod.h>\n\nRL_HOOK(main, 0x30, RL_REG(x1, uint64_t, len)) {\n    len *= (uint64_t)relift_setting_int(\"speed\");\n    if (relift_setting_int(\"video.frame_cap\") > 60)\n        len += 1;\n}\n",
        );
        Some(p)
    }

    /// Sets the mod's settings tables and C source.
    fn mods(&self, settings: &str, source: &str) {
        put(
            &self.dir.join("relift.toml"),
            &format!(
                "{}\n[[mods.bundled]]\nname = \"fast\"\nsource = \"mods/fast.c\"\n\n{settings}",
                self.manifest
            ),
        );
        put(&self.dir.join("mods/fast.c"), source);
    }

    fn relift(&self, args: &[&str]) -> std::process::Output {
        let mut all = vec!["--cache-dir", &self.cache];
        all.extend_from_slice(args);
        tiny::relift(&self.dir, &all)
    }

    fn lock(&self) -> String {
        std::fs::read_to_string(self.dir.join("mods.lock")).expect("mods.lock")
    }
}

#[test]
fn inventory_reports_bundled_sources_and_their_schema() {
    let Some(p) = Project::new("mods-inventory") else {
        return;
    };
    ok(&p.relift(&["mods", "verify", "--update", "--no-build"]));
    let out = p.relift(&["mods", "list", "--json"]);
    ok(&out);
    let report: serde_json::Value = serde_json::from_slice(&out.stdout).expect("JSON");
    assert_eq!(report["bundled"][0]["name"], "fast");
    assert_eq!(report["bundled"][0]["hash"].as_str().unwrap().len(), 64);
    assert!(
        report["settings"]
            .as_array()
            .unwrap()
            .iter()
            .any(|s| s["key"] == "speed")
    );
    std::fs::remove_dir_all(p.root).unwrap();
}

#[test]
fn preview_matches_imported_modules_and_detects_conflicts() {
    let Some(p) = Project::new("mods-preview") else {
        return;
    };
    let patch = |name: &str, id: &str, bytes: &str| {
        put(
            &p.dir.join(name),
            &format!("@nsobid-{id}\n@enabled\n00000130 {bytes}\n@stop\n"),
        );
    };
    patch("one.pchtxt", "0000000000000000", "01000000");
    patch("two.pchtxt", "0000000000000000", "02000000");
    patch("other.pchtxt", "ffffffffffffffff", "03000000");
    let preview =
        |paths: &str| p.relift(&["mods", "preview", "--guest", "switch", "--mods", paths]);
    let out = preview("one.pchtxt");
    ok(&out);
    let rows: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
    assert_eq!(rows[0]["name"], "one.pchtxt");
    assert_eq!(rows[0]["code"], true);
    refused(&preview("one.pchtxt,two.pchtxt"));
    refused(&preview("other.pchtxt"));
    put(&p.dir.join("textures/romfs/x"), "art");
    let out = preview("textures");
    ok(&out);
    let rows: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
    assert_eq!(rows[0]["code"], false);
    std::fs::remove_dir_all(p.root).unwrap();
}

fn ok(out: &std::process::Output) -> String {
    let e = String::from_utf8_lossy(&out.stderr).into_owned();
    assert!(out.status.success(), "{e}");
    e
}

fn refused(out: &std::process::Output) -> String {
    let e = String::from_utf8_lossy(&out.stderr).into_owned();
    assert!(!out.status.success(), "should be refused: {e}");
    e
}

#[test]
fn check_needs_a_lock_that_verify_writes_and_then_checks_without_the_game() {
    let Some(p) = Project::new("mods-check-lock") else {
        return;
    };
    let e = refused(&p.relift(&["mods", "check"]));
    assert!(e.contains("mods.lock is missing"), "{e}");
    let e = ok(&p.relift(&["mods", "verify", "--update", "--no-build"]));
    assert!(e.contains("wrote mods.lock: 1 site fingerprints"), "{e}");
    let lock = p.lock();
    assert!(
        lock.contains("mod = \"fast\"\nkind = \"hook\"\nat = \"main+0x30\""),
        "{lock}"
    );
    assert!(lock.contains("[modules]\nmain = \""), "{lock}");
    // The game is no longer needed: check reads only the repository.
    std::fs::remove_dir_all(p.root.join("cache")).expect("drop the import");
    let e = ok(&p.relift(&["mods", "check"]));
    assert!(
        e.contains("1 mods (1 with C, each compiled), 1 settings, 1 sites"),
        "{e}"
    );
    // A moved hook leaves the lock behind until verify --update.
    p.mods(
        "[settings.speed]\ntype = \"int\"\ndefault = 1\nmin = 1\nmax = 4\n",
        "#include <relift/mod.h>\n\nRL_HOOK(main, 0x34, RL_REG(x1, uint64_t, len)) {\n    len *= (uint64_t)relift_setting_int(\"speed\");\n}\n",
    );
    let e = refused(&p.relift(&["mods", "check"]));
    assert!(
        e.contains("mods/fast.c:3: hook main+0x34 has no fingerprint in mods.lock"),
        "{e}"
    );
    assert!(
        e.contains("mod fast hook main+0x30 is no site of the mods any more"),
        "{e}"
    );
}

#[test]
fn verify_catches_game_code_that_is_not_what_the_lock_says() {
    let Some(p) = Project::new("mods-check-verify") else {
        return;
    };
    ok(&p.relift(&["mods", "verify", "--update", "--no-build"]));
    let e = ok(&p.relift(&["mods", "verify", "--no-build"]));
    assert!(e.contains("1 site fingerprints match the dump"), "{e}");
    let lock = p.lock();
    let at = lock.find("sha256 = \"").expect("a fingerprint") + 10;
    let flipped = if &lock[at..=at] == "0" { "1" } else { "0" };
    let bad = format!("{}{flipped}{}", &lock[..at], &lock[at + 1..]);
    relift_cache::write_if_changed(&p.dir.join("mods.lock"), bad.as_bytes()).expect("write");
    ok(&p.relift(&["mods", "check"]));
    let e = refused(&p.relift(&["mods", "verify", "--no-build"]));
    assert!(
        e.contains(
            "mods/fast.c:3: the game's code at hook main+0x30 is not what the mod was written for"
        ),
        "{e}"
    );
}

#[test]
fn check_names_each_setting_compile_and_module_problem() {
    let Some(p) = Project::new("mods-check-problems") else {
        return;
    };
    ok(&p.relift(&["mods", "verify", "--update", "--no-build"]));
    p.mods(
        "[settings.speed]\ntype = \"int\"\ndefault = 1\nmin = 1\nmax = 4\n\n[settings.unused]\ntype = \"bool\"\ndefault = false\n",
        "#include <relift/mod.h>\n\nRL_HOOK(main, 0x30, RL_REG(x1, uint64_t, len)) {\n    len *= (uint64_t)relift_setting_int(\"sped\");\n    undeclared = 1;\n}\nRL_HOOK(sub, 0x10) {}\n",
    );
    let e = refused(&p.relift(&["mods", "check"]));
    assert!(e.contains("mods/fast.c:4:"), "{e}");
    assert!(e.contains("sped"), "{e}");
    assert!(
        e.contains("setting unused is declared but no mod or override reads it"),
        "{e}"
    );
    assert!(
        e.contains("RL_HOOK names module sub, which relift.toml does not pin"),
        "{e}"
    );
    assert!(e.contains("fast.c:5:") && e.contains("undeclared"), "{e}");
    let e = refused(&p.relift(&["mods", "check", "--no-compile"]));
    assert!(!e.contains("does not compile"), "{e}");
}
