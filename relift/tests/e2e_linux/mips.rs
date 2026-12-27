#[test]
fn mips_o32_big_endian_starts_and_issues_syscalls() {
    check_program(
        "mips",
        4001,
        include_bytes!("mips_start.S"),
        b"mips linux\n",
        12,
    );
}

#[test]
fn mips_o32_little_endian_starts_and_issues_syscalls() {
    check_program(
        "mipsel",
        4246,
        include_bytes!("mips_start.S"),
        b"mips linux\n",
        12,
    );
}

#[test]
fn mips_o32_big_endian_aligned_memory() {
    check_program(
        "mips",
        4001,
        include_bytes!("mips_memory.S"),
        b"mips memory\n",
        13,
    );
}

#[test]
fn mips_o32_little_endian_aligned_memory() {
    check_program(
        "mipsel",
        4246,
        include_bytes!("mips_memory.S"),
        b"mips memory\n",
        13,
    );
}

fn check_program(arch: &str, exit_nr: u32, assembly: &[u8], stdout: &[u8], code: i32) {
    let (Some(clang), Some(_)) = (
        relift_build::find_tool("clang"),
        relift_build::find_tool("ld.lld"),
    ) else {
        relift_build::skip_test("no clang with ld.lld on PATH");
        return;
    };
    let root = super::tiny::scratch(&format!("{arch}-{code}"));
    let source = root.join("start.S");
    let image = root.join("start");
    relift_cache::write_if_changed(&source, assembly).unwrap();
    let out = relift_proc::command(clang)
        .arg(format!("--target={arch}-linux-gnu"))
        .arg(format!("-DEXIT_NR={exit_nr}"))
        .args([
            "-march=mips32r2",
            "-mabi=32",
            "-msoft-float",
            "-mno-abicalls",
            "-fno-pic",
            "-fuse-ld=lld",
            "-nostdlib",
            "-static",
            "-Wl,-e,_start",
        ])
        .arg(&source)
        .arg("-o")
        .arg(&image)
        .output()
        .unwrap();
    assert!(out.status.success(), "{out:?}");
    let status = Some(code);
    if let Some(qemu) = relift_build::find_tool(&format!("qemu-{arch}")) {
        let oracle = relift_proc::command("timeout")
            .args(["-k", "10", "10"])
            .arg(qemu)
            .current_dir(&root)
            .arg(&image)
            .output()
            .unwrap();
        assert_eq!(oracle.stdout, stdout, "{oracle:?}");
        assert_eq!(oracle.status.code(), status, "{oracle:?}");
    } else {
        assert!(std::env::var_os("RELIFT_TEST_MIPS_REQUIRE_QEMU").is_none());
    }
    let (exe, _) = super::built(
        &root.join("project"),
        &image,
        root.join("cache").to_str().unwrap(),
        (false, false, true),
        None,
    );
    let out = relift_proc::command(exe)
        .current_dir(&root)
        .env("RELIFT_REPORT_DIR", &root)
        .output()
        .unwrap();
    assert_eq!(out.stdout, stdout, "{out:?}");
    assert_eq!(out.status.code(), status, "{out:?}");
    std::fs::remove_dir_all(root).unwrap();
}
