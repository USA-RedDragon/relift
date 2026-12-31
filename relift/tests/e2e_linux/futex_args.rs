#[test]
fn eventfd_blocking_matches_linux() {
    check_static(
        "eventfd-block",
        include_bytes!("eventfd-block.c"),
        "-mno-sse",
    );
}

#[test]
fn timerfd_cancel_controls_match_linux() {
    check_static("timer-cancel", include_bytes!("timer-cancel.c"), "-mno-sse");
}

#[test]
fn timerfd_close_rescans_poll_but_preserves_read() {
    check_static("timer-close", include_bytes!("timer-close.c"), "-mno-sse");
}

#[test]
fn timerfd_aliases_survive_exec() {
    check_static("timer-exec", include_bytes!("timer-exec.c"), "-mno-sse");
}

#[test]
fn eventfd_status_survives_fork_exec() {
    check_static("eventfd-exec", include_bytes!("eventfd-exec.c"), "-mno-sse");
}

#[test]
fn eventfd_write_waits_for_enough_space() {
    check_static(
        "eventfd-space",
        include_bytes!("eventfd-space.c"),
        "-mno-sse",
    );
}

#[test]
fn eventfd_readv_waits_and_scatters() {
    check_static(
        "eventfd-readv",
        include_bytes!("eventfd-block.c"),
        "-DEVENT_VECTOR=1",
    );
}

#[test]
fn eventfd_writev_waits_for_enough_space() {
    check_static(
        "eventfd-writev",
        include_bytes!("eventfd-space.c"),
        "-DEVENT_VECTOR=2",
    );
}

#[test]
fn eventfd_rejects_oversized_writes() {
    check_static(
        "eventfd-count",
        include_bytes!("eventfd-block.c"),
        "-DEVENT_VECTOR=3",
    );
}

#[test]
fn aio_setup_context_reuse_matches_linux() {
    check_static("aio-setup", include_bytes!("aio-setup.c"), "-mno-sse");
}

#[test]
fn aio_setup_argument_limits_match_linux() {
    check_static(
        "aio-setup-limits",
        include_bytes!("aio-setup.c"),
        "-DSETUP_LIMITS",
    );
}

#[test]
fn aio_setup_quota_follows_guest_process_lifetime() {
    check_static("aio-quota", include_bytes!("aio-quota.c"), "-mno-sse");
}

#[test]
fn aio_ring_mapping_matches_linux() {
    check_static("aio-ring", include_bytes!("aio-ring.c"), "-mno-sse");
}

#[test]
fn aio_poll_notifies_without_reap_after_fork_and_reuse() {
    check_static(
        "aio-async-poll",
        include_bytes!("aio-lifetime.c"),
        "-DASYNC_POLL",
    );
}

fn check_aio_remap(name: &str, arg: &str) {
    let source = include_str!("aio-remap.c").replace(
        "#include \"aio-lifetime.c\"",
        include_str!("aio-lifetime.c"),
    );
    check_static(name, source.as_bytes(), arg);
}

macro_rules! aio_remap_case {
    ($name:ident, $arg:literal) => {
        #[test]
        fn $name() {
            check_aio_remap(stringify!($name), $arg);
        }
    };
}

aio_remap_case!(aio_remap_full, "-DREMAP_CASE=0");
aio_remap_case!(aio_remap_prefix, "-DREMAP_CASE=1");
aio_remap_case!(aio_remap_tail, "-DREMAP_CASE=2");
aio_remap_case!(aio_remap_split_protection, "-DREMAP_CASE=3");
aio_remap_case!(aio_remap_dontunmap, "-DREMAP_CASE=4");
aio_remap_case!(aio_remap_expand, "-DREMAP_CASE=5");
aio_remap_case!(aio_remap_protected_prefix, "-DREMAP_CASE=6");
aio_remap_case!(aio_remap_shrink, "-DREMAP_CASE=7");

fn check_aio_wait(name: &str, arg: &str) {
    let source = include_str!("aio-wait.c").replace(
        "#include \"aio-lifetime.c\"",
        include_str!("aio-lifetime.c"),
    );
    check_static(name, source.as_bytes(), arg);
}

#[test]
fn aio_wait_huge_timeout_matches_linux() {
    check_aio_wait("aio-wait-huge", "-DHUGE_TIMEOUT");
}

