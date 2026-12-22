//! Lift a freestanding module with a known return value through the CLI.

mod tiny;

fn cross_build(project: &std::path::Path, cache: &str) {
    if let Ok(target) = std::env::var("RELIFT_WASM_CROSS") {
        let out = tiny::relift(
            project,
            &[
                "--cache-dir",
                cache,
                "build",
                "--target",
                &target,
                "-j",
                "4",
            ],
        );
        assert!(
            out.status.success(),
            "{}",
            String::from_utf8_lossy(&out.stderr)
        );
    }
}

const EXIT_42_WASM: &[u8] = b"\0asm\x01\0\0\0\x01\x05\x01\x60\0\x01\x7f\x03\x02\x01\0\x07\x0a\x01\x06_start\0\0\x0a\x06\x01\x04\0\x41\x2a\x0b";

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
#[test]
fn zig_only_path_builds_native_and_cross_commands() {
    let Some(zig) = relift_build::find_tool("zig") else {
        relift_build::skip_test("needs zig");
        return;
    };
    let root = tiny::scratch("e2e-wasm-zig-only");
    let path = root.join("bin");
    let project = root.join("sample");
    let cache = root.join("cache");
    std::fs::create_dir(&path).unwrap();
    std::fs::create_dir(&project).unwrap();
    std::os::unix::fs::symlink(std::fs::canonicalize(zig).unwrap(), path.join("zig")).unwrap();
    let image = root.join("exit.wasm");
    relift_cache::write_if_changed(&image, EXIT_42_WASM).unwrap();
    let cli = |args: &[&str]| {
        let out = relift_proc::command(env!("CARGO_BIN_EXE_relift"))
            .current_dir(&project)
            .env("PATH", &path)
            .env_remove("RELIFT_ZIG")
            .env_remove("RELIFT_NINJA")
            .env_remove("RELIFT_TOOLCHAIN_ZIG")
            .env_remove("RELIFT_TOOLCHAIN_CLANG")
            .env_remove("RELIFT_TOOLCHAIN_NINJA")
            .arg("--cache-dir")
            .arg(&cache)
            .args(["--package.appimage", "never", "-j", "2"])
            .args(args)
            .output()
            .unwrap();
        assert!(
            out.status.success(),
            "{args:?}: {}",
            String::from_utf8_lossy(&out.stderr)
        );
    };
    cli(&["import", image.to_str().unwrap()]);
    cli(&["build"]);
    let build = cache.join("projects/sample/build");
    assert_eq!(
        relift_proc::command(build.join("host/sample"))
            .env("PATH", &path)
            .status()
            .unwrap()
            .code(),
        Some(42)
    );

    cli(&["build", "--target", "windows-x64"]);
    let pe = std::fs::read(build.join("windows-x64/sample.exe")).unwrap();
    assert_eq!(&pe[..2], b"MZ");
    let offset = u32::from_le_bytes(pe[60..64].try_into().unwrap()) as usize;
    assert_eq!(&pe[offset..offset + 6], b"PE\0\0\x64\x86");

    cli(&["build", "--target", "macos-arm64"]);
    let mac = std::fs::read(build.join("macos-arm64/sample")).unwrap();
    assert_eq!(&mac[..8], b"\xcf\xfa\xed\xfe\x0c\0\0\x01");
    assert_eq!(&mac[12..16], &[2, 0, 0, 0]);
    std::fs::remove_dir_all(root).unwrap();
}

fn windows_wasi_command_links(target: &str, machine: u16) {
    let Some(zig) = relift_build::find_tool("zig") else {
        relift_build::skip_test("needs zig");
        return;
    };
    let root = tiny::scratch(target);
    let project = root.join("sample");
    let cache = root.join("cache");
    std::fs::create_dir(&project).unwrap();
    let source = root.join("probe.c");
    let image = root.join("probe.wasm");
    relift_cache::write_if_changed(&source, include_bytes!("fixtures/windows_wasi.c")).unwrap();
    let compiled = relift_proc::command(&zig)
        .args(["cc", "-target", "wasm32-wasi", "-Os", "-g0"])
        .arg(&source)
        .arg("-o")
        .arg(&image)
        .output()
        .unwrap();
    assert!(compiled.status.success(), "{compiled:?}");
    let cli = |args: &[&str]| {
        let out = tiny::relift(
            &project,
            &[
                ["--cache-dir", cache.to_str().unwrap(), "-j", "2"].as_slice(),
                args,
            ]
            .concat(),
        );
        assert!(out.status.success(), "{target} {args:?}: {out:?}");
    };
    cli(&["import", image.to_str().unwrap()]);
    cli(&["build", "--target", target]);
    let pe =
        std::fs::read(cache.join(format!("projects/sample/build/{target}/sample.exe"))).unwrap();
    assert_eq!(&pe[..2], b"MZ");
    let offset = u32::from_le_bytes(pe[60..64].try_into().unwrap()) as usize;
    assert_eq!(&pe[offset..offset + 4], b"PE\0\0");
    assert_eq!(&pe[offset + 4..offset + 6], &machine.to_le_bytes());
    std::fs::remove_dir_all(root).unwrap();
}

