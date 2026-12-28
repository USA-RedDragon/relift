#[test]
fn eventfd_blocking_matches_linux() {
    check_static(
        "eventfd-block",
        include_bytes!("eventfd-block.c"),
        "-mno-sse",
    );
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
fn aio_ring_mapping_matches_linux() {
    check_static("aio-ring", include_bytes!("aio-ring.c"), "-mno-sse");
}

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
    let no_sse =
        matches!(arg, "-DMASKED" | "-DVECTOR" | "-DBLOCKING") || arg.starts_with("-DEVENT_VECTOR=");
    args.extend(no_sse.then_some("-mno-sse"));
    super::link_freestanding(&clang, &lld, &fixture, &image, &args, &[]);
    let oracle = relift_proc::command(&image).output().unwrap();
    assert_eq!(oracle.status.code(), Some(0), "kernel oracle: {oracle:?}");
    let (exe, _) = super::built(
        &root.join("project"),
        &image,
        root.join("cache").to_str().unwrap(),
        (false, false, true),
        None,
    );
    let out = relift_proc::command(exe).output().unwrap();
    assert_eq!(out.status.code(), oracle.status.code(), "lifted: {out:?}");
    std::fs::remove_dir_all(root).unwrap();
}