#[test]
fn aio_wait_relocated_ring_matches_linux() {
    check_aio_wait("aio-wait-move", "-DMOVE_RING");
}

#[test]
fn aio_wait_signals_match_linux() {
    check_aio_wait("aio-wait-signal", "-DSIGNAL_WAIT");
}

#[test]
fn aio_wait_destroy_matches_linux() {
    check_aio_wait("aio-wait-destroy", "-DDESTROY_WAIT");
}

fn check_aio_wait_abi(name: &str, target: &str, flags: &[&str]) {
    let (Some(clang), Some(lld)) = (
        relift_build::find_tool("clang"),
        relift_build::find_tool("ld.lld"),
    ) else {
        relift_build::skip_test("no clang with ld.lld on PATH");
        return;
    };
    let root = super::tiny::scratch(name);
    let source = root.join("fixture.c");
    let native = root.join("native");
    let image = root.join("fixture");
    relift_cache::write_if_changed(&source, include_bytes!("aio-wait-abi.c")).unwrap();
    super::link_freestanding(&clang, &lld, &source, &native, &["-mno-sse"], &[]);
    let aio = super::aio_oracle_lock(name);
    let oracle = relift_proc::command(&native).output().unwrap();
    drop(aio);
    assert_eq!(oracle.status.code(), Some(0), "{name} native: {oracle:?}");
    let target = format!("--target={target}");
    let args: Vec<_> = std::iter::once(target.as_str())
        .chain(flags.iter().copied())
        .collect();
    super::link_freestanding(&clang, &lld, &source, &image, &args, &["--no-relax"]);
    let (exe, _) = super::built(
        &root.join("project"),
        &image,
        root.join("cache").to_str().unwrap(),
        (false, false, true),
        None,
    );
    let out = relift_proc::command(exe).output().unwrap();
    assert_eq!(out.status.code(), oracle.status.code(), "{name}: {out:?}");
    std::fs::remove_dir_all(root).unwrap();
}

macro_rules! aio_wait_abi {
    ($name:ident, $target:literal $(, $flag:literal)* $(,)?) => {
        #[test]
        fn $name() {
            check_aio_wait_abi(stringify!($name), $target, &[$($flag),*]);
        }
    };
}

aio_wait_abi!(
    aio_wait_abi_arm,
    "armv6-linux-gnueabi",
    "-marm",
    "-mfloat-abi=soft"
);
aio_wait_abi!(aio_wait_abi_arm64, "aarch64-linux-gnu");
aio_wait_abi!(aio_wait_abi_i386, "i386-linux-gnu", "-mno-sse");
aio_wait_abi!(aio_wait_abi_ppc32, "powerpc-linux-gnu");
aio_wait_abi!(
    aio_wait_abi_rv64,
    "riscv64-linux-gnu",
    "-march=rv64im",
    "-mabi=lp64"
);

macro_rules! aio_wait_mips {
    ($name:ident, $target:literal, $abi:literal, $cpu:literal) => {
        aio_wait_abi!(
            $name,
            $target,
            $abi,
            $cpu,
            "-mno-abicalls",
            "-msoft-float",
            "-G0"
        );
    };
}

aio_wait_mips!(
    aio_wait_abi_o32_be,
    "mips-linux-gnu",
    "-mabi=32",
    "-march=mips32r2"
);
aio_wait_mips!(
    aio_wait_abi_o32_le,
    "mipsel-linux-gnu",
    "-mabi=32",
    "-march=mips32r2"
);
aio_wait_mips!(
    aio_wait_abi_n32_be,
    "mips64-linux-gnu",
    "-mabi=n32",
    "-march=mips64r2"
);
aio_wait_mips!(
    aio_wait_abi_n32_le,
    "mips64el-linux-gnu",
    "-mabi=n32",
    "-march=mips64r2"
);
aio_wait_mips!(
    aio_wait_abi_n64_be,
    "mips64-linux-gnu",
    "-mabi=64",
    "-march=mips64r2"
);
aio_wait_mips!(
    aio_wait_abi_n64_le,
    "mips64el-linux-gnu",
    "-mabi=64",
    "-march=mips64r2"
);

#[test]
fn aio_lifetime_matches_linux() {
    check_static("aio-lifetime", include_bytes!("aio-lifetime.c"), "-mno-sse");
}

