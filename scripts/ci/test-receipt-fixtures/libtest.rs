use std::io::{self, Write};

#[test]
fn completes() {}

#[test]
#[should_panic(expected = "authored panic")]
fn expected_panic() {
    panic!("authored panic");
}

#[test]
fn captured_prerequisite() {
    if std::env::var_os("FIXTURE_OMIT").is_some() {
        eprintln!("skipped: captured_prerequisite: authored captured prerequisite unavailable");
    }
}

#[test]
#[ignore = "fixture unavailable"]
fn ignored_prerequisite() {}

#[test]
fn soft_prerequisite() {
    if std::env::var_os("FIXTURE_OMIT").is_some() {
        writeln!(
            io::stderr().lock(),
            "skipped: soft_prerequisite: fixture unavailable"
        )
        .unwrap();
    }
}

#[test]
fn exits_early() {
    if std::env::var_os("FIXTURE_EXIT").is_some() {
        std::process::exit(0);
    }
}

#[test]
fn unrelated_telemetry() {
    println!("test invented_telemetry ... ok");
    writeln!(io::stderr().lock(), "lookup skipped: no optional path").unwrap();
}
