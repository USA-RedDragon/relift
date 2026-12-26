use std::path::PathBuf;
use std::process::Output;

struct Project(PathBuf);
impl Project {
    fn new(name: &str) -> Self {
        let path = PathBuf::from(env!("CARGO_TARGET_TMPDIR"))
            .join(format!("library-settings-{name}-{}", std::process::id()));
        std::fs::create_dir_all(&path).unwrap();
        relift_cache::write_if_changed(
            &path.join("relift.toml"),
            b"[library]\nguest='linux'\nnamespace='counter'\nroot='counter.so'\nabi='api.toml'\n",
        )
        .unwrap();
        Self(path)
    }
    fn run(&self, args: &[&str]) -> Output {
        relift_proc::command(env!("CARGO_BIN_EXE_relift"))
            .args(args)
            .env_remove("RELIFT_JOBS")
            .current_dir(&self.0)
            .output()
            .unwrap()
    }
}
impl Drop for Project {
    fn drop(&mut self) {
        std::fs::remove_dir_all(&self.0).unwrap();
    }
}

#[test]
fn library_settings_sample_is_valid_toml_with_effective_defaults() {
    let project = Project::new("sample");
    let out = project.run(&["settings"]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let sample: toml::Table = toml::from_str(std::str::from_utf8(&out.stdout).unwrap()).unwrap();
    assert_eq!(sample["jobs"].as_integer(), Some(0));
    assert_eq!(sample["runtime-dir"].as_str(), Some(""));
    assert!(
        sample["toolchain"]
            .as_table()
            .unwrap()
            .contains_key("clang")
    );
    assert!(!sample.contains_key("package"));
    assert!(!project.0.join("build").exists());
}

#[test]
fn mixed_library_preflight_sizes_jobs_for_the_largest_backend_shard() {
    let project = Project::new("mixed");
    relift_cache::write_if_changed(&project.0.join("relift.toml"), b"[[library]]\nguest='linux'\nnamespace='counter'\nroot='counter.so'\nabi='api.toml'\n[[library]]\nguest='windows'\nnamespace='windows_helper'\nroot='helper.dll'\nabi='helper.toml'\n").unwrap();
    let out = project.run(&["settings", "--resources", "host"]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let doc: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
    assert_eq!(
        doc["job_bytes"].as_u64(),
        Some(relift_build::compile_memory(
            relift_emit::SHARD_BYTES as u64
        ))
    );
    assert_eq!(doc["outputs"].as_array().unwrap().len(), 2);
    assert_eq!(doc["logs"].as_array().unwrap().len(), 2);
    assert!(doc["work"].is_null());
    assert!(!project.0.join("build").exists());
}

#[test]
#[cfg(target_os = "linux")]
fn library_preflight_reports_non_utf8_project_output_paths_without_panicking() {
    use std::{ffi::OsStr, os::unix::ffi::OsStrExt};

    let fixture = Project::new("non-utf8-cwd");
    let cwd = fixture.0.join(OsStr::from_bytes(b"project-\xff"));
    std::fs::create_dir(&cwd).unwrap();
    let config = std::fs::read(fixture.0.join("relift.toml")).unwrap();
    relift_cache::write_if_changed(&cwd.join("relift.toml"), &config).unwrap();
    let project = Project(cwd);

    let out = project.run(&["settings", "--resources", "host"]);
    let error = std::str::from_utf8(&out.stderr).unwrap();
    assert!(
        error.contains("library resources: cannot serialize `outputs` as JSON"),
        "{error}"
    );
    assert!(error.contains("invalid UTF-8"), "{error}");
    assert_eq!(out.status.code(), Some(1), "{error}");
    assert!(out.stdout.is_empty());
    assert_eq!(std::fs::read_dir(&project.0).unwrap().count(), 1);
    assert_eq!(
        std::fs::read(project.0.join("relift.toml")).unwrap(),
        config
    );
}

#[test]
#[cfg(unix)]
fn library_preflight_resolves_bare_tool_names_without_executing_them() {
    use std::{
        ffi::OsStr,
        os::unix::{ffi::OsStrExt, fs::PermissionsExt},
    };
    let project = Project::new("path-tools");
    let tools = project.0.join(if cfg!(target_os = "linux") {
        OsStr::from_bytes(b"tools-\xff")
    } else {
        OsStr::new("tools")
    });
    std::fs::create_dir(&tools).unwrap();
    for tool in [
        "query-clang-probe",
        "query-ninja-probe",
        "clang",
        "ninja",
        "objcopy",
        "ar",
    ] {
        let path = tools.join(tool);
        relift_cache::write_if_changed(&path, b"#!/bin/sh\n: > tool-executed\nexit 77\n").unwrap();
        std::fs::set_permissions(&path, std::fs::Permissions::from_mode(0o755)).unwrap();
    }
    let blocked = project.0.join("blocked");
    std::fs::create_dir(&blocked).unwrap();
    for tool in [
        "query-clang-probe",
        "query-ninja-probe",
        "clang",
        "ninja",
        "objcopy",
        "ar",
    ] {
        let path = blocked.join(tool);
        relift_cache::write_if_changed(&path, b"not an executable\n").unwrap();
        std::fs::set_permissions(path, std::fs::Permissions::from_mode(0o644)).unwrap();
    }
    let search = std::env::join_paths([&blocked, &tools]).unwrap();
    let out = relift_proc::command(env!("CARGO_BIN_EXE_relift"))
        .args([
            "--toolchain.clang",
            "query-clang-probe",
            "--toolchain.ninja",
            "query-ninja-probe",
            "settings",
            "--resources",
            "host",
        ])
        .env("PATH", &search)
        .current_dir(&project.0)
        .output()
        .unwrap();
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let doc: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
    assert_eq!(doc["optional_tools"]["Clang"], true);
    assert_eq!(doc["tools"]["objcopy"], serde_json::Value::Null);
    assert_eq!(doc["tools"]["ar"], serde_json::Value::Null);
    assert_eq!(doc["optional_tools"]["Ninja"], true);
    assert!(!project.0.join("tool-executed").exists());
    let defaults = relift_proc::command(env!("CARGO_BIN_EXE_relift"))
        .args(["settings", "--resources", "host"])
        .env("PATH", &search)
        .env_remove("RELIFT_JOBS")
        .current_dir(&project.0)
        .output()
        .unwrap();
    assert!(defaults.status.success(), "{defaults:?}");
    let doc: serde_json::Value = serde_json::from_slice(&defaults.stdout).unwrap();
    assert_eq!(doc["optional_tools"]["Clang"], true);
    assert_eq!(doc["tools"]["objcopy"], serde_json::Value::Null);
    assert_eq!(doc["tools"]["ar"], serde_json::Value::Null);
    assert_eq!(doc["optional_tools"]["Ninja"], true);
    assert!(!project.0.join("tool-executed").exists());
    let forced = relift_proc::command(tools.join("query-clang-probe"))
        .env("PATH", &tools)
        .current_dir(&project.0)
        .status()
        .unwrap();
    assert_eq!(forced.code(), Some(77));
    assert!(project.0.join("tool-executed").exists(), "positive control");
}

#[test]
#[cfg(unix)]
fn library_preflight_rejects_non_executable_tool_files_without_running_them() {
    use std::os::unix::fs::PermissionsExt;
    let project = Project::new("non-executable-tools");
    let tools = project.0.join("tools");
    std::fs::create_dir(&tools).unwrap();
    for name in ["query-clang-probe", "query-ninja-probe", "objcopy", "ar"] {
        let path = tools.join(name);
        relift_cache::write_if_changed(&path, b"#!/bin/sh\n: > tool-executed\nexit 77\n").unwrap();
        std::fs::set_permissions(path, std::fs::Permissions::from_mode(0o644)).unwrap();
    }
    for configured in [false, true] {
        let clang = if configured {
            tools.join("query-clang-probe")
        } else {
            "query-clang-probe".into()
        };
        let ninja = if configured {
            tools.join("query-ninja-probe")
        } else {
            "query-ninja-probe".into()
        };
        let out = relift_proc::command(env!("CARGO_BIN_EXE_relift"))
            .args([
                "--toolchain.clang",
                clang.to_str().unwrap(),
                "--toolchain.ninja",
                ninja.to_str().unwrap(),
                "settings",
                "--resources",
                "host",
            ])
            .env("PATH", &tools)
            .env_remove("RELIFT_JOBS")
            .current_dir(&project.0)
            .output()
            .unwrap();
        assert!(out.status.success(), "{out:?}");
        let doc: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
        for tool in ["Clang", "Ninja"] {
            assert_eq!(
                doc["optional_tools"][tool], false,
                "{tool}, configured path: {configured}"
            );
        }
        assert_eq!(
            doc["optional_tools"]["Ninja"], false,
            "configured path: {configured}"
        );
        assert!(!project.0.join("tool-executed").exists());
        assert!(!project.0.join("build").exists());
    }
}

#[test]
#[cfg(unix)]
fn library_preflight_matches_current_user_execute_access() {
    use std::os::unix::fs::PermissionsExt;
    let project = Project::new("effective-access");
    let tools = project.0.join("tools");
    std::fs::create_dir(&tools).unwrap();
    for name in ["clang", "ninja", "objcopy", "ar"] {
        let path = tools.join(name);
        relift_cache::write_if_changed(&path, b"#!/bin/sh\n: > tool-executed\n").unwrap();
        std::fs::set_permissions(&path, std::fs::Permissions::from_mode(0o650)).unwrap();
    }
    let control = relift_proc::command("/bin/sh")
        .args(["-c", "test -x \"$1\"", "execute-access-control"])
        .arg(tools.join("clang"))
        .status()
        .unwrap();
    assert!(matches!(control.code(), Some(0 | 1)));
    let expected = control.success();
    let out = relift_proc::command(env!("CARGO_BIN_EXE_relift"))
        .args(["settings", "--resources", "host"])
        .env("PATH", &tools)
        .env_remove("RELIFT_JOBS")
        .current_dir(&project.0)
        .output()
        .unwrap();
    assert!(out.status.success(), "{out:?}");
    let doc: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
    for tool in ["Clang", "Ninja"] {
        assert_eq!(doc["optional_tools"][tool], expected, "{tool}");
    }
    assert_eq!(doc["optional_tools"]["Ninja"], expected);
    assert!(!project.0.join("tool-executed").exists());
    assert!(!project.0.join("build").exists());
}

#[test]
#[cfg(target_os = "linux")]
fn library_relative_tool_paths_work_from_the_nested_build_directory() {
    use std::os::unix::fs::PermissionsExt;
    let project = Project::new("relative-tools");
    let clang = relift_build::find_tool("clang").expect("clang for the library build fixture");
    let ninja = relift_build::find_tool("ninja").expect("ninja for the library build fixture");
    relift_cache::write_if_changed(
        &project.0.join("counter.c"),
        b"unsigned long add(unsigned long a, unsigned long b) { return a + b; }\n",
    )
    .unwrap();
    relift_cache::write_if_changed(
        &project.0.join("api.toml"),
        b"namespace='counter'\n[exports]\nadd='u64(u64,u64)'\n",
    )
    .unwrap();
    let compiled = relift_proc::command(&clang)
        .args([
            "-shared",
            "-nostdlib",
            "-fPIC",
            "-O2",
            "-o",
            "counter.so",
            "counter.c",
        ])
        .current_dir(&project.0)
        .output()
        .unwrap();
    assert!(compiled.status.success(), "{compiled:?}");
    std::fs::create_dir(project.0.join("tools")).unwrap();
    let quote = |path: &std::path::Path| path.to_str().unwrap().replace('\'', "'\\''");
    let objcopy =
        relift_build::find_tool("objcopy").expect("objcopy for the library build fixture");
    let ar = relift_build::find_tool("ar").expect("ar for the library build fixture");
    let ld = relift_build::find_tool("ld").expect("ld for the library build fixture");
    for (name, real) in [
        ("clang", clang),
        ("ninja", ninja),
        ("objcopy", objcopy),
        ("ar", ar),
    ] {
        let wrapper = project.0.join("tools").join(name);
        let marker = project.0.join(format!("{name}-executed"));
        let flags = if name == "clang" {
            format!(" -B'{}'", quote(ld.parent().unwrap()))
        } else {
            String::new()
        };
        let script = format!(
            "#!/bin/sh\n: > '{}'\nexec '{}'{flags} \"$@\"\n",
            quote(&marker),
            quote(&real)
        );
        relift_cache::write_if_changed(&wrapper, script.as_bytes()).unwrap();
        std::fs::set_permissions(wrapper, std::fs::Permissions::from_mode(0o755)).unwrap();
    }
    std::fs::create_dir(project.0.join("blocked")).unwrap();
    for name in ["clang", "ninja", "objcopy", "ar"] {
        let path = project.0.join("blocked").join(name);
        relift_cache::write_if_changed(&path, b"#!/bin/sh\nexit 99\n").unwrap();
        std::fs::set_permissions(path, std::fs::Permissions::from_mode(0o644)).unwrap();
    }
    let options = [
        "--jobs",
        "1",
        "--toolchain.clang",
        "tools/clang",
        "--toolchain.ninja",
        "tools/ninja",
    ];
    let run = |args: &[&str]| {
        relift_proc::command(env!("CARGO_BIN_EXE_relift"))
            .args(args)
            .env("PATH", "blocked:tools")
            .env_remove("RELIFT_JOBS")
            .current_dir(&project.0)
            .output()
            .unwrap()
    };
    let query = run(&[options.as_slice(), &["settings", "--resources", "host"]].concat());
    assert!(query.status.success(), "{query:?}");
    let doc: serde_json::Value = serde_json::from_slice(&query.stdout).unwrap();
    assert_eq!(doc["optional_tools"]["Clang"], true);
    assert_eq!(doc["tools"]["objcopy"], serde_json::Value::Null);
    assert_eq!(doc["tools"]["ar"], serde_json::Value::Null);
    assert_eq!(doc["optional_tools"]["Ninja"], true);
    assert!(!project.0.join("clang-executed").exists());
    assert!(!project.0.join("ninja-executed").exists());
    assert!(!project.0.join("objcopy-executed").exists());
    assert!(!project.0.join("ar-executed").exists());
    assert!(!project.0.join("build").exists());
    let built = run(&[options.as_slice(), &["build", "--target", "host"]].concat());
    assert!(
        built.status.success(),
        "stdout: {}\nstderr: {}",
        String::from_utf8_lossy(&built.stdout),
        String::from_utf8_lossy(&built.stderr)
    );
    for name in [
        "clang-executed",
        "ninja-executed",
        "build/library/counter/libcounter.so",
        "build/library/counter/libcounter.a",
    ] {
        assert!(project.0.join(name).is_file(), "{name}");
    }
    for name in ["clang", "ninja"] {
        std::fs::remove_file(project.0.join(format!("{name}-executed"))).unwrap();
    }
    std::fs::remove_file(project.0.join("tools/ninja")).unwrap();
    let direct = run(&[options.as_slice(), &["build", "--target", "host"]].concat());
    assert!(direct.status.success(), "{direct:?}");
    assert!(project.0.join("clang-executed").is_file());
    assert!(!project.0.join("ninja-executed").exists());
    std::fs::remove_file(project.0.join("tools/ar")).unwrap();
    assert!(!project.0.join("objcopy-executed").exists());
    let shared = run(&[
        options.as_slice(),
        &["build", "--target", "host", "--crate-type", "shared"],
    ]
    .concat());
    assert!(shared.status.success(), "{shared:?}");
    assert!(
        project
            .0
            .join("build/library/counter/libcounter.so")
            .is_file()
    );
    assert!(
        !project
            .0
            .join("build/library/counter/libcounter.a")
            .exists()
    );
    assert!(!project.0.join("ar-executed").exists());
}

#[test]
#[cfg(target_os = "linux")]
fn library_build_uses_the_native_compiler_path() {
    use std::ffi::OsStr;
    use std::os::unix::{ffi::OsStrExt, fs::PermissionsExt};
    use std::path::Path;

    let clang = relift_build::find_tool("clang").expect("clang for library build fixture");
    let ninja = relift_build::find_tool("ninja").expect("ninja for library build fixture");
    let quote = |path: &Path| path.to_str().unwrap().replace('\'', "'\\''");

    for use_ninja in [false, true] {
        let backend = if use_ninja { "ninja" } else { "direct" };
        let project = Project::new(backend);
        relift_cache::write_if_changed(
            &project.0.join("counter.c"),
            b"unsigned long add(unsigned long a, unsigned long b) { return a + b; }\n",
        )
        .unwrap();
        relift_cache::write_if_changed(
            &project.0.join("api.toml"),
            b"namespace='counter'\n[exports]\nadd='u64(u64,u64)'\n",
        )
        .unwrap();
        let compiled = relift_proc::command(&clang)
            .args([
                "-shared",
                "-nostdlib",
                "-fPIC",
                "-O2",
                "-o",
                "counter.so",
                "counter.c",
            ])
            .current_dir(&project.0)
            .output()
            .unwrap();
        assert!(compiled.status.success(), "{compiled:?}");

        let make_tools = |dirname: &OsStr, log: &str| {
            let tools = project.0.join(dirname);
            std::fs::create_dir(&tools).unwrap();
            let script = format!(
                "#!/bin/sh\ncase \" $* \" in\n  *' -c '*) step=compile;;\n  *' -shared '*) step=shared;;\n  *) step=partial;;\nesac\nprintf '%s\\n' \"$step\" >> '{}'\nexec '{}' \"$@\"\n",
                quote(&project.0.join(log)),
                quote(&clang),
            );
            let wrapper = tools.join("clang");
            relift_cache::write_if_changed(&wrapper, script.as_bytes()).unwrap();
            std::fs::set_permissions(&wrapper, std::fs::Permissions::from_mode(0o700)).unwrap();
            for name in ["ld", "objcopy", "ar"] {
                let tool =
                    relift_build::find_tool(name).unwrap_or_else(|| panic!("missing {name}"));
                std::os::unix::fs::symlink(tool, tools.join(name)).unwrap();
            }
            tools
        };
        let native = make_tools(OsStr::from_bytes(b"tools-\xff"), "native-marker");
        let changed = make_tools(OsStr::from_bytes(b"tools-\xfe"), "changed-marker");
        make_tools(OsStr::new("tools-\u{fffd}"), "lossy-marker");
        let absent_ninja = project.0.join("missing-ninja");
        let run = |tools: &Path, args: &[&str]| {
            relift_proc::command(env!("CARGO_BIN_EXE_relift"))
                .args(["--jobs", "1", "--toolchain.ninja"])
                .arg(if use_ninja { &ninja } else { &absent_ninja })
                .args(args)
                .env("PATH", tools)
                .env_remove("RELIFT_TOOLCHAIN_CLANG")
                .current_dir(&project.0)
                .output()
                .unwrap()
        };
        let query = run(&native, &["settings", "--resources", "host"]);
        assert!(query.status.success(), "{query:?}");
        let resources: serde_json::Value = serde_json::from_slice(&query.stdout).unwrap();
        assert_eq!(resources["optional_tools"]["Clang"], true);
        assert_eq!(resources["optional_tools"]["Ninja"], use_ninja);
        for path in ["native-marker", "lossy-marker", "changed-marker", "build"] {
            assert!(!project.0.join(path).exists(), "query created {path}");
        }
        let build = |tools: &Path| {
            let out = run(tools, &["build", "--target", "host"]);
            assert!(out.status.success(), "{backend}: {out:?}");
            assert!(
                !project.0.join("lossy-marker").exists(),
                "{backend} used the U+FFFD sibling"
            );
            for product in ["libcounter.a", "libcounter.so"] {
                assert!(
                    project
                        .0
                        .join("build/library/counter")
                        .join(product)
                        .is_file()
                );
            }
        };
        let assert_all_steps = |log: &str| {
            let calls = std::fs::read_to_string(project.0.join(log)).unwrap();
            for step in ["compile", "partial", "shared"] {
                assert!(
                    calls.lines().any(|call| call == step),
                    "{backend}: no {step} in {calls:?}"
                );
            }
        };
        build(&native);
        assert_all_steps("native-marker");
        if !use_ninja {
            std::fs::remove_file(project.0.join("native-marker")).unwrap();
            build(&native);
            assert_eq!(
                std::fs::read_to_string(project.0.join("native-marker")).unwrap(),
                "shared\n"
            );
            build(&changed);
            assert_all_steps("changed-marker");
        }
    }
}

#[test]
fn library_build_mode_errors_name_the_unsupported_operation() {
    let project = Project::new("build-modes");
    for (args, reason) in [
        (
            vec!["build", "--target", "android-arm64"],
            "unsupported library target",
        ),
        (vec!["build", "--dev"], "incremental executable runner"),
        (
            vec!["build", "--target", "host", "--apple-sdk", "local-sdk"],
            "library --apple-sdk: library builds do not use an Apple SDK",
        ),
    ] {
        let out = project.run(&args);
        assert!(!out.status.success());
        assert!(
            String::from_utf8_lossy(&out.stderr).contains(reason),
            "{out:?}"
        );
    }
    if cfg!(target_os = "linux") {
        let out = project.run(&["build", "--target", "host"]);
        let error = String::from_utf8_lossy(&out.stderr);
        assert!(!out.status.success());
        assert!(
            error.contains("No such file"),
            "host should reach input validation: {error}"
        );
    }
}

#[test]
fn library_query_rejections_explain_the_actual_backend_limit() {
    let project = Project::new("unsupported");
    for (args, reason) in [
        (vec!["settings", "--guest", "gb"], "interface TOML"),
        (
            vec!["settings", "--resources", "android-arm64"],
            "unsupported library target",
        ),
        (
            vec!["settings", "--resources", "host,android-arm64"],
            "unsupported library target",
        ),
    ] {
        let out = project.run(&args);
        assert!(!out.status.success());
        let error = String::from_utf8_lossy(&out.stderr);
        assert!(error.contains(reason), "{args:?}: {error}");
        assert!(!error.contains("support info and native Linux build"));
    }
    assert!(!project.0.join("build").exists());
}

#[test]
fn library_host_resources_use_library_tools_and_real_output_paths() {
    let project = Project::new("resources");
    let source = project.0.join("counter.so");
    relift_cache::write_if_changed(
        &source,
        &std::fs::read(env!("CARGO_BIN_EXE_relift")).unwrap(),
    )
    .unwrap();
    let out = project.run(&[
        "settings",
        "--resources",
        "host",
        "--source",
        source.to_str().unwrap(),
    ]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let doc: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
    assert_eq!(doc["product"], "library");
    assert_eq!(doc["build_supported"], cfg!(target_os = "linux"));
    assert!(doc["cpus"].as_u64().unwrap() > 0);
    assert!(doc["job_bytes"].as_u64().unwrap() > 0);
    assert!(doc["work"].is_null(), "no cartridge-derived cold estimate");
    assert_eq!(
        doc["source_bytes"].as_u64(),
        Some(source.metadata().unwrap().len())
    );
    let tools = doc["tools"].as_object().unwrap();
    for tool in ["C compiler", "relift runtime"] {
        assert!(tools[tool].is_boolean(), "{tool}: {doc}");
    }
    assert!(!tools.contains_key("AppImage tool"));
    assert!(
        !tools.contains_key("Ninja"),
        "Ninja has a direct-build fallback"
    );
    assert!(doc["optional_tools"]["Ninja"].is_boolean());
    let output = project
        .0
        .canonicalize()
        .unwrap()
        .join("build/library/counter");
    assert_eq!(doc["outputs"][0], output.to_str().unwrap());
    assert_eq!(
        doc["logs"][0],
        output.join("obj/.ninja_log").to_str().unwrap()
    );
    assert!(
        !project.0.join("build").exists(),
        "preflight must not stage outputs"
    );
}

#[test]
fn library_settings_schema_describes_only_effective_library_controls() {
    let project = Project::new("schema");
    let before = std::fs::read(project.0.join("relift.toml")).unwrap();
    let out = project.run(&["settings", "--json"]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let doc: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
    let fields = doc["properties"].as_object().unwrap();
    for field in ["jobs", "runtime-dir", "cache-dir", "toolchain"] {
        assert!(fields.contains_key(field), "{field}: {doc}");
    }
    for unused in ["package", "shader-math", "cpu", "emit"] {
        assert!(!fields.contains_key(unused), "unused {unused}: {doc}");
    }
    let tools = fields["toolchain"]["properties"].as_object().unwrap();
    assert!(tools.contains_key("clang") && tools.contains_key("ninja"));
    assert!(!tools.contains_key("appimagetool"));
    assert!(!tools.contains_key("android-sdk"));
    assert_eq!(doc["x-relift-product"], "library");
    assert!(doc["x-relift-build-types"].is_null());
    assert_eq!(
        std::fs::read(project.0.join("relift.toml")).unwrap(),
        before
    );
    assert!(!project.0.join("build").exists());
}
