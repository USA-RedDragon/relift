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
    check_fixture(
        (n64, little, emulator, write_nr, exit_nr),
        include_bytes!("mips64r2_start.S"),
        ("startup", b"mips wide\n", 27),
    );
}

macro_rules! arithmetic {
    ($name:ident, $abi:literal, $little:literal, $qemu:literal, $write:literal, $exit:literal) => {
        #[test]
        fn $name() {
            check_fixture(
                ($abi, $little, $qemu, $write, $exit),
                include_bytes!("mips64r2_arithmetic.S"),
                ("arithmetic", b"mips arithmetic\n", 28),
            );
        }
    };
}

arithmetic!(
    mips_n64_big_endian_arithmetic,
    true,
    false,
    "mips64",
    5001,
    5058
);
arithmetic!(
    mips_n64_little_endian_arithmetic,
    true,
    true,
    "mips64el",
    5001,
    5205
);
arithmetic!(
    mips_n32_big_endian_arithmetic,
    false,
    false,
    "mipsn32",
    6001,
    6058
);
arithmetic!(
    mips_n32_little_endian_arithmetic,
    false,
    true,
    "mipsn32el",
    6001,
    6205
);

macro_rules! wide_fixture {
    ($case:ident, $source:literal, $stdout:literal, $code:literal) => {
        mod $case {
            fn check(abi: (bool, bool, &str, u32, u32)) {
                super::check_fixture(
                    abi,
                    include_bytes!($source),
                    (stringify!($case), $stdout, $code),
                );
            }

            #[test]
            fn n64_be() {
                check((true, false, "mips64", 5001, 5058));
            }

            #[test]
            fn n64_le() {
                check((true, true, "mips64el", 5001, 5205));
            }

            #[test]
            fn n32_be() {
                check((false, false, "mipsn32", 6001, 6058));
            }

            #[test]
            fn n32_le() {
                check((false, true, "mipsn32el", 6001, 6205));
            }
        }
    };
}

wide_fixture!(logic, "mips64r2_logic.S", b"mips logic\n", 29);
wide_fixture!(shifts, "mips64r2_shifts.S", b"mips shifts\n", 30);
wide_fixture!(rotates, "mips64r2_rotates.S", b"mips rotates\n", 31);
wide_fixture!(memory, "mips64r2_memory.S", b"mips memory\n", 32);
wide_fixture!(unaligned, "mips64r2_unaligned.S", b"mips unaligned\n", 33);
wide_fixture!(movcond, "mips64r2_movcond.S", b"mips movcond\n", 34);
wide_fixture!(branches, "mips64r2_branches.S", b"mips branches\n", 35);
wide_fixture!(transfers, "mips64r2_transfers.S", b"mips transfers\n", 36);

fn check_fixture(
    (n64, little, emulator, write_nr, exit_nr): (bool, bool, &str, u32, u32),
    assembly: &[u8],
    (case, stdout, code): (&str, &[u8], i32),
) {
    let (Some(clang), Some(_)) = (
        relift_build::find_tool("clang"),
        relift_build::find_tool("ld.lld"),
    ) else {
        assert!(std::env::var_os("RELIFT_TEST_MIPS_REQUIRE_QEMU").is_none());
        relift_build::skip_test("no clang with ld.lld on PATH");
        return;
    };
    let root = super::tiny::scratch(&format!("{emulator}-{case}"));
    let source = root.join("start.S");
    let image = root.join("start");
    let (target, abi, bits) = (
        if little { "mips64el" } else { "mips64" },
        if n64 { "64" } else { "n32" },
        if n64 { 64 } else { 32 },
    );
    relift_cache::write_if_changed(&source, assembly).unwrap();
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
        assert_eq!(oracle.stdout, stdout, "{oracle:?}");
        assert_eq!(oracle.status.code(), Some(code), "{oracle:?}");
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
    assert_eq!(out.status.code(), Some(code), "{out:?}");
    std::fs::remove_dir_all(root).unwrap();
}
