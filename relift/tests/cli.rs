//! The binary as a user runs it: help and version succeed, every stub
//! subcommand says it is not implemented and fails, build and run without a
//! project say what is missing, global settings flags
//! work on either side of a subcommand, and `import` extracts synthetic
//! decrypted dumps and refuses encrypted ones.

use std::process::Output;

fn relift(args: &[&str]) -> Output {
    relift_proc::command(env!("CARGO_BIN_EXE_relift"))
        .args(args)
        .env_remove("RELIFT_JOBS")
        .current_dir(env!("CARGO_TARGET_TMPDIR"))
        .output()
        .expect("the relift binary runs")
}

fn stderr(out: &Output) -> String {
    String::from_utf8_lossy(&out.stderr).into_owned()
}

#[test]
fn help_and_version_succeed() {
    for args in [&["--help"][..], &["--version"], &["build", "--help"]] {
        let out = relift(args);
        assert!(
            out.status.success(),
            "relift {args:?} failed -- {}",
            stderr(&out)
        );
    }
}

#[test]
fn every_stub_subcommand_fails_as_not_implemented() {
    for (args, name) in [
        (&["check", "0x7100"][..], "check"),
        (&["where", "0x7100"], "where"),
    ] {
        let out = relift(args);
        assert!(!out.status.success(), "relift {args:?} succeeded");
        let err = stderr(&out);
        assert!(
            err.starts_with(&format!("relift {name}: not implemented yet; ")),
            "relift {args:?}: {err}"
        );
    }
    let out = relift(&["where", "0x7100"]);
    assert!(
        stderr(&out).contains("`relift coverage`"),
        "{}",
        stderr(&out)
    );
    let out = relift(&["check", "0x7100"]);
    assert!(
        stderr(&out).contains("`relift diff <function>`"),
        "{}",
        stderr(&out)
    );
}

#[test]
fn report_on_a_binary_file_says_it_is_not_a_stop_report() {
    let dir = std::path::PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("cli-report-binary");
    std::fs::create_dir_all(&dir).expect("the scratch dir is creatable");
    let file = dir.join("junk.bin");
    relift_cache::write_if_changed(&file, &[0xff, 0xfe, 0x00, 0x80, 0x81])
        .expect("the file writes");
    let out = relift(&["report", &file.display().to_string()]);
    assert!(!out.status.success(), "relift report succeeded");
    let err = stderr(&out);
    assert!(err.contains("not a stop report"), "{err}");
    assert!(!err.contains("UTF-8"), "{err}");
}

#[test]
fn a_toolchain_setting_that_names_no_tool_is_refused_before_the_build() {
    for (args, name) in [
        (
            &["--toolchain.clang", "/nonexistent/clang", "build"][..],
            "build",
        ),
        (&["--toolchain.ninja", "no-such-ninja-9", "run"], "run"),
    ] {
        let out = relift(args);
        assert!(!out.status.success(), "relift {args:?} succeeded");
        let err = stderr(&out);
        assert!(
            err.starts_with(&format!("relift {name}: toolchain.")),
            "relift {args:?}: {err}"
        );
        assert!(err.contains("clear it to search PATH"), "{err}");
    }
    let err = stderr(&relift(&[
        "--toolchain.clang",
        "/nonexistent/clang",
        "build",
    ]));
    assert!(err.contains("/nonexistent/clang is not a file"), "{err}");
    let err = stderr(&relift(&["--toolchain.ninja", "no-such-ninja-9", "run"]));
    assert!(err.contains("no-such-ninja-9 is not on PATH"), "{err}");
}

#[test]
fn build_and_run_without_a_project_say_what_is_missing() {
    for (args, name) in [
        (&["build"][..], "build"),
        (&["run", "--trace-os", "--strict"], "run"),
    ] {
        let out = relift(args);
        assert!(!out.status.success(), "relift {args:?} succeeded");
        let err = stderr(&out);
        assert!(
            err.starts_with(&format!("relift {name}: relift.toml")),
            "relift {args:?} -- {err}"
        );
        assert!(
            err.contains("run `relift import <dump>` here first"),
            "{err}"
        );
        assert_eq!(err.lines().count(), 1, "{err}");
    }
    let err = stderr(&relift(&["build", "--target", "a", "--target", "b"]));
    assert!(
        err.contains("target a: only one target builds at a time"),
        "{err}"
    );
}

