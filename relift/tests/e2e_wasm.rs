//! Lift a freestanding module with a known return value through the CLI.

mod tiny;

#[test]
fn imported_module_runs_after_removing_the_source() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("e2e-wasm");
    let project = root.join("sample");
    std::fs::create_dir_all(&project).expect("project");
    let image = root.join("exit.wasm");
    let wasm = b"\0asm\x01\0\0\0\x01\x05\x01\x60\0\x01\x7f\x03\x02\x01\0\x07\x0a\x01\x06_start\0\0\x0a\x06\x01\x04\0\x41\x2a\x0b";
    relift_cache::write_if_changed(&image, wasm).expect("module");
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
    if !cfg!(target_os = "linux")
        || relift_build::find_tool("clang").is_none()
        || relift_build::find_tool("zig").is_none()
    {
        relift_build::skip_test("needs Linux, clang and zig");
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
