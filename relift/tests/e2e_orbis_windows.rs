mod tiny;

use relift_orbis_formats::synth::{self, ImportSpec, Spec};
use std::path::Path;

fn compile(root: &Path, base: u64) -> (Vec<u8>, Vec<u8>) {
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
            src.join("loop.c").to_str().unwrap(),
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
    for tool in ["zig", "clang", "ld.lld", "objcopy"] {
        if relift_build::find_tool(tool).is_none() {
            relift_build::skip_test(&format!("compiled Windows switch requires {tool}"));
            return;
        }
    }
    let root = tiny::scratch("orbis-win-compiled");
    std::fs::create_dir_all(&root).unwrap();
    let base = if !cfg!(windows) && std::env::var_os("RELIFT_TEST_WINDOWS_RUN").is_some() {
        0x0800_0000
    } else {
        0x0080_0000
    };
    let (code, data) = compile(&root, base);
    let cache = root.join("cache");
    for (project, ps5_tags) in [("ps4loop", false), ("ps5loop", true)] {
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
                    funcs: vec!["_exit".into()],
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
        for mode in ["native", "lifted"] {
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
                assert_eq!(out.status.code(), Some(41), "{out:?}");
                assert!(out.stdout.is_empty());
                assert_eq!(
                    String::from_utf8_lossy(&out.stderr).contains("native-x64: direct import"),
                    mode == "native",
                    "{out:?}"
                );
                eprintln!("{project}/{mode} exit=41");
            }
        }
        let release = cli(&["build", "--target", "windows-x64", "--emit.exec", "native"]);
        assert!(!release.status.success());
    }
    std::fs::remove_dir_all(root).unwrap();
}
