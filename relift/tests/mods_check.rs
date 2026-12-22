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
fn gb_inventory_directs_rom_patches_to_build_mods() {
    let dir = tiny::scratch("mods-gb-ips");
    for file in ["palette.ips", "0123456789abcdef.ips"] {
        put(
            &dir.join("relift.toml"),
            &format!("[game]\nguest='gb'\n[[mods.bundled]]\nname='palette'\npatch='{file}'\n"),
        );
        put(&dir.join(file), "PATCH\0\x01\x52\0\x019EOF");
        let out = tiny::relift(&dir, &["--cache-dir", "cache", "mods", "list", "--json"]);
        let error = refused(&out);
        assert!(error.contains("relift build --mods"), "{error}");
    }
    std::fs::remove_dir_all(dir).unwrap();
}

#[test]
fn gb_verify_compiles_sm83_hooks_and_checks_the_bound_rom() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let dir = tiny::scratch("mods-gb-verify");
    let mut rom = relift_gb_formats::synth::rom(&Default::default());
    let image = dir.join("demo.gb");
    relift_cache::write_if_changed(&image, &rom).unwrap();
    let sha: String = relift_switch_formats::sha256(&rom)
        .iter()
        .map(|b| format!("{b:02x}"))
        .collect();
    put(
        &dir.join("relift.toml"),
        &format!(
            "[game]\nguest='gb'\nimport_dir='projects/demo/import'\nrom='demo.gb'\nrom_sha256='{sha}'\n[[mods.bundled]]\nname='palette'\nsource='palette.c'\n"
        ),
    );
    let source =
        "#include <relift/mod.h>\nRL_HOOK(rom, 0x153, RL_REG(a, uint8_t, a)) { a = 0x39; }\n";
    put(&dir.join("palette.c"), source);
    let verify = || {
        tiny::relift(
            &dir,
            &[
                "--cache-dir",
                "cache",
                "--original",
                "game.rom",
                image.to_str().unwrap(),
                "mods",
                "verify",
                "--no-build",
            ],
        )
    };
    ok(&verify());
    ok(&tiny::relift(
        &dir,
        &["--cache-dir", "cache", "mods", "check"],
    ));
    assert!(!dir.join("mods.lock").exists());
    put(&dir.join("palette.c"), &format!("{source}#error broken\n"));
    assert!(refused(&verify()).contains("broken"));
    put(
        &dir.join("palette.c"),
        &source.replace("0x153", "0x1000000"),
    );
    assert!(refused(&verify()).contains("outside"));
    put(&dir.join("palette.c"), source);
    rom[0x153] ^= 1;
    relift_cache::write_if_changed(&image, &rom).unwrap();
    assert!(refused(&verify()).contains("rom_sha256"));
    std::fs::remove_dir_all(dir).unwrap();
}

#[test]
fn gb_inventory_uses_sm83_hooks() {
    let dir = tiny::scratch("mods-gb-hooks");
    put(
        &dir.join("relift.toml"),
        "[game]\nguest='gb'\n[[mods.bundled]]\nname='palette'\nsource='palette.c'\n",
    );
    put(
        &dir.join("palette.c"),
        "RL_HOOK(rom, 0x153, RL_REG(a, uint8_t, a)) { a = 0x39; }\n",
    );
    let list = || tiny::relift(&dir, &["--cache-dir", "cache", "mods", "list", "--json"]);
    let out = list();
    ok(&out);
    let report: serde_json::Value = serde_json::from_slice(&out.stdout).expect("JSON");
    assert_eq!(report["bundled"][0]["key"], "mod.palette");
    put(&dir.join("palette.c"), "RL_HOOK(main, 0x153) {}\n");
    assert!(refused(&list()).contains("names module main"));
    std::fs::remove_dir_all(dir).unwrap();
}

fn dependency_project(dir: &Path, addon: &str, middle: &str, base: &str) {
    let mut manifest = String::from("[game]\nguest='nds'\n");
    for (name, offset, fields) in [
        ("addon", 48, addon),
        ("middle", 64, middle),
        ("base", 80, base),
    ] {
        put(
            &dir.join(format!("{name}.c")),
            &format!("RL_HOOK(arm9, {offset}) {{}}\n"),
        );
        manifest.push_str(&format!(
            "[[mods.bundled]]\nname='{name}'\nsource='{name}.c'\n{fields}\n"
        ));
    }
    put(&dir.join("relift.toml"), &manifest);
}

#[test]
fn inventory_preserves_direct_requires_without_reordering_mods() {
    let dir = tiny::scratch("mods-requires");
    dependency_project(
        &dir,
        "requires=['middle','base']",
        "requires=['base']",
        "hidden=true",
    );
    let out = tiny::relift(&dir, &["--cache-dir", "cache", "mods", "list", "--json"]);
    ok(&out);
    let report: serde_json::Value = serde_json::from_slice(&out.stdout).expect("JSON");
    let mods = &report["bundled"];
    assert_eq!(mods[0]["name"], "addon");
    assert_eq!(mods[0]["requires"], serde_json::json!(["middle", "base"]));
    assert_eq!(mods[0]["after"], serde_json::json!([]));
    assert_eq!(mods[1]["requires"], serde_json::json!(["base"]));
    assert_eq!(mods[2]["requires"], serde_json::json!([]));
    assert_eq!(mods[2]["hidden"], true);
    std::fs::remove_dir_all(dir).unwrap();
}

