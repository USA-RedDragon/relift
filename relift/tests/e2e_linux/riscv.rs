#[test]
fn rv64_integer_program_starts_and_issues_syscalls() {
    check_program(
        64,
        "start",
        include_str!("riscv_start.S"),
        b"riscv linux\n",
        7,
    );
}

#[test]
fn rv32_integer_program_starts_and_issues_syscalls() {
    check_program(
        32,
        "start",
        include_str!("riscv_start.S"),
        b"riscv linux\n",
        7,
    );
}

#[test]
fn rv64_stat_syscalls_write_the_generic_64_bit_layout() {
    check_program(64, "stat", include_str!("riscv_stat.S"), b"riscv stat\n", 8);
}

#[test]
fn rv64_signal_frame_restores_the_modified_user_context() {
    check_program(
        64,
        "signal",
        include_str!("riscv_signal.S"),
        b"riscv signal\n",
        9,
    );
}

#[test]
fn rv64_clone_preserves_parent_tls_and_installs_child_tls() {
    check_program(64, "tls", include_str!("riscv_tls.S"), b"riscv tls\n", 10);
}

#[test]
fn rv32_signal_frame_restores_the_modified_user_context() {
    check_program(
        32,
        "signal",
        include_str!("riscv_signal.S"),
        b"riscv signal\n",
        9,
    );
}

#[test]
fn rv32_clone_preserves_parent_tls_and_installs_child_tls() {
    check_program(32, "tls", include_str!("riscv_tls.S"), b"riscv tls\n", 10);
}

#[test]
fn rv64_scheduler_queries_and_yield_match_linux() {
    check_program(
        64,
        "sched",
        include_str!("riscv_sched.S"),
        b"riscv sched\n",
        12,
    );
}

#[test]
fn rv32_scheduler_queries_and_yield_match_linux() {
    check_program(
        32,
        "sched",
        include_str!("riscv_sched.S"),
        b"riscv sched\n",
        12,
    );
}

#[test]
fn rv64_process_and_credential_queries_match_linux() {
    check_program(64, "ids", include_str!("riscv_ids.S"), b"riscv ids\n", 13);
}

#[test]
fn rv32_process_and_credential_queries_match_linux() {
    check_program(32, "ids", include_str!("riscv_ids.S"), b"riscv ids\n", 13);
}

#[test]
fn rv64_blocked_signal_can_be_consumed_by_timed_wait() {
    check_program(
        64,
        "sigwait",
        include_str!("riscv_sigwait.S"),
        b"riscv sigwait\n",
        14,
    );
}

#[test]
fn rv32_blocked_signal_can_be_consumed_by_time64_wait() {
    check_program(
        32,
        "sigwait",
        include_str!("riscv_sigwait.S"),
        b"riscv sigwait\n",
        14,
    );
}

#[test]
fn rv64_seccomp_filter_sees_its_own_audit_arch() {
    check_program(
        64,
        "seccomp",
        include_str!("riscv_seccomp.S"),
        b"riscv seccomp\n",
        16,
    );
}

#[test]
fn rv32_seccomp_filter_sees_its_own_audit_arch() {
    check_program(
        32,
        "seccomp",
        include_str!("riscv_seccomp.S"),
        b"riscv seccomp\n",
        16,
    );
}

#[test]
fn rv32_statx_writes_the_fixed_width_layout() {
    check_program(
        32,
        "statx",
        include_str!("riscv32_statx.S"),
        b"riscv statx\n",
        11,
    );
}

#[test]
fn rv32_uses_shared_basic_file_descriptors() {
    check_basic_file_descriptors(32);
}

#[test]
fn rv64_uses_shared_basic_file_descriptors() {
    check_basic_file_descriptors(64);
}

#[test]
fn rv32_uses_shared_numa_policy() {
    check_numa_policy(32);
}

#[test]
fn rv64_uses_shared_numa_policy() {
    check_numa_policy(64);
}

#[test]
fn rv32_uses_shared_socket_calls() {
    check_socket_calls(32);
}

#[test]
fn rv64_uses_shared_socket_calls() {
    check_socket_calls(64);
}