#[test]
fn quiet_build_hides_the_cpu_change_note_but_not_a_build_error() {
    let root = std::path::PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("quiet-cpu-note");
    let project = root.join("project");
    let cache = root.join("cache");
    let host = cache.join("projects/project/build/host");
    std::fs::create_dir_all(&project).unwrap();
    std::fs::create_dir_all(&host).unwrap();
    let cpu = host.join("cpu");
    let cache = cache.to_str().unwrap();

    for quiet in [false, true] {
        relift_cache::write_if_changed(&cpu, b"any-pc\n").unwrap();
        let mut cmd = relift_proc::command(env!("CARGO_BIN_EXE_relift"));
        cmd.args(["--cache-dir", cache, "--cpu", "this-computer", "build"])
            .current_dir(&project)
            .env("RELIFT_JOBS", "1")
            .env("NO_COLOR", "1");
        if quiet {
            cmd.arg("--quiet");
        }
        let out = cmd.output().expect("the relift binary runs");
        let err = stderr(&out);
        assert_eq!(out.status.code(), Some(1), "{err}");
        assert_eq!(std::fs::read_to_string(&cpu).unwrap(), "this-computer\n");
        assert!(
            err.contains("relift build: relift.toml: not found"),
            "{err}"
        );
        assert_eq!(
            err.contains("cpu: this-computer (was any-pc): the compiled objects are rebuilt"),
            !quiet,
            "{err}"
        );
    }
}

#[test]
fn settings_flags_work_before_and_after_a_subcommand() {
    for args in [
        &["-j", "2", "build"][..],
        &["build", "--jobs", "2", "--target", "x"],
    ] {
        let err = stderr(&relift(args));
        assert!(
            err.starts_with("relift build: "),
            "relift {args:?} did not reach the subcommand -- {err}"
        );
    }
}

#[test]
fn relift_toml_in_the_working_dir_is_read() {
    let dir = std::path::PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("relift-toml");
    std::fs::create_dir_all(&dir).expect("the scratch dir is creatable");
    relift_cache::write_if_changed(&dir.join("relift.toml"), b"jobs = \"from-file\"\n")
        .expect("the config file is writable");
    let out = relift_proc::command(env!("CARGO_BIN_EXE_relift"))
        .args(["check", "x"])
        .current_dir(&dir)
        .output()
        .expect("the relift binary runs");
    assert!(
        !out.status.success() && stderr(&out).contains("jobs"),
        "{}",
        stderr(&out)
    );
}

#[test]
fn the_project_tables_share_the_file_with_the_settings() {
    let dir = std::path::PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("relift-toml-project");
    std::fs::create_dir_all(&dir).expect("the scratch dir is creatable");
    relift_cache::write_if_changed(
        &dir.join("relift.toml"),
        b"jobs = 2\n\n[game]\nguest = \"linux\"\nname = \"Example Project 2\"\n\n[hints]\ncode = []\n",
    )
    .expect("the project file is writable");
    let out = relift_proc::command(env!("CARGO_BIN_EXE_relift"))
        .args(["check", "x"])
        .current_dir(&dir)
        .output()
        .expect("the relift binary runs");
    assert!(
        stderr(&out).starts_with("relift check: not implemented yet; "),
        "{}",
        stderr(&out)
    );
    relift_cache::write_if_changed(&dir.join("relift.toml"), b"jobz = 2\n[game]\n")
        .expect("the project file is writable");
    let out = relift_proc::command(env!("CARGO_BIN_EXE_relift"))
        .args(["check", "x"])
        .current_dir(&dir)
        .output()
        .expect("the relift binary runs");
    assert!(stderr(&out).contains("jobz"), "{}", stderr(&out));
}

#[test]
fn a_game_toml_is_refused_with_the_new_name() {
    let dir = std::path::PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("relift-old-project");
    std::fs::create_dir_all(&dir).expect("the scratch dir is creatable");
    relift_cache::write_if_changed(&dir.join("game.toml"), b"[game]\nguest = \"gb\"\n")
        .expect("the old file is writable");
    let out = relift_proc::command(env!("CARGO_BIN_EXE_relift"))
        .args(["build"])
        .current_dir(&dir)
        .output()
        .expect("the relift binary runs");
    assert!(!out.status.success());
    let err = stderr(&out);
    assert!(
        err.contains("game.toml") && err.contains("relift.toml"),
        "{err}"
    );
}

