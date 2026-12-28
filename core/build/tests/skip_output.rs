use std::process::{Command, Output};

const MISSING: &str = "needs authored-missing-test-tool";

#[test]
fn skip_child() {
    if std::env::var_os("RELIFT_SKIP_TEST_CHILD").is_some() {
        relift_build::skip_test(MISSING);
    }
}

fn child(ci: bool, log: Option<&std::path::Path>) -> Output {
    let mut cmd = Command::new(std::env::current_exe().unwrap());
    cmd.args(["--exact", "skip_child"])
        .env("RELIFT_SKIP_TEST_CHILD", "1")
        .env_remove("RELIFT_SKIP_LOG")
        .env_remove("RUST_TEST_NOCAPTURE")
        .env_remove("RELIFT_CI");
    if ci {
        cmd.env("RELIFT_CI", "1");
    }
    if let Some(log) = log {
        cmd.env("RELIFT_SKIP_LOG", log);
    }
    cmd.output().unwrap()
}

#[test]
fn local_skip_is_visible_with_libtest_capture() {
    let output = child(false, None);
    assert!(output.status.success());
    assert!(String::from_utf8_lossy(&output.stderr).contains(MISSING));
}

#[test]
fn a_local_skip_is_also_recorded_in_the_requested_log() {
    let log = std::env::temp_dir().join(format!("relift-skip-log-{}", std::process::id()));
    let _ = std::fs::remove_file(&log);
    let output = child(false, Some(&log));
    let contents = std::fs::read_to_string(&log);
    let _ = std::fs::remove_file(&log);
    assert!(output.status.success());
    assert!(contents.unwrap().contains(MISSING));
}

#[test]
fn ci_missing_tool_fails_and_names_it() {
    let output = child(true, None);
    assert!(!output.status.success());
    let streams = [output.stderr, output.stdout].concat();
    assert!(String::from_utf8_lossy(&streams).contains(MISSING));
}
