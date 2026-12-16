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