#[test]
fn list_and_check_reject_invalid_requires() {
    let dir = tiny::scratch("mods-invalid-requires");
    let middle = "requires=['middle']";
    let base = "requires=['base']";
    for (a, m, b, want) in [
        ("requires='base'", "", "", "requires is not a list"),
        ("requires=['base',1]", "", "", "requires lists a non-string"),
        (
            "requires=['missing']",
            "",
            "",
            "requires names unknown mod missing",
        ),
        ("requires=['addon']", "", "", "requires cycle"),
        (middle, base, "requires=['addon']", "requires cycle"),
        (
            middle,
            base,
            "exclusive=['addon']",
            "base and addon are exclusive",
        ),
        (
            "requires=['middle','base']",
            "exclusive=['base']",
            "",
            "middle and base are exclusive",
        ),
    ] {
        dependency_project(&dir, a, m, b);
        for (cmd, flag) in [("list", "--json"), ("check", "--no-compile")] {
            let out = tiny::relift(&dir, &["--cache-dir", "cache", "mods", cmd, flag]);
            let error = refused(&out);
            assert!(error.contains(want), "{cmd}: {error}");
        }
    }
    std::fs::remove_dir_all(dir).unwrap();
}

#[test]
fn nds_inventory_checks_arm32_registers_without_a_rom() {
    let dir = tiny::scratch("nds-mods-inventory");
    put(
        &dir.join("relift.toml"),
        "[game]\nguest = \"nds\"\n[[mods.bundled]]\nname = \"fast\"\nsource = \"fast.c\"\n",
    );
    let list = |reg: &str| {
        put(
            &dir.join("fast.c"),
            &format!("RL_HOOK(arm9, 0x30, RL_REG({reg}, uint32_t, len)) {{ len++; }}\n"),
        );
        tiny::relift(&dir, &["--cache-dir", "cache", "mods", "list", "--json"])
    };
    let out = list("r0");
    ok(&out);
    let report: serde_json::Value = serde_json::from_slice(&out.stdout).expect("JSON");
    assert_eq!(report["guest"], "nds");
    assert_eq!(report["bundled"][0]["name"], "fast");
    let error = refused(&list("x0"));
    assert!(
        error.contains("\"x0\" is not a register of ARM32"),
        "{error}"
    );
    std::fs::remove_dir_all(dir).unwrap();
}

#[test]
fn nds_check_validates_arm32_hooks_without_a_rom_or_switch_lock() {
    let dir = tiny::scratch("nds-mods-check");
    put(
        &dir.join("relift.toml"),
        "[game]\nguest = \"nds\"\n[[mods.bundled]]\nname = \"fast\"\nsource = \"fast.c\"\n",
    );
    let source = dir.join("fast.c");
    let valid = "#include <relift/mod.h>\nRL_HOOK(arm9, 0x62, RL_REG(r0, uint32_t, v)) { v++; }\nRL_HOOK(arm7, 0) { rl_put_u32(RL_ADDR(ov3, 4), FLAG(T)); }\nRL_HOOK(arm7_ov3, 2) {}\n";
    put(&source, valid);
    let check = || {
        tiny::relift(
            &dir,
            &["--cache-dir", "cache", "mods", "check", "--no-compile"],
        )
    };
    let summary = ok(&check());
    assert!(
        summary.contains("not compiled") && !summary.contains("mods.lock"),
        "{summary}"
    );
    for (from, to, want) in [
        ("r0", "x0", "not a register of ARM32"),
        ("arm9", "main", "RL_HOOK names module main"),
        ("ov3, 4", "ovabc, 4", "RL_ADDR names module ovabc"),
        ("0x62", "0x63", "not aligned"),
    ] {
        put(&source, &valid.replace(from, to));
        let error = refused(&check());
        assert!(error.contains(want), "{error}");
    }
    if relift_build::find_tool("clang").is_some() {
        let compile = || tiny::relift(&dir, &["--cache-dir", "cache", "mods", "check"]);
        put(&source, valid);
        let summary = ok(&compile());
        assert!(summary.contains("each compiled"), "{summary}");
        put(&source, &valid.replace("v++", "undeclared++"));
        ok(&check());
        let error = refused(&compile());
        assert!(error.contains("undeclared"), "{error}");
    }
    std::fs::remove_dir_all(dir).unwrap();
}

#[cfg(unix)]
#[test]
fn nds_check_exposes_the_same_posix_apis_to_helpers_as_build() {
    if relift_build::find_tool("clang").is_none() {
        return;
    }
    let dir = tiny::scratch("nds-mods-posix");
    put(
        &dir.join("relift.toml"),
        "[game]\nguest = \"nds\"\n[[mods.bundled]]\nname = \"files\"\nsource = \"hook.c\"\nsources = [\"helper.c\"]\n",
    );
    put(&dir.join("hook.c"), "RL_HOOK(arm9, 0) {}\n");
    put(
        &dir.join("helper.c"),
        r#"#define _POSIX_C_SOURCE 200809L
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
FILE *open_temp(char *name) {
    int fd = mkstemp(name);
    return fd < 0 || fcntl(fd, F_SETFD, FD_CLOEXEC) < 0 ? NULL : fdopen(fd, "w");
}
int read_flags(void) { return O_RDONLY | O_CLOEXEC; }
"#,
    );
    ok(&tiny::relift(
        &dir,
        &["--cache-dir", "cache", "mods", "check"],
    ));
    std::fs::remove_dir_all(dir).unwrap();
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