fn check_socket_calls(xlen: u8) {
    check_source(
        xlen,
        "socket-calls",
        ("c", include_str!("riscv_socket.c")),
        b"",
        0,
    );
}

#[test]
fn rv32_uses_shared_scheduler_priority_bounds() {
    check_scheduler_priority_bounds(32);
}

#[test]
fn rv64_uses_shared_scheduler_priority_bounds() {
    check_scheduler_priority_bounds(64);
}

fn check_scheduler_priority_bounds(xlen: u8) {
    check_source(
        xlen,
        "sched-priority",
        ("c", include_str!("sched_priority.c")),
        b"",
        0,
    );
}

#[test]
fn rv32_uses_shared_process_ids() {
    check_process_ids(32);
}

#[test]
fn rv64_uses_shared_process_ids() {
    check_process_ids(64);
}

fn check_process_ids(xlen: u8) {
    check_source(
        xlen,
        "process-ids",
        ("c", include_str!("process_ids.c")),
        b"",
        0,
    );
}

#[test]
fn rv32_uses_shared_path_modes() {
    check_path_modes(32);
}

#[test]
fn rv64_uses_shared_path_modes() {
    check_path_modes(64);
}

fn check_path_modes(xlen: u8) {
    check_source(
        xlen,
        "path-modes",
        ("c", include_str!("path_modes.c")),
        b"",
        0,
    );
}

#[test]
fn rv32_uses_shared_fd_events() {
    check_fd_events(32);
}

#[test]
fn rv64_uses_shared_fd_events() {
    check_fd_events(64);
}

fn check_fd_events(xlen: u8) {
    check_source(
        xlen,
        "fd-events",
        ("c", include_str!("fd_events.c")),
        b"",
        0,
    );
}

#[test]
fn rv32_uses_shared_fs_records() {
    check_fs_records(32);
}

#[test]
fn rv64_uses_shared_fs_records() {
    check_fs_records(64);
}

fn check_fs_records(xlen: u8) {
    check_source(
        xlen,
        "fs-records",
        ("c", include_str!("fs_records.c")),
        b"",
        0,
    );
}

#[test]
fn rv32_uses_shared_file_io() {
    check_file_io(32);
}

#[test]
fn rv64_uses_shared_file_io() {
    check_file_io(64);
}

fn check_file_io(xlen: u8) {
    check_source(xlen, "file-io", ("c", include_str!("file_io.c")), b"", 0);
}

#[test]
fn rv32_uses_shared_process_settings() {
    check_process_settings(32);
}

#[test]
fn rv64_uses_shared_process_settings() {
    check_process_settings(64);
}

fn check_process_settings(xlen: u8) {
    check_source(
        xlen,
        "process-settings",
        ("c", include_str!("process_settings.c")),
        b"",
        0,
    );
}

#[test]
fn rv32_uses_shared_process_lifecycle() {
    check_process_lifecycle(32);
}

#[test]
fn rv64_uses_shared_process_lifecycle() {
    check_process_lifecycle(64);
}

fn check_process_lifecycle(xlen: u8) {
    check_source(
        xlen,
        "process-lifecycle",
        ("c", include_str!("process_lifecycle.c")),
        b"",
        0,
    );
}

#[test]
fn rv32_uses_shared_signal_queue() {
    check_signal_queue(32);
}

#[test]
fn rv64_uses_shared_signal_queue() {
    check_signal_queue(64);
}

fn check_signal_queue(xlen: u8) {
    check_source(
        xlen,
        "signal-queue",
        ("c", include_str!("signal_queue.c")),
        b"",
        0,
    );
}

#[test]
fn rv32_uses_shared_memory_maps() {
    check_memory_maps(32);
}

#[test]
fn rv64_uses_shared_memory_maps() {
    check_memory_maps(64);
}

fn check_memory_maps(xlen: u8) {
    check_source(
        xlen,
        "memory-maps",
        ("c", include_str!("memory_maps.c")),
        b"",
        0,
    );
}