#[test]
fn windows_x64_wasi_command_links() {
    windows_wasi_command_links("windows-x64", 0x8664);
}

#[test]
fn windows_arm64_wasi_command_links() {
    windows_wasi_command_links("windows-arm64", 0xaa64);
}

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
#[test]
fn android_command_build_uses_zig_and_the_ndk_libc() {
    use std::path::PathBuf;
    let Some(ndk) = std::env::var_os("RELIFT_TEST_ANDROID_NDK") else {
        return;
    };
    let ndk = PathBuf::from(ndk);
    let zig = relift_build::find_tool("zig").expect("zig on PATH");
    let ninja = relift_build::find_tool("ninja").expect("ninja on PATH");
    let root = tiny::scratch("e2e-wasm-android-zig");
    let path = root.join("bin");
    std::fs::create_dir(&path).unwrap();
    std::os::unix::fs::symlink(zig, path.join("zig")).unwrap();
    let private_ndk = root.join("ndk");
    let prebuilt = private_ndk.join("toolchains/llvm/prebuilt/linux-x86_64");
    std::fs::create_dir_all(prebuilt.join("bin")).unwrap();
    relift_cache::write_if_changed(
        &private_ndk.join("source.properties"),
        &std::fs::read(ndk.join("source.properties")).unwrap(),
    )
    .unwrap();
    std::os::unix::fs::symlink(
        ndk.join("toolchains/llvm/prebuilt/linux-x86_64/sysroot"),
        prebuilt.join("sysroot"),
    )
    .unwrap();
    for (name, direct) in [("direct", true), ("ninja", false)] {
        let project = root.join(name);
        let cache = project.join("cache");
        std::fs::create_dir(&project).unwrap();
        let image = project.join("exit.wasm");
        relift_cache::write_if_changed(&image, EXIT_42_WASM).unwrap();
        let cli = |args: &[&str]| {
            let mut cmd = relift_proc::command(env!("CARGO_BIN_EXE_relift"));
            cmd.current_dir(&project)
                .env("PATH", &path)
                .env_remove("RELIFT_ZIG")
                .env_remove("RELIFT_NINJA")
                .env_remove("RELIFT_TOOLCHAIN_ZIG")
                .env_remove("RELIFT_TOOLCHAIN_CLANG")
                .env_remove("RELIFT_TOOLCHAIN_NINJA")
                .env("ZIG_LIBC", "not-a-real-config")
                .arg("--cache-dir")
                .arg(&cache)
                .arg("--toolchain.android-ndk")
                .arg(&private_ndk)
                .args(["-j", "2"]);
            if !direct {
                cmd.arg("--toolchain.ninja").arg(&ninja);
            }
            let out = cmd.args(args).output().unwrap();
            assert!(
                out.status.success(),
                "{args:?}: {}",
                String::from_utf8_lossy(&out.stderr)
            );
        };
        cli(&["import", "exit.wasm"]);
        cli(&["build", "--target", "android-arm64"]);
        let program =
            std::fs::read(cache.join(format!("projects/{name}/build/android-arm64/{name}")))
                .unwrap();
        assert_eq!(&program[..6], b"\x7fELF\x02\x01");
        assert_eq!(&program[16..20], &[3, 0, 183, 0]);
        assert!(
            program
                .windows(21)
                .any(|bytes| bytes == b"/system/bin/linker64\0")
        );
    }
    std::fs::remove_dir_all(root).unwrap();
}

