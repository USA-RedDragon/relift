//! End to end for the Java ME guest: the fixture MIDlet suite of
//! `guests/java/stage/tests/fixtures` (our own MIDlet, built by its
//! `build.sh`) imported by its JAD, built through the `relift` CLI with
//! every method lifted, then run under a 1 GiB address-space cap: stdout
//! must equal `expected.out` (the MIDlet's constructor, `startApp`, a
//! JAD-only attribute through `getAppProperty`, a thread it joins, and
//! nothing after `notifyDestroyed`). A JAR without `MIDlet-1` is refused at
//! import. Skipped with a note when clang is not on `PATH`.

mod tiny;

use std::path::PathBuf;

fn fixtures() -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../guests/java/stage/tests/fixtures")
}

#[test]
fn the_fixture_midlet_imports_builds_and_runs_through_the_cli() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("e2e-java");
    let project = root.join("sample");
    std::fs::create_dir_all(&project).expect("the project dir is creatable");
    let cache = root.join("cache").display().to_string();
    let jad = fixtures().join("hello.jad").display().to_string();
    let out = tiny::relift(&project, &["--cache-dir", &cache, "import", &jad]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let toml = std::fs::read_to_string(project.join("relift.toml")).expect("relift.toml");
    assert!(toml.contains("guest = \"java\""), "{toml}");
    assert!(toml.contains("midlet = \"fx.hello.Hello\""), "{toml}");
    let out = tiny::relift(&project, &["--cache-dir", &cache, "-j", "4", "build"]);
    let stderr = String::from_utf8_lossy(&out.stderr).into_owned();
    assert!(out.status.success(), "{stderr}");
    assert!(stderr.contains("0 interpreted"), "{stderr}");
    let exe = root.join("cache/projects/sample/build/host/sample");
    let run = relift_proc::command("prlimit")
        .arg("--as=1073741824")
        .arg("timeout")
        .arg("60")
        .arg(&exe)
        .output()
        .expect("the program runs");
    let stdout = String::from_utf8_lossy(&run.stdout).into_owned();
    assert!(
        run.status.success(),
        "{stdout}\n{}",
        String::from_utf8_lossy(&run.stderr)
    );
    let want = std::fs::read_to_string(fixtures().join("expected.out")).expect("expected.out");
    assert_eq!(stdout, want);
    let _ = std::fs::remove_dir_all(&root);
}

#[test]
fn a_jar_without_a_midlet_is_refused_at_import() {
    let root = tiny::scratch("e2e-java-plain");
    let project = root.join("sample");
    std::fs::create_dir_all(&project).expect("the project dir is creatable");
    let jar = root.join("plain.jar");
    let bytes = std::fs::read(fixtures().join("../../../formats/tests/fixtures/ops-v45.jar"))
        .expect("the JAR is readable");
    relift_cache::write_if_changed(&jar, &bytes).expect("the JAR is copied");
    let cache = root.join("cache").display().to_string();
    let jar = jar.display().to_string();
    let out = tiny::relift(&project, &["--cache-dir", &cache, "import", &jar]);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(!out.status.success(), "{stderr}");
    assert!(stderr.contains("not a MIDlet suite"), "{stderr}");
    assert!(!project.join("relift.toml").exists());
    let _ = std::fs::remove_dir_all(&root);
}
