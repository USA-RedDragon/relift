#[test]
fn rv64_integer_program_starts_and_issues_syscalls() {
    let (Some(clang), Some(_)) = (
        relift_build::find_tool("clang"),
        relift_build::find_tool("ld.lld"),
    ) else {
        relift_build::skip_test("no clang with ld.lld on PATH");
        return;
    };
    let root = super::tiny::scratch("rv64-start");
    let source = root.join("start.S");
    let image = root.join("start");
    std::fs::write(&source, include_str!("riscv_start.S")).unwrap();
    let out = relift_proc::command(clang)
        .args([
            "--target=riscv64-linux-gnu",
            "-march=rv64im",
            "-mabi=lp64",
            "-fuse-ld=lld",
            "-nostdlib",
            "-static",
            "-Wl,--no-relax",
        ])
        .arg(&source)
        .arg("-o")
        .arg(&image)
        .output()
        .unwrap();
    assert!(out.status.success(), "{out:?}");
    if let Some(qemu) = relift_build::find_tool("qemu-riscv64") {
        let oracle = relift_proc::command(qemu).arg(&image).output().unwrap();
        assert_eq!(oracle.stdout, b"riscv linux\n", "{oracle:?}");
        assert_eq!(oracle.status.code(), Some(7), "{oracle:?}");
    } else {
        assert!(std::env::var_os("RELIFT_TEST_RISCV_REQUIRE_QEMU").is_none());
    }
    let (exe, _) = super::built(
        &root.join("rv64"),
        &image,
        root.join("cache").to_str().unwrap(),
        (false, false, true),
        None,
    );
    let out = relift_proc::command(exe)
        .env("RELIFT_REPORT_DIR", &root)
        .output()
        .unwrap();
    assert_eq!(out.stdout, b"riscv linux\n", "{out:?}");
    assert_eq!(out.status.code(), Some(7), "{out:?}");
    std::fs::remove_dir_all(root).unwrap();
}