#[test]
fn settings_resources_checks_the_selected_targets_and_job_cost() {
    let out = relift(&[
        "settings",
        "--resources",
        "host,android-arm64",
        "--jobs",
        "3",
        "--emit.shard-kib",
        "2048",
        "--toolchain.ninja",
        "missing-ninja-fixture",
    ]);
    assert!(out.status.success(), "{}", stderr(&out));
    let doc: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
    assert_eq!(doc["jobs"], 3);
    assert_eq!(doc["job_bytes"], relift_build::compile_memory(2048 << 10));
    assert_eq!(doc["tools"]["Ninja"], false);
    assert!(doc["tools"]["Android SDK"].is_boolean());
    assert!(doc["tools"]["C compiler"].is_boolean());
    assert!(doc["available_bytes"].is_null() || doc["available_bytes"].is_u64());
    assert!(
        !relift(&["settings", "--resources", "made-up"])
            .status
            .success()
    );
}

fn check_launcher_fields(value: &serde_json::Value) {
    if value["x-relift-launcher"] == "settings" {
        assert!(!value["title"].as_str().unwrap().trim().is_empty());
        let help = value["x-relift-help"].as_str().unwrap();
        assert!(!help.trim().is_empty() && !help.contains(['\r', '\n']));
        match value["type"].as_str() {
            Some("boolean") => assert!(value["default"].is_boolean()),
            Some("string") => {
                let choices = value["enum"].as_array().unwrap();
                assert!(choices.iter().all(serde_json::Value::is_string));
                assert!(choices.contains(&value["default"]));
                assert_eq!(
                    choices.len(),
                    value["x-relift-labels"].as_array().unwrap().len()
                );
            }
            _ => panic!("unknown launcher control: {value}"),
        }
    }
    if let Some(fields) = value.as_object() {
        fields.values().for_each(check_launcher_fields);
    }
}

#[test]
fn settings_json_describes_launcher_build_controls() {
    use serde_json::json;
    use std::env::consts::{ARCH, OS};

    let out = relift(&["settings", "--json"]);
    assert!(out.status.success(), "{}", stderr(&out));
    let schema: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
    let targets = schema["x-relift-targets"]
        .as_array()
        .expect("build targets");
    let os = match OS {
        "linux" => "Linux",
        "windows" => "Windows",
        "macos" => "macOS",
        other => other,
    };
    let arch = match ARCH {
        "x86_64" => "x86-64",
        "aarch64" => "ARM64",
        other => other,
    };
    assert_eq!(targets[0], json!({"id":"host", "os":os, "arch":arch}));
    let mut ids = std::collections::HashSet::new();
    for target in targets {
        let id = target["id"].as_str().unwrap();
        assert!(ids.insert(id), "duplicate target {id}");
        relift::cross::target(id).expect("a valid --target");
        for key in ["os", "arch"] {
            assert!(!target[key].as_str().unwrap().trim().is_empty());
        }
    }
    assert!(ids.contains("android-arm64") && ids.contains("android-x64"));
    for id in ["ios-arm64", "ios-sim-arm64"] {
        assert_eq!(ids.contains(id), OS == "macos");
    }

    let types = schema["x-relift-build-types"].as_object().unwrap();
    assert_eq!(
        types["gb"],
        json!({
            "title":"Build type", "type":"string", "default":"release",
            "enum":["release", "dev"], "x-relift-labels":["Release", "Development"],
            "x-relift-help":"Development favors shorter builds.", "x-relift-launcher":"settings"
        })
    );
    assert_eq!(types["gbc"], types["gb"]);
    for guest in relift::guests::GUESTS {
        assert_eq!(
            types.contains_key(guest.key),
            guest.dev_build && guest.input.contains("cartridge"),
            "{}",
            guest.key
        );
    }
    assert!(!types.contains_key("switch") && !types.contains_key("switch2"));
    check_launcher_fields(&schema);
    let props = &schema["properties"];
    for key in [
        "jobs",
        "cache-dir",
        "color",
        "runtime-dir",
        "cpu",
        "shader-math",
    ] {
        assert!(props[key].is_object());
        assert_ne!(props[key]["x-relift-launcher"], "settings", "{key}");
    }
    assert!(props["package"]["properties"]["appimage"].is_object());
    for group in ["package", "toolchain"] {
        for (key, field) in props[group]["properties"].as_object().unwrap() {
            assert_ne!(field["x-relift-launcher"], "settings", "{group}.{key}");
        }
    }
}