#[test]
fn aio_cancel_during_pipe_read_matches_linux() {
    check_static(
        "aio-blocking",
        include_bytes!("aio-lifetime.c"),
        "-DBLOCKING",
    );
}

#[test]
fn futex_argument_checks_match_linux() {
    check_static(
        "futex-args",
        include_bytes!("futex-args.c"),
        "-DDIVERGENCE=0",
    );
}

#[test]
fn named_session_keyring_can_be_rejoined() {
    check_static(
        "keyring-named",
        include_bytes!("keyring-named.c"),
        "-mno-sse",
    );
}

#[test]
fn seccomp_tsync_applies_the_filter_and_no_new_privs_to_existing_threads() {
    check_static(
        "seccomp-sync",
        include_bytes!("seccomp-tsync.c"),
        "-DDIVERGENCE=0",
    );
}

#[test]
fn seccomp_tsync_reports_a_divergent_thread_without_modifying_other_threads() {
    check_static(
        "seccomp-diverge",
        include_bytes!("seccomp-tsync.c"),
        "-DDIVERGENCE=1",
    );
}

#[test]
fn shared_futex_wakes_across_fork() {
    check_static("futex-shared", include_bytes!("futex-shared.c"), "-mno-sse");
}

#[test]
fn shared_futex_wakes_through_an_alias() {
    check_static("futex-alias", include_bytes!("futex-alias.c"), "-mno-sse");
}

#[test]
fn shared_futex_requeue_preserves_masks_and_timeouts() {
    check_static(
        "futex-requeue",
        include_bytes!("futex-requeue.c"),
        "-mno-sse",
    );
}

#[test]
fn shared_futex2_masked_wait_and_requeue_mix_with_legacy_calls() {
    check_static(
        "futex-masked",
        include_bytes!("futex-requeue.c"),
        "-DMASKED",
    );
}

#[test]
fn mixed_futex_vector_keeps_the_requeued_index() {
    check_static(
        "futex-vector",
        include_bytes!("futex-requeue.c"),
        "-DVECTOR",
    );
}

#[test]
fn shared_futex_signal_interrupts_a_timed_wait() {
    check_static(
        "futex-interrupt",
        include_bytes!("futex-interrupt.c"),
        "-mno-sse",
    );
}

#[test]
fn sigaction_copyout_matches_linux() {
    check_static(
        "sigaction-order",
        include_bytes!("sigaction-order.c"),
        "-mno-sse",
    );
}

fn check_ring_remap(name: &str, arg: &str, native: &[u8], lifted: &[u8]) {
    let decode = |bytes: &[u8]| {
        assert_eq!(bytes.len(), 17 * 8, "{name}: incomplete AIO remap record");
        std::array::from_fn::<_, 17, _>(|i| i64::from_le_bytes(bytes.as_chunks::<8>().0[i]))
    };
    let host = decode(native);
    let guest = decode(lifted);
    assert_eq!(guest[16], -22, "{name}: lifted partial ring probe");
    let partial = match host[16] {
        -22 => false,
        1 => true,
        other => panic!("{name}: unknown kernel partial ring probe: {other}"),
    };
    let full = [1, -22, 0, 1, 71, 65, 1, 0, -22, -12, -12, 0, -12, -12, 0, 0];
    let rejected = [-22, 1, 71, -22, 0, 65, 1, -22, 0, -12, -12, 0, 0, 0, -12, 0];
    let mut expected = rejected;
    let mut legacy = full;
    match arg {
        "-DREMAP_CASE=0" => expected = full,
        "-DREMAP_CASE=1" | "-DREMAP_CASE=6" => {
            legacy[10] = 0;
            legacy[13] = 0;
        }
        "-DREMAP_CASE=2" => {
            legacy[9] = 0;
            legacy[12] = 0;
        }
        "-DREMAP_CASE=3" => {
            legacy[3..8].copy_from_slice(&[-22, 0, 0, 1, -22]);
        }
        "-DREMAP_CASE=4" | "-DREMAP_CASE=5" => {
            if arg == "-DREMAP_CASE=5" {
                expected[0] = -14;
            }
            expected[14] = 0;
            expected[15] = 0x2f6e6169;
            legacy = expected;
        }
        "-DREMAP_CASE=7" => expected[13] = -12,
        _ => panic!("{name}: unknown AIO remap case {arg}"),
    }
    let oracle = if partial { legacy } else { expected };
    assert_eq!(
        host[..16],
        oracle,
        "{name}: kernel remap (partial={partial})"
    );
    assert_eq!(guest[..16], expected, "{name}: lifted remap");
    eprintln!("{name}: kernel accepts partial AIO ring moves: {partial}");
}

