const WORKFLOW: &str = include_str!("../../../.github/workflows/keyguard.yaml");
const SCAN: &str = concat!(
    "RELIFT_KEYGUARD_ARTIFACT=\"$PWD/target/debug/relift\" ",
    "cargo test --locked --release -p relift-keyguard --test distribution",
);

fn has_cli_scan(workflow: &str) -> bool {
    let step = [
        "if: matrix.component == 'cli'",
        "run: |",
        "cargo build --locked -p relift --bin relift",
        SCAN,
    ];
    workflow
        .lines()
        .map(str::trim)
        .collect::<Vec<_>>()
        .windows(step.len())
        .any(|lines| lines == step)
}

#[test]
fn ci_checks_the_built_cli() {
    assert!(has_cli_scan(WORKFLOW));
}

#[test]
fn a_commented_scan_does_not_count() {
    assert!(!has_cli_scan(&WORKFLOW.replace(SCAN, &format!("# {SCAN}"))));
}

#[test]
fn scan_distribution_artifact() {
    let scratch = tempfile::tempdir().expect("private keyguard fixture directory");
    let artifact = std::env::var_os("RELIFT_KEYGUARD_ARTIFACT").map_or_else(
        || {
            let path = scratch.path().join("distribution.bin");
            relift_cache::write_if_changed(&path, b"synthetic distribution fixture")
                .expect("write keyguard fixture");
            path
        },
        std::path::PathBuf::from,
    );
    let output = relift_proc::command(env!("CARGO_BIN_EXE_relift-keyguard"))
        .arg(artifact)
        .output()
        .expect("run the Cargo-built relift-keyguard");
    assert!(
        output.status.success(),
        "{}",
        String::from_utf8_lossy(&output.stderr),
    );
    assert!(String::from_utf8_lossy(&output.stdout).contains("MB scanned"));
}