#[test]
fn settings_json_describes_every_setting_with_its_default() {
    let dir = std::path::PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("relift-settings-json");
    std::fs::create_dir_all(&dir).expect("the scratch dir is creatable");
    let out = relift_proc::command(env!("CARGO_BIN_EXE_relift"))
        .args(["settings", "--json"])
        .current_dir(&dir)
        .output()
        .expect("the relift binary runs");
    assert!(out.status.success(), "{}", stderr(&out));
    let doc = String::from_utf8(out.stdout).expect("the schema is UTF-8");
    assert!(
        doc.starts_with('{') && doc.trim_end().ends_with('}'),
        "{doc}"
    );
    for key in [
        "\"properties\"",
        "\"toolchain\"",
        "\"emit\"",
        "\"package\"",
        "\"default\"",
    ] {
        assert!(doc.contains(key), "{key} missing from {doc}");
    }
}

#[test]
fn the_example_config_loads() {
    let example =
        std::path::PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../relift.example.toml");
    let dir = std::path::PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("relift-example");
    std::fs::create_dir_all(&dir).expect("the scratch dir is creatable");
    relift_cache::write_if_changed(
        &dir.join("relift.toml"),
        &std::fs::read(&example).expect("relift.example.toml reads"),
    )
    .expect("the config file is writable");
    let out = relift_proc::command(env!("CARGO_BIN_EXE_relift"))
        .args(["check", "x"])
        .current_dir(&dir)
        .output()
        .expect("the relift binary runs");
    assert!(
        stderr(&out).starts_with("relift check: not implemented yet; "),
        "{}",
        stderr(&out)
    );
}

fn import_in(dir: &std::path::Path, args: &[&str]) -> Output {
    relift_proc::command(env!("CARGO_BIN_EXE_relift"))
        .args(args)
        .env_remove("RELIFT_CACHE_DIR")
        .current_dir(dir)
        .output()
        .expect("the relift binary runs")
}

/// The bytes of `path` in the romfs imported into folder `dir`.
fn romfs_file(dir: &std::path::Path, path: &str) -> Vec<u8> {
    use relift_switch_formats::{romfs::Romfs, romfs_image};
    let found = romfs_image::find(dir).expect("an imported romfs");
    let r = Romfs::open(romfs_image::open(found.path()).expect("it opens")).expect("it parses");
    let f = r
        .files()
        .iter()
        .find(|f| f.path == path)
        .expect("the file is in the romfs");
    let mut out = Vec::new();
    r.copy_file(f, &mut out).expect("it reads");
    out
}

fn scratch(name: &str) -> std::path::PathBuf {
    let root = std::path::PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join(name);
    let _ = std::fs::remove_dir_all(&root);
    std::fs::create_dir_all(root.join("game")).expect("the project dir is creatable");
    root.canonicalize().expect("the scratch dir resolves")
}

#[test]
fn import_reads_an_extracted_tree_and_picks_the_update() {
    let root = scratch("cli-import-tree");
    let project = root.join("game");
    let g = relift_switch_formats::synth::game();
    g.write_tree(&root.join("dump")).expect("the tree writes");
    let dump = root.join("dump").display().to_string();
    let cache = root.join("cache").display().to_string();

    let out = import_in(&project, &["--cache-dir", &cache, "import", &dump]);
    assert!(out.status.success(), "{}", stderr(&out));
    let import = root.join("cache/projects/game/import");
    assert_eq!(romfs_file(&import, "readme.txt"), b"version 2");
    assert!(import.join("romfs.img").is_file() && !import.join("romfs").exists());
    assert_eq!(
        romfs_file(&import.join("dlc/0100123456781001/0"), "dlc.txt"),
        b"add-on"
    );
    let table = std::fs::read_to_string(import.join("modules.toml")).expect("module table");
    assert!(table.contains("name = \"nnSdk\""), "{table}");
    let game = std::fs::read_to_string(project.join("relift.toml")).expect("relift.toml stub");
    assert!(game.contains("title_id = \"0100123456780000\""), "{game}");
    assert!(game.contains("version = 131072"), "{game}");

    let older = root.join("cache/older");
    let older_s = older.display().to_string();
    let args = [
        "--cache-dir",
        &older_s,
        "import",
        &dump,
        "--update",
        "65536",
    ];
    let out = import_in(&project, &args);
    assert!(!out.status.success());
    assert!(
        stderr(&out).contains("this project is for title 0100123456780000 v131072"),
        "{}",
        stderr(&out)
    );
    std::fs::remove_file(project.join("relift.toml")).expect("relift.toml is removable");
    let out = import_in(
        &project,
        &[
            "--cache-dir",
            &older_s,
            "import",
            &dump,
            "--update",
            "65536",
        ],
    );
    assert!(out.status.success(), "{}", stderr(&out));
    assert_eq!(
        romfs_file(&older.join("projects/game/import"), "readme.txt"),
        b"version 1"
    );

    let out = import_in(
        &project,
        &["--cache-dir", &cache, "import", &dump, "--update", "3"],
    );
    assert!(!out.status.success());
    let err = stderr(&out);
    assert!(
        err.starts_with("relift import: ") && err.contains("no update 3"),
        "{err}"
    );
}