fn check_static(name: &str, source: &[u8], arg: &str) {
    let (Some(clang), Some(lld)) = (
        relift_build::find_tool("clang"),
        relift_build::find_tool("ld.lld"),
    ) else {
        relift_build::skip_test("no clang with ld.lld on PATH");
        return;
    };
    let root = super::tiny::scratch(name);
    let fixture = root.join("fixture.c");
    let image = root.join(name);
    relift_cache::write_if_changed(&fixture, source).unwrap();
    let mut args = vec![arg];
    let no_sse = matches!(
        arg,
        "-DMASKED"
            | "-DVECTOR"
            | "-DBLOCKING"
            | "-DASYNC_POLL"
            | "-DHUGE_TIMEOUT"
            | "-DMOVE_RING"
            | "-DSIGNAL_WAIT"
            | "-DDESTROY_WAIT"
    ) || arg.starts_with("-DEVENT_VECTOR=")
        || arg.starts_with("-DREMAP_CASE=");
    args.extend(no_sse.then_some("-mno-sse"));
    super::link_freestanding(&clang, &lld, &fixture, &image, &args, &[]);
    let aio = name
        .starts_with("aio")
        .then(|| super::aio_oracle_lock(name));
    let quota = (name == "aio-quota").then(|| super::aio_usage(name));
    let oracle = relift_proc::command(&image).output().unwrap();
    if let Some((before, max)) = quota {
        let (after, limit) = super::aio_usage(name);
        assert!(
            oracle.status.success() && before == after && max == limit,
            "{name}: kernel oracle aio-nr={before}->{after} aio-max-nr={max}->{limit}: {oracle:?}"
        );
    }
    drop(aio);
    assert_eq!(
        oracle.status.code(),
        Some(0),
        "{name}: kernel oracle: {oracle:?}"
    );
    let (exe, _) = super::built(
        &root.join("project"),
        &image,
        root.join("cache").to_str().unwrap(),
        (false, false, true),
        None,
    );
    let out = relift_proc::command(exe).output().unwrap();
    assert_eq!(out.status.code(), oracle.status.code(), "lifted: {out:?}");
    if arg.starts_with("-DREMAP_CASE=") {
        check_ring_remap(name, arg, &oracle.stdout, &out.stdout);
    } else if name == "aio-lifetime" {
        let fork = match oracle.stdout.as_slice() {
            bytes if bytes == (-12_i64).to_le_bytes() => "absent",
            bytes if bytes == 0_i64.to_le_bytes() => "inherited",
            bytes => panic!("{name}: unknown kernel fork mapping: {bytes:?}"),
        };
        eprintln!("{name}: kernel fork ring mapping: {fork}");
        assert_eq!(
            out.stdout,
            (-12_i64).to_le_bytes(),
            "{name}: lifted fork ring mapping"
        );
    }
    std::fs::remove_dir_all(root).unwrap();
}

