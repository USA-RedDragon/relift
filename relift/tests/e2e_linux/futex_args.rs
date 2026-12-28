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

fn check_static(name: &str, source: &[u8], arg: &str) {
    let (Some(clang), Some(_)) = (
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
    let out = relift_proc::command(clang)
        .args([
            "-O2",
            "-fno-pie",
            "-fno-stack-protector",
            "-fuse-ld=lld",
            "-nostdlib",
            "-static",
        ])
        .arg(arg)
        .arg(&fixture)
        .arg("-o")
        .arg(&image)
        .output()
        .unwrap();
    assert!(out.status.success(), "fixture compile: {out:?}");
    let oracle = relift_proc::command(&image).output().unwrap();
    assert_eq!(oracle.status.code(), Some(0), "kernel oracle: {oracle:?}");
    let (exe, _) = super::built(
        &root.join(name),
        &image,
        root.join("cache").to_str().unwrap(),
        (false, false, true),
        None,
    );
    let out = relift_proc::command(exe).output().unwrap();
    assert_eq!(out.status.code(), oracle.status.code(), "lifted: {out:?}");
    std::fs::remove_dir_all(root).unwrap();
}
