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
        None,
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
                None,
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
        wide_fixture!($case, $source, $stdout, $code, None);
    };
    ($case:ident, $source:literal, $stdout:literal, $code:literal, $input:expr) => {
        mod $case {
            fn check(abi: (bool, bool, &str, u32, u32)) {
                super::check_fixture(
                    abi,
                    include_bytes!($source),
                    (stringify!($case), $stdout, $code),
                    $input,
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

wide_fixture!(wide_signal, "mips_wide_signal.S", b"S", 49);
wide_fixture!(wide_tls, "mips_wide_tls.S", b"T", 50);
wide_fixture!(logic, "mips64r2_logic.S", b"mips logic\n", 29);
wide_fixture!(shifts, "mips64r2_shifts.S", b"mips shifts\n", 30);
wide_fixture!(rotates, "mips64r2_rotates.S", b"mips rotates\n", 31);
wide_fixture!(memory, "mips64r2_memory.S", b"mips memory\n", 32);
wide_fixture!(
    memory_syscalls,
    "mips_memory_syscalls.S",
    b"Z",
    38,
    Some(&super::super::mips::memory_input())
);
wide_fixture!(
    open_syscalls,
    "mips_open_syscalls.S",
    b"file",
    39,
    Some(b"file")
);
wide_fixture!(seek_syscalls, "mips_wide_seek.S", b"le", 41, Some(b"file"));
wide_fixture!(vectors, "mips_vectors.S", b"cdab", 42, Some(b"abcd"));
wide_fixture!(file_pos, "mips_pos.S", b"Y", 51, Some(b"file"));
wide_fixture!(file_dir, "mips_dir.S", b"Y", 52, Some(b"file"));
wide_fixture!(
    file_vm,
    "mips_vm.S",
    b"Y",
    53,
    Some(&super::super::mips::memory_input())
);
#[cfg(target_os = "linux")]
wide_fixture!(mlock_refused, "mips_mlock_refused.S", b"Y", 53);
wide_fixture!(file_poll, "mips_poll.S", b"Y", 54, Some(b"file"));
wide_fixture!(file_proc, "mips_proc.S", b"Y", 55, Some(b"file"));
wide_fixture!(socket_io, "mips_socket.S", b"S", 62);
wide_fixture!(process_wait, "mips_wait.S", b"W", 61);
wide_fixture!(fpe_signal, "mips_fpe.S", b"E", 60);
wide_fixture!(hard_float, "mips_fp.S", b"F", 57);
wide_fixture!(file_extra, "mips_extra.S", b"Y", 58);
wide_fixture!(file_threads, "mips_threads.S", b"Y", 56);

wide_fixture!(handlers, "mips_handlers.S", b"H", 62);

wide_fixture!(file_aio, "mips_aio.S", b"A", 63);
wide_fixture!(file_fcntl, "mips_fcntl.S", b"J", 44, Some(b"file"));
wide_fixture!(file_stat, "mips_stat.S", b"K", 45, Some(b"file"));
wide_fixture!(file_clock, "mips_clock.S", b"L", 46, Some(b"file"));
wide_fixture!(
    file_program,
    "mips_file.c",
    b"read: file",
    47,
    Some(b"file")
);
wide_fixture!(file_ioctl, "mips_ioctl.S", b"I", 43, Some(b"file"));
wide_fixture!(unaligned, "mips64r2_unaligned.S", b"mips unaligned\n", 33);
wide_fixture!(movcond, "mips64r2_movcond.S", b"mips movcond\n", 34);
wide_fixture!(branches, "mips64r2_branches.S", b"mips branches\n", 35);
wide_fixture!(transfers, "mips64r2_transfers.S", b"mips transfers\n", 36);
wide_fixture!(
    read,
    "mips_read.S",
    b"\x80\0\xff\n",
    37,
    Some(b"\x80\0\xff\n")
);

fn check_fixture(
    (n64, little, emulator, write_nr, exit_nr): (bool, bool, &str, u32, u32),
    assembly: &[u8],
    (case, stdout, code): (&str, &[u8], i32),
    input: Option<&[u8]>,
) {
    let (Some(clang), Some(lld)) = (
        relift_build::find_tool("clang"),
        relift_build::find_tool("ld.lld"),
    ) else {
        assert!(std::env::var_os("RELIFT_TEST_MIPS_REQUIRE_QEMU").is_none());
        relift_build::skip_test("no clang with ld.lld on PATH");
        return;
    };
    let root = super::tiny::scratch(&format!("{emulator}-{case}"));
    let stdin_path = root.join("stdin");
    if let Some(input) = input {
        relift_cache::write_if_changed(&stdin_path, input).unwrap();
    }
    let run = |command: &mut std::process::Command| {
        if input.is_some() {
            command.stdin(std::fs::File::open(&stdin_path).unwrap());
        }
        command.output().unwrap()
    };
    let is_c = case == "file_program";
    let source = root.join(if is_c { "start.c" } else { "start.S" });
    let image = root.join("start");
    let (target, abi, bits) = (
        if little { "mips64el" } else { "mips64" },
        if n64 { "64" } else { "n32" },
        if n64 { 64 } else { 32 },
    );
    relift_cache::write_if_changed(&source, assembly).unwrap();
    let target = format!("--target={target}-linux-gnu");
    let abi = format!("-mabi={abi}");
    let bits = format!("-DABI_BITS={bits}");
    let write = format!("-DWRITE_NR={write_nr}");
    let exit = format!("-DEXIT_NR={exit_nr}");
    let mut compile_args = vec![
        target.as_str(),
        abi.as_str(),
        bits.as_str(),
        write.as_str(),
        exit.as_str(),
        "-march=mips64r2",
        if matches!(case, "hard_float" | "wide_signal" | "fpe_signal") {
            "-mhard-float"
        } else {
            "-msoft-float"
        },
        "-mno-abicalls",
    ];
    if is_c {
        compile_args.extend(["-ffreestanding", "-G0"]);
    }
    let link_args = if n64 {
        ["--image-base=0x120000000"].as_slice()
    } else {
        &[]
    };
    super::link_freestanding(&clang, &lld, &source, &image, &compile_args, link_args);
    if let Some(qemu) = relift_build::find_tool(&format!("qemu-{emulator}")) {
        let aio = (case == "file_aio").then(|| super::aio_oracle_lock(case));
        let oracle = run(relift_proc::command("timeout")
            .args(["-k", "10", "60"])
            .arg(qemu)
            .args(["-cpu", "MIPS64R2-generic"])
            .current_dir(&root)
            .arg(&image));
        drop(aio);
        if case == "mlock_refused" {
            assert_eq!(oracle.stdout, b"Q", "{oracle:?}");
        } else if case == "file_aio" && oracle.stdout == b"Q" {
            assert_eq!(stdout, b"A");
        } else if case == "file_proc" && oracle.stdout == b"Q" {
            assert_eq!(stdout, b"Y");
        } else if n64 || case != "file_poll" || oracle.stdout != b"Q" {
            assert_eq!(oracle.stdout, stdout, "{oracle:?}");
        }
        assert_eq!(oracle.status.code(), Some(code), "{oracle:?}");
    } else {
        assert!(std::env::var_os("RELIFT_TEST_MIPS_REQUIRE_QEMU").is_none());
    }
    let (exe, _) = super::built(
        &root.join("project"),
        &image,
        root.join("cache").to_str().unwrap(),
        (case == "fpe_signal", false, true),
        None,
    );
    let out = run(super::mips::lifted_command(&exe, assembly)
        .current_dir(&root)
        .env("RELIFT_REPORT_DIR", &root));
    assert_eq!(out.stdout, stdout, "{out:?}");
    assert_eq!(out.status.code(), Some(code), "{out:?}");
    std::fs::remove_dir_all(root).unwrap();
}
