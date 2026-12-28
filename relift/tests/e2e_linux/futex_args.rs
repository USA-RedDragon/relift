#[test]
fn futex_argument_checks_match_linux() {
    let (Some(clang), Some(_)) = (
        relift_build::find_tool("clang"),
        relift_build::find_tool("ld.lld"),
    ) else {
        relift_build::skip_test("no clang with ld.lld on PATH");
        return;
    };
    let root = super::tiny::scratch("linux-futex-args");
    let fixture = root.join("futex-args.c");
    let image = root.join("futex-args");
    relift_cache::write_if_changed(&fixture, include_bytes!("futex-args.c")).unwrap();
    let out = relift_proc::command(clang)
        .args([
            "-O2",
            "-fno-pie",
            "-fno-stack-protector",
            "-fuse-ld=lld",
            "-nostdlib",
            "-static",
        ])
        .arg(&fixture)
        .arg("-o")
        .arg(&image)
        .output()
        .unwrap();
    assert!(out.status.success(), "fixture compile: {out:?}");
    let oracle = relift_proc::command(&image).output().unwrap();
    assert_eq!(oracle.status.code(), Some(0), "kernel oracle: {oracle:?}");
    let (exe, _) = super::built(
        &root.join("linux-futex-args"),
        &image,
        root.join("cache").to_str().unwrap(),
        (false, false, true),
        None,
    );
    let out = relift_proc::command(exe).output().unwrap();
    assert_eq!(out.status.code(), oracle.status.code(), "lifted: {out:?}");
    std::fs::remove_dir_all(root).unwrap();
}