#[test]
fn import_reads_a_nup_and_picks_the_base() {
    let root = scratch("cli-import-nup");
    let project = root.join("game");
    let g = relift_switch_formats::synth::game();
    let file = root.join("game.nup");
    relift_cache::write_if_changed(&file, &g.nup()).expect("the fixture is writable");
    let file = file.display().to_string();
    let cache = root.join("cache").display().to_string();
    let out = import_in(
        &project,
        &["--cache-dir", &cache, "import", "--update", "base", &file],
    );
    assert!(out.status.success(), "{}", stderr(&out));
    let import = root.join("cache/projects/game/import");
    assert_eq!(romfs_file(&import, "readme.txt"), b"version 0");
    assert!(import.join("romfs.map").is_file() && !import.join("romfs").exists());
    let game = std::fs::read_to_string(project.join("relift.toml")).expect("relift.toml stub");
    assert!(game.contains("version = 0"), "{game}");
}

#[test]
fn import_refuses_encrypted_dumps_pointing_to_a_separate_tool() {
    let root = scratch("cli-import-encrypted");
    let project = root.join("game");
    let mut nsp = vec![0u8; 0x400];
    nsp[..4].copy_from_slice(b"PFS0");
    let mut plain_header = vec![0u8; 0x400];
    plain_header[0x200..0x204].copy_from_slice(b"NCA3");
    let noise: Vec<u8> = (0..0x400u32).map(|i| (i * 37 % 251) as u8).collect();
    let cache = root.join("cache").display().to_string();
    for (name, bytes) in [
        ("game.nsp", &nsp),
        ("game.nsz", &noise),
        ("card.xci", &noise),
        ("card.xcz", &noise),
        ("program.nca", &noise),
        ("program.ncz", &noise),
        ("renamed.dat", &nsp),
        ("renamed.bin", &plain_header),
    ] {
        let file = root.join(name);
        relift_cache::write_if_changed(&file, bytes).expect("the fixture is writable");
        let file = file.display().to_string();
        let out = import_in(&project, &["--cache-dir", &cache, "import", &file]);
        assert!(!out.status.success());
        let err = stderr(&out);
        assert_eq!(err.trim_end().lines().count(), 1, "{err}");
        assert!(
            err.starts_with(&format!(
                "relift import: {file}: relift reads decrypted dumps only"
            )) && err.contains("convert an encrypted dump with a separate tool first"),
            "{err}"
        );
    }
    let keys_file = ["prod", ".keys"].concat();
    let out = import_in(&project, &["--keys", &keys_file, "import", "x"]);
    assert!(!out.status.success(), "the keys setting is gone");
}

#[test]
fn a_relative_cache_dir_is_taken_from_the_working_directory() {
    let root = scratch("cli-relative-cache");
    let project = root.join("game");
    let rom = root.join("synth.gba");
    let image = relift_gba_formats::synth::rom(&relift_gba_formats::synth::Spec::default());
    relift_cache::write_if_changed(&rom, &image).expect("the ROM is writable");
    let rom = rom.display().to_string();
    let out = import_in(&project, &["--cache-dir", "rel-cache", "import", &rom]);
    assert!(out.status.success(), "{}", stderr(&out));
    let game = std::fs::read_to_string(project.join("relift.toml")).expect("relift.toml");
    let import = project.join("rel-cache/projects/game/import");
    assert!(import.join("rom.gba").is_file(), "{game}");
    let want = format!("import_dir = {:?}", import.display().to_string());
    assert!(game.lines().any(|l| l == want), "{game}");
}