fn check_aio_setup_abi(name: &str, target: &str, numbers: (u32, u32, u32), flags: &[&str]) {
    let (Some(clang), Some(lld)) = (
        relift_build::find_tool("clang"),
        relift_build::find_tool("ld.lld"),
    ) else {
        relift_build::skip_test("no clang with ld.lld on PATH");
        return;
    };
    let root = super::tiny::scratch(&format!("aio-setup-{name}"));
    let source = root.join("fixture.c");
    let image = root.join("fixture");
    let object = root.join("fixture.o");
    relift_cache::write_if_changed(&source, include_bytes!("aio-setup.c")).unwrap();
    let build =
        |target: &str, (setup, destroy, exit): (u32, u32, u32), flags: &[&str], limits: bool| {
            let out = relift_proc::command(&clang)
                .args([
                    "-O2",
                    "-fno-pie",
                    "-fno-pic",
                    "-fno-stack-protector",
                    "-fno-builtin",
                    "-c",
                ])
                .arg(format!("--target={target}"))
                .arg(format!("-DNR_SETUP={setup}"))
                .arg(format!("-DNR_DESTROY={destroy}"))
                .arg(format!("-DNR_EXIT={exit}"))
                .args(limits.then_some("-DSETUP_LIMITS"))
                .args(flags)
                .arg(&source)
                .arg("-o")
                .arg(&object)
                .output()
                .unwrap();
            assert!(out.status.success(), "{name}: fixture compile: {out:?}");
            let out = relift_proc::command(&lld)
                .args(["-static", "-e", "_start", "--no-relax"])
                .arg(&object)
                .arg("-o")
                .arg(&image)
                .output()
                .unwrap();
            assert!(out.status.success(), "{name}: fixture link: {out:?}");
        };
    for limits in [false, true] {
        build("x86_64-linux-gnu", (206, 207, 231), &["-mno-sse"], limits);
        let aio = super::aio_oracle_lock(name);
        let oracle = relift_proc::command(&image).output().unwrap();
        drop(aio);
        assert!(oracle.status.success(), "{name}: kernel oracle: {oracle:?}");
        build(target, numbers, flags, limits);
        let tag = if limits { "limits" } else { "contexts" };
        let (exe, _) = super::built(
            &root.join(tag),
            &image,
            root.join("cache").to_str().unwrap(),
            (false, false, true),
            None,
        );
        let lifted = relift_proc::command(exe).output().unwrap();
        assert_eq!(
            lifted.status.code(),
            oracle.status.code(),
            "{name}/{tag}: {lifted:?}"
        );
    }
    std::fs::remove_dir_all(root).unwrap();
}

macro_rules! aio_setup_abi {
    ($name:ident, $target:literal, $setup:literal, $destroy:literal, $exit:literal $(, $flag:literal)* $(,)?) => {
        #[test]
        fn $name() {
            check_aio_setup_abi(stringify!($name), $target, ($setup, $destroy, $exit), &[$($flag),*]);
        }
    };
}

aio_setup_abi!(
    aio_setup_arm,
    "armv5te-linux-gnueabi",
    243,
    244,
    248,
    "-marm"
);
aio_setup_abi!(aio_setup_arm64, "aarch64-linux-gnu", 0, 1, 94);
aio_setup_abi!(aio_setup_i386, "i386-linux-gnu", 245, 246, 252, "-mno-sse");
aio_setup_abi!(aio_setup_ppc32, "powerpc-linux-gnu", 227, 228, 234);
aio_setup_abi!(
    aio_setup_riscv32,
    "riscv32-linux-gnu",
    0,
    1,
    94,
    "-march=rv32im",
    "-mabi=ilp32"
);
aio_setup_abi!(
    aio_setup_riscv64,
    "riscv64-linux-gnu",
    0,
    1,
    94,
    "-march=rv64im",
    "-mabi=lp64"
);
aio_setup_abi!(
    aio_setup_mips_o32_be,
    "mips-linux-gnu",
    4241,
    4242,
    4246,
    "-mabi=32",
    "-march=mips32r2",
    "-mno-abicalls",
    "-msoft-float",
    "-G0"
);
aio_setup_abi!(
    aio_setup_mips_o32_le,
    "mipsel-linux-gnu",
    4241,
    4242,
    4246,
    "-mabi=32",
    "-march=mips32r2",
    "-mno-abicalls",
    "-msoft-float",
    "-G0"
);
aio_setup_abi!(
    aio_setup_mips_n32_be,
    "mips64-linux-gnu",
    6200,
    6201,
    6205,
    "-mabi=n32",
    "-march=mips64r2",
    "-mno-abicalls",
    "-msoft-float",
    "-G0"
);
aio_setup_abi!(
    aio_setup_mips_n32_le,
    "mips64el-linux-gnu",
    6200,
    6201,
    6205,
    "-mabi=n32",
    "-march=mips64r2",
    "-mno-abicalls",
    "-msoft-float",
    "-G0"
);
aio_setup_abi!(
    aio_setup_mips_n64_be,
    "mips64-linux-gnu",
    5200,
    5201,
    5205,
    "-mabi=64",
    "-march=mips64r2",
    "-mno-abicalls",
    "-msoft-float",
    "-G0"
);
aio_setup_abi!(
    aio_setup_mips_n64_le,
    "mips64el-linux-gnu",
    5200,
    5201,
    5205,
    "-mabi=64",
    "-march=mips64r2",
    "-mno-abicalls",
    "-msoft-float",
    "-G0"
);
