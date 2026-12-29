use std::path::{Path, PathBuf};
use std::process::Output;

pub const FIXTURE_DIR_ENV: &str = "RELIFT_LIBRARY_FIXTURE_DIR";

pub fn script(name: &str) -> PathBuf {
    let root = std::env::var_os(FIXTURE_DIR_ENV).map_or_else(
        || Path::new(env!("CARGO_MANIFEST_DIR")).join("../guests/linux/guest/library"),
        PathBuf::from,
    );
    assert!(root.is_absolute(), "{FIXTURE_DIR_ENV} must be absolute");
    root.join(name)
}

pub fn assert_success(path: &Path, output: &Output) {
    assert!(
        output.status.success(),
        "fixture {} failed ({}):\nstdout:\n{}\nstderr:\n{}",
        path.display(),
        output.status,
        String::from_utf8_lossy(&output.stdout),
        String::from_utf8_lossy(&output.stderr),
    );
}

#[test]
fn library_scripts_resolve_from_the_workspace_root() {
    for name in ["check.sh", "native.py"] {
        let path = script(name);
        assert!(path.is_file(), "fixture does not resolve: {path:?}");
        assert!(path.is_absolute());
    }
}

#[cfg(unix)]
#[test]
#[should_panic(expected = "authored child failure details")]
fn library_fixture_failure_prints_child_stderr() {
    let output = relift_proc::command("sh")
        .args([
            "-c",
            "printf 'authored child failure details\\n' >&2; exit 7",
        ])
        .output()
        .unwrap();
    assert_eq!(output.status.code(), Some(7));
    assert_success(&script("check.sh"), &output);
}