fn check_numa_policy(xlen: u8) {
    check_source(
        xlen,
        "numa-policy",
        ("c", include_str!("numa_policy.c")),
        b"",
        0,
    );
}

fn check_basic_file_descriptors(xlen: u8) {
    check_source(
        xlen,
        "basic-fd",
        ("c", include_str!("riscv_basic_fd.c")),
        b"",
        0,
    );
}

fn check_program(xlen: u8, name: &str, assembly: &str, stdout: &[u8], status: i32) {
    check_source(xlen, name, ("S", assembly), stdout, status);
}

#[test]
fn rv32_unmaps_rounded_ranges_and_preserves_positioned_io() {
    check_unmap_and_positioned_io(32);
}

#[test]
fn rv64_unmaps_rounded_ranges_and_preserves_positioned_io() {
    check_unmap_and_positioned_io(64);
}

fn check_unmap_and_positioned_io(xlen: u8) {
    check_source(
        xlen,
        "unmap-and-positioned-io",
        ("c", include_str!("munmap_ranges.c")),
        b"",
        0,
    );
}

fn check_source(xlen: u8, name: &str, (ext, text): (&str, &str), stdout: &[u8], status: i32) {
    let (Some(clang), Some(lld)) = (
        relift_build::find_tool("clang"),
        relift_build::find_tool("ld.lld"),
    ) else {
        relift_build::skip_test("no clang with ld.lld on PATH");
        return;
    };
    let root = super::tiny::scratch(&format!("rv{xlen}-{name}"));
    let source = root.join(format!("start.{ext}"));
    let image = root.join("start");
    relift_cache::write_if_changed(&source, text.as_bytes()).unwrap();
    if cfg!(target_arch = "x86_64") && ext == "c" {
        let native = root.join("native");
        super::link_freestanding(&clang, &lld, &source, &native, &[], &[]);
        let oracle_dir = root.join("oracle");
        std::fs::create_dir(&oracle_dir).unwrap();
        let aio = (name == "basic-fd").then(|| super::aio_oracle_lock(name));
        let out = relift_proc::command(native)
            .current_dir(&oracle_dir)
            .output()
            .unwrap();
        drop(aio);
        if name == "numa-policy" && out.status.code() == Some(169) {
            eprintln!("native NUMA calls unavailable");
        } else {
            assert_eq!(out.status.code(), Some(status), "native: {out:?}");
        }
        assert_eq!(out.stdout, stdout, "native: {out:?}");
        if name == "basic-fd" {
            std::fs::remove_file(oracle_dir.join("basic-fd-fixture")).unwrap();
        }
    }
    let (target, march, abi) = if xlen == 64 {
        ("--target=riscv64-linux-gnu", "-march=rv64im", "-mabi=lp64")
    } else {
        ("--target=riscv32-linux-gnu", "-march=rv32im", "-mabi=ilp32")
    };
    super::link_freestanding(
        &clang,
        &lld,
        &source,
        &image,
        &[target, march, abi],
        &["--no-relax"],
    );
    if !matches!(
        name,
        "seccomp"
            | "basic-fd"
            | "numa-policy"
            | "socket-calls"
            | "process-ids"
            | "path-modes"
            | "fd-events"
            | "unmap-and-positioned-io"
            | "fs-records"
            | "file-io"
            | "process-settings"
            | "process-lifecycle"
            | "signal-queue"
            | "memory-maps"
    ) {
        if let Some(qemu) = relift_build::find_tool(&format!("qemu-riscv{xlen}")) {
            let oracle = relift_proc::command(qemu)
                .current_dir(&root)
                .arg(&image)
                .output()
                .unwrap();
            assert_eq!(oracle.stdout, stdout, "{oracle:?}");
            assert_eq!(oracle.status.code(), Some(status), "{oracle:?}");
        } else {
            assert!(std::env::var_os("RELIFT_TEST_RISCV_REQUIRE_QEMU").is_none());
        }
    }
    let (exe, _) = super::built(
        &root.join("rv64"),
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
    assert_eq!(out.status.code(), Some(status), "{out:?}");
    std::fs::remove_dir_all(root).unwrap();
}
