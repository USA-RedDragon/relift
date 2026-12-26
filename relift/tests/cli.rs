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
fn info_reads_non_executable_appimage() {
    let root = scratch(&format!("cli-appimage-info-{}", std::process::id()));
    let path = root.join("fixture.AppImage");
    let mut image = vec![0; 128];
    image[..7].copy_from_slice(b"\x7fELF\x02\x01\x01");
    image[8..11].copy_from_slice(b"AI\x02");
    image[40..48].copy_from_slice(&64u64.to_le_bytes());
    image[52..54].copy_from_slice(&64u16.to_le_bytes());
    image[58..60].copy_from_slice(&64u16.to_le_bytes());
    image[60..62].copy_from_slice(&1u16.to_le_bytes());
    image.extend_from_slice(include_bytes!("fixtures/appimage-info.squashfs"));
    relift_cache::write_if_changed(&path, &image).unwrap();

    let out = relift(&["info", path.to_str().unwrap()]);
    assert!(out.status.success(), "{}", stderr(&out));
    assert_eq!(out.stdout, b"{\"fixture\":\"appimage metadata\"}\n");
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
fn build_and_run_reject_an_invalid_project_guest() {
    let root = scratch(&format!("cli-invalid-guest-{}", std::process::id())).join("game");
    let manifest = root.join("relift.toml");
    for (value, error) in [
        ("\"not-a-guest\"", "unknown guest \"not-a-guest\""),
        ("123", "game.guest must be a string"),
    ] {
        relift_cache::write_if_changed(&manifest, format!("[game]\nguest = {value}\n").as_bytes())
            .unwrap();
        for command in ["build", "run"] {
            let out = relift_proc::command(env!("CARGO_BIN_EXE_relift"))
                .current_dir(&root)
                .args(["--cache-dir", root.join("cache").to_str().unwrap(), command])
                .output()
                .unwrap();
            assert!(!out.status.success(), "relift {command} succeeded");
            assert!(stderr(&out).contains(error), "{}", stderr(&out));
        }
    }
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
    let root = scratch(&format!("cli-no-project-{}", std::process::id()));
    let project = root.join("game");
    let run = |args: &[&str]| {
        relift_proc::command(env!("CARGO_BIN_EXE_relift"))
            .args(args)
            .env_remove("RELIFT_JOBS")
            .env_remove("RELIFT_CACHE_DIR")
            .env("XDG_CACHE_HOME", root.join("cache"))
            .env("XDG_CONFIG_HOME", root.join("config"))
            .env_remove("RELIFT_LIBVPX_DIR")
            .env_remove("RELIFT_DAV1D_DIR")
            .current_dir(&project)
            .output()
            .expect("the relift binary runs")
    };
    for (args, name) in [
        (&["build"][..], "build"),
        (&["run", "--trace-os", "--strict"], "run"),
        (&["build", "--target", "ios-arm64"], "build"),
    ] {
        let out = run(args);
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
    let err = stderr(&run(&["build", "--target", "a", "--target", "b"]));
    assert!(
        err.contains("target a: only one target builds at a time"),
        "{err}"
    );
    assert!(!root.join("cache/relift/sdk").exists());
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
fn linux_preflights_bindings_even_without_an_explicit_program() {
    let dir = std::path::PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("linux-preflight");
    std::fs::create_dir_all(&dir).unwrap();
    relift_cache::write_if_changed(&dir.join("relift.toml"), b"[game]\nguest='linux'\n").unwrap();
    for (slot, message) in [
        ("game.import_dir", "game.program"),
        ("game.rom", "game.rom is not applicable"),
    ] {
        let out = relift_proc::command(env!("CARGO_BIN_EXE_relift"))
            .current_dir(&dir)
            .args(["--original", slot, "absent", "settings", "--json"])
            .output()
            .unwrap();
        assert!(!out.status.success(), "accepted {slot}");
        assert!(stderr(&out).contains(message), "{}", stderr(&out));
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

#[cfg(target_os = "linux")]
#[test]
fn appimage_preflight_checks_the_loader_without_fetching() {
    let cache = std::path::Path::new(env!("CARGO_TARGET_TMPDIR")).join("loader-probe");
    let _ = std::fs::remove_dir_all(&cache);
    let canonical_cache = |path: &std::path::Path| {
        path.parent()
            .unwrap()
            .canonicalize()
            .unwrap()
            .join(path.file_name().unwrap())
    };
    let tools = |policy| {
        let out = relift(&[
            "settings",
            "--resources",
            "host",
            "--cache-dir",
            cache.to_str().unwrap(),
            "--package.appimage",
            policy,
        ]);
        assert!(out.status.success(), "{}", stderr(&out));
        let probe = serde_json::from_slice::<serde_json::Value>(&out.stdout).unwrap();
        let arch = std::env::consts::ARCH;
        if policy == "always" && relift::appimage_runtime::expected(arch).is_some() {
            let mut runtime = probe["appimage_runtime"].clone();
            let reported = std::path::Path::new(runtime["cache"].as_str().unwrap());
            runtime["cache"] = serde_json::json!(canonical_cache(reported));
            assert_eq!(
                runtime,
                serde_json::json!({
                    "tag": relift::appimage_runtime::TAG,
                    "legacy_tag": "toolchain-appimage-runtime-20251108-r2",
                    "arch": arch,
                    "sha256": relift::appimage_runtime::expected(arch),
                    "cache": canonical_cache(&cache),
                })
            );
        } else {
            assert!(probe.get("appimage_runtime").is_none());
        }
        probe["tools"].clone()
    };
    assert_eq!(tools("always")["AppImage runtime"], false);
    assert!(!cache.exists());
    assert!(tools("never").get("AppImage runtime").is_none());
    let path = relift::appimage_runtime::path(&cache, std::env::consts::ARCH);
    std::fs::create_dir_all(path.parent().unwrap()).unwrap();
    relift_cache::write_if_changed(&path, b"wrong pin").unwrap();
    assert_eq!(tools("always")["AppImage runtime"], false);
    assert_eq!(std::fs::read(path).unwrap(), b"wrong pin");
}

#[cfg(target_os = "linux")]
#[test]
fn appimage_preflight_follows_native_packaging() {
    use relift::guests::{GUESTS, Package};
    let dir = std::path::Path::new(env!("CARGO_TARGET_TMPDIR")).join("native-packaging");
    std::fs::create_dir_all(&dir).unwrap();
    let probe = |manifest: &str, args: &[&str], supported: bool, needs_tools: bool| {
        relift_cache::write_if_changed(&dir.join("relift.toml"), manifest.as_bytes()).unwrap();
        let out = relift_proc::command(env!("CARGO_BIN_EXE_relift"))
            .current_dir(&dir)
            .args(["settings", "--cache-dir", "cache", "--resources"])
            .args(args)
            .output()
            .unwrap();
        assert!(out.status.success(), "{}", stderr(&out));
        let doc: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
        for tool in ["AppImage runtime", "AppImage tool"] {
            assert_eq!(
                doc["tools"][tool].is_boolean(),
                needs_tools,
                "{manifest} {args:?}: {doc}"
            );
        }
        assert_eq!(doc["appimage_supported"], supported, "{manifest} {args:?}");
        assert_eq!(
            doc.get("appimage_runtime").is_some(),
            needs_tools && relift::appimage_runtime::expected(std::env::consts::ARCH).is_some()
        );
    };
    let host = &["host", "--package.appimage", "always"];
    for guest in GUESTS {
        let supported = guest.package == Package::Always;
        probe(
            &format!("[game]\nguest = '{}'", guest.key),
            host,
            supported,
            supported,
        );
    }
    probe("[game]", host, true, true);
    probe(
        "[game]",
        &["host", "--package.appimage", "never"],
        true,
        false,
    );
    probe("[game]", &["android-arm64"], false, false);
    relift_cache::write_if_changed(&dir.join("module.bin"), b"\0asm\x01\0\0\0").unwrap();
    probe("", &["host", "--source", "module.bin"], false, false);
    probe("", &["host", "--source", "unknown"], true, true);
}

#[test]
fn windows_guest_needs_zig_even_with_a_clang_driver() {
    let root = scratch("cli-managed-tools");
    let project = root.join("game");
    relift_cache::write_if_changed(&project.join("relift.toml"), b"[game]\nguest='windows'\n")
        .unwrap();
    let exe = env!("CARGO_BIN_EXE_relift");
    for managed in [false, true] {
        let mut cmd = relift_proc::command(exe);
        cmd.current_dir(&project)
            .env("PATH", &project)
            .env_remove("RELIFT_ZIG")
            .env_remove("RELIFT_NINJA")
            .args([
                "settings",
                "--cache-dir",
                "cache",
                "--resources",
                "host",
                "--toolchain.clang",
                exe,
            ]);
        if managed {
            cmd.env("RELIFT_ZIG", exe).env("RELIFT_NINJA", exe);
        }
        let out = cmd.output().unwrap();
        assert!(out.status.success(), "{}", stderr(&out));
        let doc: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
        assert_eq!(doc["tools"]["C compiler"], managed);
        assert_eq!(doc["tools"]["Ninja"], managed);
    }
}

#[cfg(unix)]
#[test]
fn resources_use_effective_execute_access_without_starting_tools() {
    use std::os::unix::fs::PermissionsExt;
    let dir = scratch("effective-access");
    let tool = dir.join("compiler");
    relift_cache::write_if_changed(&tool, b"#!/bin/sh\n: > executed\n").unwrap();
    for mode in [0o600, 0o650, 0o700] {
        std::fs::set_permissions(&tool, std::fs::Permissions::from_mode(mode)).unwrap();
        let control = relift_proc::command("/bin/sh")
            .args(["-c", "test -x \"$1\"", "control"])
            .arg(&tool)
            .status()
            .unwrap();
        assert!(matches!(control.code(), Some(0 | 1)));
        let path = tool.to_str().unwrap();
        let out = import_in(
            &dir,
            &[
                "settings",
                "--resources",
                "host",
                "--toolchain.clang",
                path,
                "--toolchain.ninja",
                path,
            ],
        );
        assert!(out.status.success(), "{out:?}");
        let doc: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
        for name in ["C compiler", "Ninja"] {
            assert_eq!(doc["tools"][name], control.success(), "{name} {mode:o}");
        }
        assert!(!dir.join("executed").exists());
    }
}

#[cfg(unix)]
#[test]
fn resources_check_bare_commands_on_path_not_in_the_project() {
    let root = scratch("preflight-path");
    let project = root.join("game");
    let name = "project-tool";
    let bin = root.join(name);
    let local = project.join(name);
    for on_path in [true, false] {
        std::os::unix::fs::symlink("/bin/sh", if on_path { &bin } else { &local }).unwrap();
        let out = relift_proc::command(env!("CARGO_BIN_EXE_relift"))
            .current_dir(&project)
            .args([
                "settings",
                "--resources",
                "host",
                "--toolchain.clang",
                name,
                "--toolchain.ninja",
                name,
            ])
            .env("PATH", &root)
            .output()
            .unwrap();
        assert!(out.status.success(), "{out:?}");
        let doc: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
        assert_eq!(doc["tools"]["C compiler"], on_path);
        assert_eq!(doc["tools"]["Ninja"], on_path);
        if on_path {
            std::fs::remove_file(&bin).unwrap();
        }
    }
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

#[test]
fn apple_preflight_requires_static_vulkan_even_without_sdl() {
    let dir = scratch("apple-vulkan-preflight");
    let probe = |guest: &str| {
        relift_cache::write_if_changed(
            &dir.join("relift.toml"),
            format!("[game]\nguest='{guest}'\n").as_bytes(),
        )
        .unwrap();
        let out = import_in(
            &dir,
            &[
                "--cache-dir",
                "cache",
                "settings",
                "--resources",
                "macos-arm64",
            ],
        );
        assert!(out.status.success(), "{}", stderr(&out));
        let doc = serde_json::from_slice::<serde_json::Value>(&out.stdout).unwrap();
        doc["tools"].clone()
    };
    let libs = "Apple libraries (macos-arm64)";
    let vk = "MoltenVK (macos-arm64)";
    assert!(probe("gb")[libs].is_null());
    assert_eq!(probe("switch")[vk], false);
    assert_eq!(probe("n64")[libs], false);
    assert_eq!(probe("n64")[vk], false);
    let archive = |cpu: u32| {
        let mut bytes =
            b"!<arch>\nobject.o/       0           0     0     644     32        `\n".to_vec();
        bytes.extend(
            [0xfeed_facf, cpu, 0, 1, 0, 0, 0, 0]
                .into_iter()
                .flat_map(u32::to_le_bytes),
        );
        bytes
    };
    for (sdk, file) in [
        ("sdl3", "libSDL3.a"),
        ("opus", "libopus.a"),
        ("moltenvk", "libMoltenVK.a"),
    ] {
        let path = dir.join("cache/sdk").join(sdk).join("arm64-macos/lib");
        std::fs::create_dir_all(&path).unwrap();
        relift_cache::write_if_changed(&path.join(file), &archive(0x0100_0007)).unwrap();
        let wrong = probe("n64");
        assert_eq!(wrong[vk], false);
        assert_eq!(wrong[libs], sdk == "moltenvk");
        relift_cache::write_if_changed(&path.join(file), &archive(0x0100_000c)).unwrap();
        assert_eq!(probe("n64")[vk], sdk == "moltenvk");
    }
    assert_eq!(probe("n64")[libs], true);
}

#[test]
fn resource_preflight_reports_the_shared_cli_cache_namespace() {
    use std::path::{Path, PathBuf};
    let root = scratch("cli-cache-namespace");
    let first = root.join("one/game");
    let sibling = root.join("two/game");
    std::fs::create_dir_all(&first).unwrap();
    std::fs::create_dir_all(&sibling).unwrap();
    let cache = root.join("shared");
    assert!(!cache.exists());
    let settings = |project: &Path| {
        let out = import_in(
            project,
            &[
                "--cache-dir",
                "../../shared",
                "settings",
                "--resources",
                "host",
            ],
        );
        assert!(out.status.success(), "{}", stderr(&out));
        serde_json::from_slice::<serde_json::Value>(&out.stdout).unwrap()
    };
    let expected = cache.join("projects/game");
    let expected_log = relift::paths::canonical(&root)
        .unwrap()
        .join("shared/projects/game/build/host/.ninja_log");
    for project in [&first, &sibling] {
        let doc = settings(project);
        let reported = doc["cache_namespace"].as_str().map(PathBuf::from);
        assert_eq!(reported.as_deref(), Some(expected.as_path()));
        assert_eq!(Path::new(doc["logs"][0].as_str().unwrap()), expected_log);
    }
    assert!(!cache.exists(), "preflight must not create the cache");
    relift_cache::write_if_changed(&cache, b"not a directory").unwrap();
    assert!(settings(&first)["cache_namespace"].is_null());
}

#[cfg(unix)]
#[test]
fn resource_preflight_reports_non_utf8_project_paths_without_panicking() {
    use std::{ffi::OsStr, os::unix::ffi::OsStrExt};

    let root = scratch("cli-resource-byte-path");
    let project = root.join(OsStr::from_bytes(b"project-\xff"));
    std::fs::create_dir(&project).unwrap();
    let out = import_in(
        &project,
        &["--cache-dir", "cache", "settings", "--resources", "host"],
    );
    assert_eq!(out.status.code(), Some(1), "{}", stderr(&out));
    assert!(out.stdout.is_empty(), "{out:?}");
    assert!(stderr(&out).contains("UTF-8"), "{out:?}");
    assert!(!stderr(&out).contains("panicked"), "{out:?}");
    assert!(!project.join("cache").exists());
}

#[test]
fn library_resource_preflight_needs_no_originals_or_switch_tools() {
    let dir = scratch("cli-library-resource-preflight");
    std::fs::create_dir_all(dir.join("source/exefs")).unwrap();
    relift_cache::write_if_changed(&dir.join("source/exefs/main"), b"NSO0").unwrap();
    for manifest in [
        "[library]\nguest='linux'\nnamespace='app'\nroot='missing.so'\nabi='missing.toml'\n",
        "[[library]]\nguest='linux'\nnamespace='app'\nroot='missing.so'\nabi='missing.toml'\n",
    ] {
        relift_cache::write_if_changed(&dir.join("relift.toml"), manifest.as_bytes()).unwrap();
        let out = import_in(
            &dir,
            &[
                "--cache-dir",
                "cache",
                "settings",
                "--resources",
                "host",
                "--package.appimage",
                "always",
                "--source",
                "source",
            ],
        );
        assert!(out.status.success(), "{}", stderr(&out));
        let doc: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
        assert!(doc["work"].is_null(), "{doc}");
        assert_eq!(doc["appimage_supported"], false, "{doc}");
        assert!(doc["tools"].get("AppImage runtime").is_none(), "{doc}");
        assert!(doc["tools"].get("AppImage tool").is_none(), "{doc}");
        assert!(doc["tools"].get("NASM").is_none(), "{doc}");
        assert!(!dir.join("build").exists());
        assert!(!dir.join("cache").exists());
    }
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
#[cfg(target_os = "linux")]
fn settings_uses_this_projects_validated_apple_sdks() {
    let project = std::path::Path::new(env!("CARGO_TARGET_TMPDIR")).join("apple-schema");
    let sdk = project.join("sdk");
    let cache = project.join("local-cache/apple");
    std::fs::create_dir_all(&cache).unwrap();
    relift_cache::write_if_changed(&project.join("relift.toml"), b"cache-dir = 'local-cache'\n")
        .unwrap();
    for (file, data) in [
        (
            "SDKSettings.json",
            r#"{"Version":"15.0","SupportedTargets":{"macosx":{"Archs":["x86_64"]}}}"#,
        ),
        ("usr/include/stdio.h", "stub"),
        ("usr/include/pthread.h", "stub"),
        ("usr/lib/libSystem.tbd", "stub"),
        ("usr/lib/libc++.tbd", "stub"),
        ("usr/lib/libiconv.tbd", "stub"),
        ("usr/lib/libm.tbd", "stub"),
    ] {
        let path = sdk.join(file);
        std::fs::create_dir_all(path.parent().unwrap()).unwrap();
        relift_cache::write_if_changed(&path, data.as_bytes()).unwrap();
    }
    relift_cache::write_if_changed(
        &cache.join("macosx.json"),
        &serde_json::to_vec(&sdk).unwrap(),
    )
    .unwrap();
    relift_cache::write_if_changed(&cache.join("iphoneos.json"), b"invalid JSON").unwrap();
    let settings = |args: &[&str]| {
        let out = relift_proc::command(env!("CARGO_BIN_EXE_relift"))
            .arg("settings")
            .args(args)
            .current_dir(&project)
            .output()
            .unwrap();
        assert!(out.status.success(), "{}", stderr(&out));
        serde_json::from_slice::<serde_json::Value>(&out.stdout).unwrap()
    };
    assert_eq!(
        settings(&["--json"])["x-relift-apple-sdks"],
        serde_json::json!(["macos-x64"])
    );
    let resources = settings(&["--resources", "macos-x64,macos-arm64"]);
    assert_eq!(resources["tools"]["Apple SDK (macos-x64)"], true);
    assert_eq!(resources["tools"]["Apple SDK (macos-arm64)"], false);
    std::fs::remove_file(sdk.join("usr/lib/libiconv.tbd")).unwrap();
    assert_eq!(
        settings(&["--json"])["x-relift-apple-sdks"],
        serde_json::json!([])
    );
    std::fs::remove_dir_all(project).unwrap();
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
            guest.dev_build && guest.package != relift::guests::Package::Never,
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

#[cfg(target_os = "linux")]
#[test]
fn push_replaces_a_same_size_local_edit_with_unchanged_mtime() {
    use std::fs;
    use std::os::unix::fs::PermissionsExt as _;

    let root = scratch("push-local-edit");
    relift_cache::write_if_changed(
        &root.join("game/relift.toml"),
        b"[game]\nguest = \"switch\"\n",
    )
    .unwrap();
    let host = root.join("cache/projects/game/import/romfs.img");
    fs::create_dir_all(host.parent().unwrap()).unwrap();
    relift_cache::write_if_changed(&host, b"old").unwrap();
    let device = root.join("phone.img");
    relift_cache::write_if_changed(&device, b"old").unwrap();
    let adb = root.join("platform-tools/adb");
    fs::create_dir_all(adb.parent().unwrap()).unwrap();
    relift_cache::write_if_changed(&adb, include_bytes!("support/push-local-adb.sh")).unwrap();
    fs::set_permissions(adb, fs::Permissions::from_mode(0o700)).unwrap();
    let push = || {
        let out = relift_proc::command(env!("CARGO_BIN_EXE_relift"))
            .arg("--cache-dir")
            .arg(root.join("cache"))
            .args(["push", "--target", "android-arm64"])
            .current_dir(root.join("game"))
            .env("RELIFT_TOOLCHAIN_ANDROID_SDK", &root)
            .env("RELIFT_PACKAGE_ANDROID_ID", "dev.test.game")
            .env("ANDROID_HOME", &root)
            .env("MOCK_ADB_FILE", &device)
            .output()
            .unwrap();
        assert!(out.status.success(), "{}", stderr(&out));
    };
    push();
    let mtime = fs::metadata(&host).unwrap().modified().unwrap();
    relift_cache::write_if_changed(&host, b"new").unwrap();
    fs::File::open(&host).unwrap().set_modified(mtime).unwrap();
    assert_eq!(fs::metadata(&host).unwrap().modified().unwrap(), mtime);
    push();
    assert_eq!(
        fs::read(&device).unwrap(),
        b"new",
        "push reused a stale digest"
    );
}

#[cfg(target_os = "linux")]
fn push_repairs_a_same_size_device_edit(target: &str, program: &str, script: &[u8]) {
    use std::fs;
    use std::os::unix::fs::PermissionsExt as _;

    let root = scratch(target);
    relift_cache::write_if_changed(
        &root.join("game/relift.toml"),
        b"[game]\nguest = \"switch\"\n",
    )
    .unwrap();
    let local = root.join("cache/projects/game/import/romfs.img");
    fs::create_dir_all(local.parent().unwrap()).unwrap();
    relift_cache::write_if_changed(&local, b"new").unwrap();
    let remote = root.join("phone.img");
    relift_cache::write_if_changed(&remote, b"old").unwrap();
    let tool = root.join(program);
    fs::create_dir_all(tool.parent().unwrap()).unwrap();
    relift_cache::write_if_changed(&tool, script).unwrap();
    fs::set_permissions(&tool, fs::Permissions::from_mode(0o700)).unwrap();
    let log = root.join("copies");
    let push = || {
        let path = std::env::join_paths(
            [root.clone()]
                .into_iter()
                .chain(std::env::split_paths(&std::env::var_os("PATH").unwrap())),
        )
        .unwrap();
        let out = relift_proc::command(env!("CARGO_BIN_EXE_relift"))
            .arg("--cache-dir")
            .arg(root.join("cache"))
            .args(["push", "--target", target, "--device", "fixture"])
            .current_dir(root.join("game"))
            .env("RELIFT_TOOLCHAIN_ANDROID_SDK", &root)
            .env("RELIFT_PACKAGE_ANDROID_ID", "dev.test.game")
            .env("ANDROID_HOME", &root)
            .env("MOCK_ADB_FILE", &remote)
            .env("MOCK_COPIES", &log)
            .env("PATH", path)
            .output()
            .unwrap();
        assert!(out.status.success(), "{}", stderr(&out));
    };
    push();
    assert_eq!(fs::read(&remote).unwrap(), b"new", "initial copy");
    relift_cache::write_if_changed(&remote, b"bad").unwrap();
    push();
    assert_eq!(
        fs::read(&remote).unwrap(),
        b"new",
        "same-size remote change"
    );
    push();
    assert_eq!(
        fs::read(&log).unwrap(),
        b"copy\ncopy\n",
        "matches need no copy"
    );
}

#[cfg(target_os = "linux")]
#[test]
fn android_push_repairs_a_same_size_device_edit() {
    push_repairs_a_same_size_device_edit(
        "android-arm64",
        "platform-tools/adb",
        include_bytes!("support/push-local-adb.sh"),
    );
}

#[cfg(target_os = "linux")]
#[test]
fn ios_push_repairs_a_same_size_device_edit() {
    push_repairs_a_same_size_device_edit(
        "ios-arm64",
        "xcrun",
        include_bytes!("support/push-local-xcrun.sh"),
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
fn rejected_import_leaves_no_project_for_an_unrelated_build() {
    let root = scratch(&format!("cli-rejected-import-{}", std::process::id()));
    let project = root.join("game");
    let other = root.join("other");
    std::fs::create_dir_all(&other).unwrap();
    let file = root.join("bad.iso");
    relift_cache::write_if_changed(&file, &[0; 32]).unwrap();
    let tree = root.join("bad-tree");
    std::fs::create_dir(&tree).unwrap();
    for (input, cache_name, error) in [
        (file, "file-cache", "unknown magic"),
        (tree, "tree-cache", "exefs"),
    ] {
        let cache = root.join(cache_name);
        let cache_dir = cache.to_str().unwrap();
        let out = import_in(
            &project,
            &["--cache-dir", cache_dir, "import", input.to_str().unwrap()],
        );
        assert!(!out.status.success());
        assert!(stderr(&out).contains(error), "{}", stderr(&out));

        let out = import_in(&other, &["--cache-dir", cache_dir, "build"]);
        assert!(!out.status.success());
        let err = stderr(&out);
        assert!(
            err.starts_with("relift build: relift.toml: not found"),
            "{err}"
        );
        assert!(!cache.join("projects/game").exists());
    }
}

#[test]
fn import_honors_the_explicit_guest_before_writing() {
    let root = scratch("cli-import-chosen-guest");
    let project = root.join("game");
    let input = root.join("example.wasm");
    let cache = root.join("cache");
    relift_cache::write_if_changed(&input, b"\0asm\x01\0\0\0").unwrap();
    let run = |guest| {
        import_in(
            &project,
            &[
                "--cache-dir",
                cache.to_str().unwrap(),
                "import",
                input.to_str().unwrap(),
                "--guest",
                guest,
            ],
        )
    };
    let mismatch = run("gb");
    assert!(
        !mismatch.status.success(),
        "wrong guest unexpectedly imported"
    );
    assert!(
        stderr(&mismatch).contains("does not match guest `gb`"),
        "{}",
        stderr(&mismatch)
    );
    assert!(!project.join("relift.toml").exists());
    assert!(!cache.exists());
    let matching = run("wasm");
    assert!(matching.status.success(), "{}", stderr(&matching));
    assert!(
        std::fs::read_to_string(project.join("relift.toml"))
            .unwrap()
            .contains("guest = \"wasm\"")
    );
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