#[test]
fn imported_module_runs_after_removing_the_source() {
    if relift_build::find_tool("clang").is_none() && relift_build::find_tool("zig").is_none() {
        relift_build::skip_test("needs zig or clang");
        return;
    }
    let root = tiny::scratch("e2e-wasm");
    let project = root.join("sample");
    std::fs::create_dir_all(&project).expect("project");
    let image = root.join("exit.wasm");
    relift_cache::write_if_changed(&image, EXIT_42_WASM).expect("module");
    let cache = root.join("cache").display().to_string();
    let cli = |args: &[&str]| {
        tiny::relift(
            &project,
            &[["--cache-dir", &cache].as_slice(), args].concat(),
        )
    };
    let out = cli(&["import", &image.display().to_string()]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    std::fs::remove_file(image).expect("remove original");
    let out = cli(&["build"]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let out = cli(&["run"]);
    assert_eq!(
        out.status.code(),
        Some(42),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    std::fs::remove_dir_all(root).expect("cleanup");
}
#[test]
fn wasi_line_counter_uses_only_explicit_capabilities() {
    if relift_build::find_tool("zig").is_none() {
        relift_build::skip_test("needs zig");
        return;
    }
    let root = tiny::scratch("e2e-wasi-lines");
    let project = root.join("sample");
    let data = root.join("data");
    std::fs::create_dir_all(&project).expect("project");
    std::fs::create_dir_all(&data).expect("data");
    let image = root.join("lines.wasm");
    let source = root.join("lines.c");
    relift_cache::write_if_changed(&data.join("input file"), b"one\ntwo\nthree\nlast")
        .expect("input");
    relift_cache::write_if_changed(
        &source,
        br#"#include <stdio.h>
#include <stdlib.h>
int main(int argc, char **argv) {
    if (getenv("PATH")) return 10;
    if (argc != 2) return 11;
    FILE *in = fopen(argv[1], "rb");
    if (!in) return 12;
    unsigned long count = 0;
    int ch;
    while ((ch = fgetc(in)) != EOF) count += ch == '\n';
    if (ferror(in) || fclose(in)) return 13;
    const char *out = getenv("OUTPUT");
    FILE *f = out ? fopen(out, "w") : stdout;
    if (!f) return 14;
    fprintf(f, "%lu %s\n", count, argv[1]);
    return fclose(f) ? 15 : 0;
}"#,
    )
    .expect("C source");
    let compiled = relift_proc::command("zig")
        .args(["cc", "-target", "wasm32-wasi", "-Os", "-g0"])
        .arg(&source)
        .arg("-o")
        .arg(&image)
        .output()
        .expect("zig cc");
    assert!(
        compiled.status.success(),
        "{}",
        String::from_utf8_lossy(&compiled.stderr)
    );
    let cache = root.join("cache").display().to_string();
    let cli = |args: &[&str]| {
        tiny::relift(
            &project,
            &[["--cache-dir", &cache].as_slice(), args].concat(),
        )
    };
    let out = cli(&["import", &image.display().to_string()]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    cross_build(&project, &cache);
    let out = cli(&["run", "--", "/work/input file"]);
    assert_eq!(
        out.status.code(),
        Some(12),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let out = cli(&[
        "run",
        "--",
        "--wasi-dir=/work=../data",
        "--wasi-env=OUTPUT=/work/count",
        "--",
        "/work/input file",
    ]);
    assert!(out.status.success(), "{:?}", out);
    assert_eq!(
        std::fs::read_to_string(data.join("count")).expect("output"),
        "3 /work/input file\n"
    );
    std::fs::remove_dir_all(root).expect("cleanup");
}
#[test]
fn wasi_threads_spawn_independent_instances_on_the_imported_memory() {
    if (relift_build::find_tool("clang").is_none() && relift_build::find_tool("zig").is_none())
        || relift_build::find_tool("wat2wasm").is_none()
    {
        relift_build::skip_test("needs zig or clang, and wat2wasm");
        return;
    }
    let root = tiny::scratch("e2e-wasi-threads");
    let project = root.join("sample");
    std::fs::create_dir_all(&project).expect("project");
    let image = root.join("threads.wasm");
    let source = root.join("threads.wat");
    relift_cache::write_if_changed(
        &source,
        br#"(module
      (import "env" "memory" (memory 1 1 shared))
      (import "wasi" "thread-spawn" (func $spawn (param i32) (result i32)))
      (import "wasi_snapshot_preview1" "proc_exit" (func $exit (param i32)))
      (global $private (mut i32) (i32.const 0))
      (func (export "wasi_thread_start") (param $tid i32) (param $arg i32)
        (if (global.get $private) (then unreachable))
        (i32.atomic.store (local.get $arg) (local.get $tid))
        (drop (memory.atomic.notify (local.get $arg) (i32.const 1)))
        (if (i32.eq (local.get $arg) (i32.const 8)) (then (call $exit (i32.const 39)))))
      (func (export "_start") (local $tid i32)
        (global.set $private (i32.const 1))
        (local.set $tid (call $spawn (i32.const 4)))
        (if (i32.le_s (local.get $tid) (i32.const 0)) (then unreachable))
        (drop (memory.atomic.wait32 (i32.const 4) (i32.const 0) (i64.const 5000000000)))
        (if (i32.ne (local.get $tid) (i32.atomic.load (i32.const 4))) (then unreachable))
        (drop (call $spawn (i32.const 8)))
        (drop (memory.atomic.wait32 (i32.const 0) (i32.const 0) (i64.const 5000000000)))
        unreachable))"#,
    )
    .expect("wat");
    let compiled = relift_proc::command("wat2wasm")
        .arg("--enable-threads")
        .arg(&source)
        .arg("-o")
        .arg(&image)
        .output()
        .expect("wat2wasm");
    assert!(
        compiled.status.success(),
        "{}",
        String::from_utf8_lossy(&compiled.stderr)
    );
    let cache = root.join("cache").display().to_string();
    let out = tiny::relift(
        &project,
        &[
            "--cache-dir",
            &cache,
            "import",
            &image.display().to_string(),
        ],
    );
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    cross_build(&project, &cache);
    let out = tiny::relift(&project, &["--cache-dir", &cache, "run"]);
    assert_eq!(
        out.status.code(),
        Some(39),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    std::fs::remove_dir_all(root).expect("cleanup");
}

#[test]
fn webgpu_triangle_readback() {
    if std::env::var_os("RELIFT_WGPU_NATIVE").is_none() || relift_build::find_tool("zig").is_none()
    {
        relift_build::skip_test("needs RELIFT_WGPU_NATIVE, a GPU adapter and zig");
        return;
    }
    let root = tiny::scratch("e2e-wasm-webgpu");
    let project = root.join("triangle");
    std::fs::create_dir_all(&project).expect("project");
    let image = root.join("triangle.wasm");
    let rt = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("../runtime");
    let compiler = relift_proc::command("zig")
        .args(["cc", "-target", "wasm32-wasi", "-Os", "-g0", "-I"])
        .arg(rt.join("third_party/wgpu-native/ffi/webgpu-headers"))
        .arg(rt.join("guests/wasm/tests/triangle.c"))
        .arg("-o")
        .arg(&image)
        .output()
        .expect("zig cc");
    assert!(
        compiler.status.success(),
        "{}",
        String::from_utf8_lossy(&compiler.stderr)
    );
    let cache = root.join("cache").display().to_string();
    for args in [
        vec!["import", image.to_str().expect("path")],
        vec!["run", "--", "--wasi-dir=/out=."],
    ] {
        let out = tiny::relift(
            &project,
            &[["--cache-dir", &cache].as_slice(), &args].concat(),
        );
        assert!(out.status.success(), "{out:?}");
    }
    let pixels = std::fs::read(project.join("triangle.rgba")).expect("readback");
    assert_eq!(pixels.len(), 64 * 64 * 4);
    let color = |x: usize, y: usize| {
        let start = (64 * y + x) * 4;
        &pixels[start..start + 4]
    };
    for (x, y) in [(0, 0), (63, 63), (12, 12), (51, 12)] {
        assert_eq!(color(x, y), [0, 0, 64, 255]);
    }
    for (x, y) in [(32, 12), (32, 32), (16, 52), (48, 52)] {
        assert!(
            matches!(color(x, y), [255, 127 | 128, 0, 255]),
            "RGBA8 at {x},{y}: {:?}",
            color(x, y)
        );
    }
    std::fs::remove_dir_all(root).expect("cleanup");
}
