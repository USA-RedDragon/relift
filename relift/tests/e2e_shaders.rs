//! End to end: a Switch 2 build does not carry the build machine's folders.
//! The program built from `tiny/pac.c` (its NPDM grants SVC 0x80, so it
//! lifts as a Switch 2 program and the build makes its shader folder) names
//! no path of the build directory, and a copy moved away from the build, with
//! the build deleted, still runs. Where the runtime then finds the table
//! (beside the executable) is checked by the runtime's own tests.

mod tiny;

use std::path::Path;

const SWITCH2: &[u32] = &[0x01, 0x27, 0x80];

fn contains(haystack: &[u8], needle: &[u8]) -> bool {
    !needle.is_empty() && haystack.windows(needle.len()).any(|w| w == needle)
}

fn copy_tree(from: &Path, to: &Path) {
    std::fs::create_dir_all(to).expect("folder is made");
    for e in std::fs::read_dir(from).expect("folder reads") {
        let e = e.expect("entry reads");
        let dest = to.join(e.file_name());
        if e.file_type().expect("type reads").is_dir() {
            copy_tree(&e.path(), &dest);
        } else {
            relift_cache::write_if_changed(&dest, &std::fs::read(e.path()).expect("file reads"))
                .expect("file copies");
        }
    }
}

#[test]
fn a_switch_2_program_runs_from_a_moved_copy_of_its_build() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("e2e-shaders-moved");
    let project = tiny::dump_pac(&root, false, false, SWITCH2);
    let cache = root.join("cache").display().to_string();
    let out = tiny::relift(&project, &["--cache-dir", &cache, "import", "../dump"]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let out = tiny::relift(&project, &["--cache-dir", &cache, "-j", "4", "build"]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let build = root.join("cache/projects/tiny/build/host");
    assert!(
        build.join("shaders").is_dir(),
        "the build makes its shader folder"
    );
    assert!(!build.join("c/shaders.c").exists());
    let program = std::fs::read(build.join("tiny")).expect("program reads");
    let here = build.display().to_string();
    assert!(
        !contains(&program, here.as_bytes()),
        "the program names its build folder {here}"
    );
    let moved = root.join("moved");
    std::fs::create_dir_all(&moved).expect("folder is made");
    relift_cache::write_if_changed(&moved.join("tiny"), &program).expect("program copies");
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        std::fs::set_permissions(moved.join("tiny"), std::fs::Permissions::from_mode(0o755))
            .expect("program is executable");
    }
    copy_tree(&build.join("shaders"), &moved.join("shaders"));
    std::fs::remove_dir_all(root.join("cache")).expect("build is removed");
    let run = relift_proc::command(moved.join("tiny"))
        .current_dir(root.join("tiny"))
        .env("RELIFT_PAC", "fast")
        .output()
        .expect("the program runs");
    let stderr = String::from_utf8_lossy(&run.stderr);
    assert!(run.status.success(), "{stderr}");
    assert!(
        String::from_utf8_lossy(&run.stdout).ends_with("done\n"),
        "{stderr}"
    );
}

#[cfg(all(target_os = "linux", target_arch = "x86_64", target_env = "gnu"))]
mod prebuilt {
    use std::path::Path;

    use relift_nds_formats::checksum::hex;
    use sha2::{Digest, Sha256};

    use super::{SWITCH2, contains, tiny};

    fn checked(out: std::process::Output) -> std::process::Output {
        assert!(
            out.status.success(),
            "stdout:\n{}\nstderr:\n{}",
            String::from_utf8_lossy(&out.stdout),
            String::from_utf8_lossy(&out.stderr)
        );
        out
    }

    fn seed_shader(out: &Path) {
        let program = [0x0000_0000_0000_794du64, 0x000f_ea00_0380_0000]
            .into_iter()
            .flat_map(u64::to_le_bytes)
            .collect::<Vec<_>>();
        let key = hex(&Sha256::digest(&program));
        std::fs::create_dir_all(out.join("shaders/programs")).unwrap();
        relift_cache::write_if_changed(&out.join(format!("shaders/programs/{key}.bin")), &program)
            .unwrap();
    }

