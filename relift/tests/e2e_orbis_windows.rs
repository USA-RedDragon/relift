mod tiny;

use relift_orbis_formats::synth::{self, ImportSpec, Spec};
use std::path::Path;

fn compile(root: &Path, base: u64, returning: bool) -> (Vec<u8>, Vec<u8>) {
    let src = Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/e2e_orbis_windows");
    let run = |tool: &str, args: &[&str]| {
        let out = relift_proc::command(tool)
            .current_dir(root)
            .args(args)
            .output()
            .unwrap();
        assert!(out.status.success(), "{tool}: {out:?}");
    };
    run(
        "clang",
        &[
            "-target",
            "x86_64-unknown-linux-gnu",
            "-O2",
            "-ffreestanding",
            "-fno-stack-protector",
            "-ffunction-sections",
            "-fno-pie",
            "-c",
            src.join(if returning { "returning.c" } else { "loop.c" })
                .to_str()
                .unwrap(),
            "-o",
            "loop.o",
        ],
    );
    run(
        "ld.lld",
        &[
            &format!("--defsym=linked_base={base}"),
            "-T",
            src.join("layout.ld").to_str().unwrap(),
            "loop.o",
            "-o",
            "loop",
        ],
    );
    run("objcopy", &["-O", "binary", "-j", ".text", "loop", "text"]);
    run(
        "objcopy",
        &[
            "-O", "binary", "-j", ".rodata", "-j", ".data", "loop", "data",
        ],
    );
    let text = std::fs::read(root.join("text")).unwrap();
    let mut data = std::fs::read(root.join("data")).unwrap();
    assert!((64..=512).contains(&data.len()));
    data.resize(512, 0);
    (text, data)
}

#[test]
fn compiled_switch_import() {
    check_program(false);
}

#[test]
fn compiled_returning_import() {
    check_program(true);
}

