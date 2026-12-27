#[test]
fn mips_n64_big_endian_static_start() {
    check(true, false, "mips64", 5001, 5058);
}

#[test]
fn mips_n64_little_endian_static_start() {
    check(true, true, "mips64el", 5001, 5205);
}

#[test]
fn mips_n32_big_endian_static_start() {
    check(false, false, "mipsn32", 6001, 6058);
}

#[test]
fn mips_n32_little_endian_static_start() {
    check(false, true, "mipsn32el", 6001, 6205);
}

fn check(n64: bool, little: bool, emulator: &str, write_nr: u32, exit_nr: u32) {
    let (Some(clang), Some(_)) = (
        relift_build::find_tool("clang"),
        relift_build::find_tool("ld.lld"),
    ) else {
        assert!(std::env::var_os("RELIFT_TEST_MIPS_REQUIRE_QEMU").is_none());
        relift_build::skip_test("no clang with ld.lld on PATH");
        return;
    };
    let root = super::tiny::scratch(emulator);
    let source = root.join("start.S");
    let image = root.join("start");
    let (target, abi, bits) = (
        if little { "mips64el" } else { "mips64" },
        if n64 { "64" } else { "n32" },
        if n64 { 64 } else { 32 },
    );
    relift_cache::write_if_changed(&source, include_bytes!("mips64r2_start.S")).unwrap();
    let mut command = relift_proc::command(clang);
    if n64 {
        command.arg("-Wl,--image-base=0x120000000");
    }
    let compile = command
        .arg(format!("--target={target}-linux-gnu"))
        .arg(format!("-mabi={abi}"))
        .arg(format!("-DABI_BITS={bits}"))
        .arg(format!("-DWRITE_NR={write_nr}"))
        .arg(format!("-DEXIT_NR={exit_nr}"))
        .args([
            "-march=mips64r2",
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
    assert!(compile.status.success(), "{compile:?}");
    if let Some(qemu) = relift_build::find_tool(&format!("qemu-{emulator}")) {
        let oracle = relift_proc::command("timeout")
            .args(["-k", "10", "10"])
            .arg(qemu)
            .args(["-cpu", "MIPS64R2-generic"])
            .current_dir(&root)
            .arg(&image)
            .output()
            .unwrap();
        assert_eq!(oracle.stdout, b"mips wide\n", "{oracle:?}");
        assert_eq!(oracle.status.code(), Some(27), "{oracle:?}");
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
    assert_eq!(out.stdout, b"mips wide\n", "{out:?}");
    assert_eq!(out.status.code(), Some(27), "{out:?}");
    std::fs::remove_dir_all(root).unwrap();
}