    #[test]
    fn zig_links_the_release_translator_into_a_switch_program() {
        let Some(zig) = relift_build::find_tool("zig") else {
            relift_build::skip_test("no zig on PATH");
            return;
        };
        let root = tiny::scratch("e2e-xlate-zig");
        let project = tiny::dump_pac(&root, false, false, SWITCH2);
        let cache = root.join("cache");
        let out = cache.join("projects/tiny/build/host");
        let env = [
            ("RELIFT_TOOLCHAIN_ZIG", zig.to_str().unwrap()),
            ("RELIFT_TOOLCHAIN_CLANG", ""),
            ("RELIFT_TEST_SEED", "off"),
        ];
        let cache = cache.to_str().unwrap();
        checked(tiny::relift_env(
            &project,
            &["--cache-dir", cache, "import", "../dump"],
            &env,
        ));
        seed_shader(&out);
        checked(tiny::relift_env(
            &project,
            &["--cache-dir", cache, "-j", "4", "build"],
            &env,
        ));
        assert!(
            Path::new(cache)
                .join("gpu-xlate/release/librelift_gpu_xlate.a")
                .is_file()
        );
        assert!(contains(
            &std::fs::read(out.join("tiny")).unwrap(),
            b"rlx_abi\0"
        ));
        assert!(out.join("licenses/zig-libunwind.txt").is_file());
        std::fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn switch_shaders_link_a_pinned_local_archive_without_cargo() {
        let Some(clang) = relift_build::find_tool("clang") else {
            relift_build::skip_test("no clang on PATH");
            return;
        };
        let Some(ar) = relift_build::find_tool("llvm-ar").or_else(|| relift_build::find_tool("ar"))
        else {
            relift_build::skip_test("no archiver on PATH");
            return;
        };
        let root = tiny::scratch("e2e-xlate-prebuilt");
        let project = tiny::dump_pac(&root, false, false, SWITCH2);
        let src = Path::new(env!("CARGO_MANIFEST_DIR")).parent().unwrap();
        let cache = root.join("cache");
        let out = cache.join("projects/tiny/build/host");
        let cache = cache.to_str().unwrap();
        let runtime_source = src.join("runtime");
        let install = root.join("install-v1");
        relift_cache::sync_tree(&runtime_source, &install.join("runtime"), &|rel| {
            !rel.starts_with("build")
                && std::fs::symlink_metadata(runtime_source.join(rel))
                    .is_ok_and(|m| m.is_file() || m.is_dir())
        })
        .unwrap();
        let installed = root.join("installed");
        std::os::unix::fs::symlink(&install, &installed).unwrap();
        let runtime = installed.join("runtime");
        let bin = root.join("bin");
        std::fs::create_dir_all(&bin).unwrap();
        std::os::unix::fs::symlink(&clang, bin.join("clang")).unwrap();
        for tool in ["ld", "as", "ninja"] {
            if let Some(path) = relift_build::find_tool(tool) {
                std::os::unix::fs::symlink(path, bin.join(tool)).unwrap();
            }
        }
        let env = [("PATH", bin.to_str().unwrap()), ("RELIFT_TEST_SEED", "off")];
        checked(tiny::relift_env(
            &project,
            &["--cache-dir", cache, "import", "../dump"],
            &env,
        ));
        let version = checked(tiny::relift_env(&project, &["--version"], &env));
        let version = std::str::from_utf8(&version.stdout).unwrap().trim();
        let version = version.strip_prefix("relift ").unwrap();
        let tag = if version == "dev" {
            "dev".to_owned()
        } else {
            format!("cli-v{version}")
        };
        let target = "x86_64-unknown-linux-gnu";
        let mirror = root.join("mirror").join(&tag).join(target);
        std::fs::create_dir_all(&mirror).unwrap();
        let archive = mirror.join("librelift_gpu_xlate.a");
        if let Some(fixture) = std::env::var_os("RELIFT_TEST_XLATE_ARCHIVE") {
            relift_cache::write_if_changed(&archive, &std::fs::read(fixture).unwrap()).unwrap();
        } else {
            let c = root.join("xlate-fixture.c");
            let object = root.join("xlate-fixture.o");
            relift_cache::write_if_changed(&c, include_bytes!("tiny/xlate-fixture.c")).unwrap();
            checked(
                relift_proc::command(&clang)
                    .args(["-fPIC", "-c", "-I"])
                    .arg(src.join("gpus/xlate/include"))
                    .arg(&c)
                    .arg("-o")
                    .arg(&object)
                    .output()
                    .unwrap(),
            );
            let zstd = root.join("zstddeclib.o");
            checked(
                relift_proc::command(&clang)
                    .args(["-O1", "-fPIC", "-c"])
                    .arg(runtime.join("third_party/zstd/zstddeclib.c"))
                    .arg("-o")
                    .arg(&zstd)
                    .output()
                    .unwrap(),
            );
            checked(
                relift_proc::command(ar)
                    .arg("crs")
                    .arg(&archive)
                    .arg(&object)
                    .arg(&zstd)
                    .output()
                    .unwrap(),
            );
        }
        let pin = hex(&Sha256::digest(std::fs::read(&archive).unwrap()));
        let handoff = serde_json::json!({
            "relift_tag": tag,
            "target": target,
            "features": [],
            "archive": archive,
            "sha256": pin,
        });
        seed_shader(&out);
        let args = [
            "--cache-dir",
            cache,
            "--runtime-dir",
            runtime.to_str().unwrap(),
            "-j",
            "2",
            "build",
        ];
        let demand = tiny::relift_env(
            &project,
            &args,
            &[env[0], env[1], ("RELIFT_RUSTLIB_MANAGED", "1")],
        );
        let stderr = String::from_utf8_lossy(&demand.stderr);
        assert_eq!(demand.status.code(), Some(79), "{stderr}");
        assert!(
            stderr
                .lines()
                .any(|line| line == "relift-rustlib-required rustlib-xlate"),
            "{stderr}"
        );
        let build = |handoff: &str| {
            tiny::relift_env(
                &project,
                &args,
                &[env[0], env[1], ("RELIFT_XLATE_COMPONENT", handoff)],
            )
        };
        checked(build(&handoff.to_string()));
        let pack = std::fs::read(out.join("shaders/programs.rlsp")).unwrap();
        let shaders = relift_gpu_table::Programs::pack(pack).unwrap();
        assert_eq!(shaders.keys().len(), 1);
        let linked = std::fs::read(out.join("tiny")).unwrap();
        assert!(contains(&linked, b"rlx_abi\0"));
        let cached = Path::new(cache)
            .join("gpu-xlate-prebuilt")
            .join(pin)
            .join("librelift_gpu_xlate.a");
        assert_eq!(
            std::fs::read(&cached).unwrap(),
            std::fs::read(&archive).unwrap()
        );
        let rejected = |handoff: &str, wanted: &str| {
            let result = build(handoff);
            let err = String::from_utf8_lossy(&result.stderr);
            assert!(!result.status.success() && err.contains(wanted), "{err}");
            assert!(
                err.contains("RELIFT_XLATE_COMPONENT:") && !err.contains("cargo ("),
                "{err}"
            );
        };
        rejected("", "invalid JSON handoff");
        for (field, wrong, wanted) in [
            (
                "relift_tag",
                serde_json::json!("cli-v0.0.0-wrong"),
                "relift_tag must match",
            ),
            (
                "target",
                serde_json::json!("aarch64-linux-android"),
                "target must match",
            ),
            (
                "features",
                serde_json::json!(["std"]),
                "features must be empty",
            ),
            (
                "archive",
                serde_json::json!("librelift_gpu_xlate.a"),
                "archive must be an absolute path",
            ),
            (
                "archive",
                serde_json::json!(mirror.join("wrong.a")),
                "archive must be an absolute path",
            ),
            (
                "sha256",
                serde_json::json!("invalid"),
                "sha256 must contain exactly 64 hexadecimal digits",
            ),
        ] {
            let mut invalid = handoff.clone();
            invalid[field] = wrong;
            rejected(&invalid.to_string(), wanted);
        }
        relift_cache::write_if_changed(&archive, b"not the selected archive").unwrap();
        rejected(&handoff.to_string(), "archive SHA-256 does not match");
        std::fs::remove_dir_all(root).unwrap();
    }
}