fn check_program(returning: bool) {
    for tool in ["zig", "clang", "ld.lld", "objcopy"] {
        if relift_build::find_tool(tool).is_none() {
            relift_build::skip_test(&format!("compiled Windows switch requires {tool}"));
            return;
        }
    }
    let root = tiny::scratch(if returning {
        "orbis-win-return"
    } else {
        "orbis-win-compiled"
    });
    std::fs::create_dir_all(&root).unwrap();
    let base = if !cfg!(windows) && std::env::var_os("RELIFT_TEST_WINDOWS_RUN").is_some() {
        0x0800_0000
    } else {
        0x0080_0000
    };
    let (code, data) = compile(&root, base, returning);
    let cache = root.join("cache");
    let names = if returning {
        [("ps5return", true), ("ps4return", false)]
    } else {
        [("ps5loop", true), ("ps4loop", false)]
    };
    let expected = if returning { 43 } else { 41 };
    for (project, ps5_tags) in names {
        let dir = root.join(project);
        std::fs::create_dir_all(&dir).unwrap();
        let bytes = synth::build_split_at(
            &Spec {
                code: code.clone(),
                ps5_tags,
                imports: vec![ImportSpec {
                    library: "libkernel".into(),
                    library_id: 1,
                    module: "libkernel".into(),
                    module_id: 1,
                    funcs: if returning {
                        vec!["_exit".into(), "sceKernelGetTscFrequency".into()]
                    } else {
                        vec!["_exit".into()]
                    },
                }],
                ..Spec::default()
            },
            &data,
            base - synth::BASE,
        );
        let input = dir.join("eboot.bin");
        relift_cache::write_if_changed(&input, &bytes).unwrap();
        let cli = |args: &[&str]| {
            let mut cmd = vec!["--cache-dir", cache.to_str().unwrap(), "-j", "4"];
            cmd.extend(args);
            tiny::relift_env(&dir, &cmd, &[("RELIFT_TEST_SEED", "off")])
        };
        let imported = cli(&["import", input.to_str().unwrap()]);
        assert!(imported.status.success(), "{imported:?}");
        for mode in ["lifted", "native"] {
            let built = cli(&[
                "build",
                "--dev",
                "--target",
                "windows-x64",
                "--emit.exec",
                mode,
            ]);
            assert!(built.status.success(), "{project}/{mode}: {built:?}");
            let path = cache.join(format!(
                "projects/{project}/build/windows-x64/{project}.exe"
            ));
            assert!(path.is_file());
            let ninja = std::fs::read_to_string(path.with_file_name("build.ninja")).unwrap();
            for flag in ["-DRL_X64_CLOSED_DEV", "-DRL_X64_SCALAR_DEV"] {
                assert_eq!(ninja.contains(flag), mode == "native", "{project}/{mode}");
            }
            if cfg!(all(windows, target_arch = "x86_64"))
                || std::env::var_os("RELIFT_TEST_WINDOWS_RUN").is_some()
            {
                let mut runner = if cfg!(windows) {
                    relift_proc::command(&path)
                } else {
                    let mut c = relift_proc::command("wine");
                    c.arg(&path);
                    c
                };
                let out = runner
                    .current_dir(&dir)
                    .env("RELIFT_X64_NATIVE_TRACE", "1")
                    .env("RELIFT_VIDEO", "headless")
                    .output()
                    .unwrap();
                assert_eq!(out.status.code(), Some(expected), "{out:?}");
                assert!(out.stdout.is_empty());
                assert_eq!(
                    String::from_utf8_lossy(&out.stderr).contains("native-x64: registered stack"),
                    mode == "native",
                    "{out:?}"
                );
                assert_eq!(
                    String::from_utf8_lossy(&out.stderr).contains("native-x64: direct import"),
                    mode == "native",
                    "{out:?}"
                );
                assert_eq!(
                    String::from_utf8_lossy(&out.stderr).contains("native-x64: resumed import"),
                    returning && mode == "native",
                    "{out:?}"
                );
                eprintln!("{project}/{mode} exit={expected}");
            }
        }
        let release = cli(&["build", "--target", "windows-x64", "--emit.exec", "native"]);
        assert!(!release.status.success());
    }
    std::fs::remove_dir_all(root).unwrap();
}

#[test]
fn stack_thread_limits_and_refusals() {
    if relift_build::find_tool("zig").is_none() {
        relift_build::skip_test("Windows guest stack probe requires zig");
        return;
    }
    let root = tiny::scratch("orbis-win-stack");
    std::fs::create_dir_all(&root).unwrap();
    let exe = root.join("stack.exe");
    let src = Path::new(env!("CARGO_MANIFEST_DIR")).join("../runtime/cpus/x64");
    let out = relift_proc::command("zig")
        .current_dir(src)
        .args([
            "cc",
            "-target",
            "x86_64-windows-gnu",
            "-O2",
            "-DRL_X64_CLOSED_DEV",
            "-DRL_X64_SCALAR_DEV",
            "-Iinclude",
            "-Wall",
            "-Wextra",
            "-Werror",
            "tests/native/test_closed_windows.c",
            "-o",
        ])
        .arg(&exe)
        .output()
        .unwrap();
    assert!(out.status.success(), "{out:?}");
    if cfg!(all(windows, target_arch = "x86_64"))
        || std::env::var_os("RELIFT_TEST_WINDOWS_RUN").is_some()
    {
        let mut runner = if cfg!(windows) {
            relift_proc::command(&exe)
        } else {
            let mut wine = relift_proc::command("wine");
            wine.arg(&exe);
            wine
        };
        let out = runner.current_dir(&root).output().unwrap();
        assert!(out.status.success(), "{out:?}");
        assert!(
            String::from_utf8_lossy(&out.stdout).contains("guest-thread status=43 reason=none")
        );
    }
    std::fs::remove_dir_all(root).unwrap();
}
