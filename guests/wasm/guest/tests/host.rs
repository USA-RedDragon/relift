//! The C tests of the wasm-bindgen host runtime (`runtime/guests/wasm/tests`),
//! each built with its sources and run; every one prints `<name>: ok`.

#[path = "support/scratch.rs"]
mod support;

use std::path::{Path, PathBuf};

fn build(test: &str, sources: &[&str]) -> Option<(PathBuf, PathBuf)> {
    if !support::have_clang() {
        eprintln!("skipped: no clang");
        return None;
    }
    let runtime = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../../runtime");
    let rt = runtime.join("guests/wasm");
    let dir = support::scratch(&format!("wasm-host-{test}"));
    let exe = dir.join(test);
    let mut cmd = relift_proc::command("clang");
    cmd.args([
        "-std=gnu11",
        "-O1",
        "-g",
        "-Wall",
        "-Wextra",
        "-Werror",
        "-fsanitize=address,undefined",
    ]);
    cmd.arg(format!("-I{}", runtime.join("core/include").display()));
    cmd.arg(format!("-I{}", rt.display()));
    cmd.args(
        relift_wasm::NATIVE_RUNTIME_SOURCES
            .lines()
            .filter(|source| source.starts_with("core/"))
            .map(|source| runtime.join(source)),
    );
    cmd.arg(rt.join(format!("tests/test_{test}.c")));
    for s in sources {
        cmd.arg(rt.join(s));
    }
    if test == "window" {
        let flags = relift_proc::command("pkg-config")
            .args(["--cflags", "--libs", "sdl3"])
            .output()
            .expect("pkg-config runs");
        assert!(
            flags.status.success(),
            "{}",
            String::from_utf8_lossy(&flags.stderr)
        );
        cmd.args(String::from_utf8_lossy(&flags.stdout).split_whitespace());
    }
    cmd.args(["-lm", "-lpthread", "-o"]).arg(&exe);
    let out = cmd.output().expect("clang runs");
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    Some((dir, exe))
}

fn run(test: &str, sources: &[&str]) {
    let Some((dir, exe)) = build(test, sources) else {
        return;
    };
    let run = relift_proc::command(&exe).output().expect("runs");
    let text = String::from_utf8_lossy(&run.stdout);
    assert!(
        run.status.success() && text.contains(&format!("{test}: ok")),
        "{text}\n{}",
        String::from_utf8_lossy(&run.stderr)
    );
    let _ = std::fs::remove_dir_all(&dir);
}

#[test]
fn standalone_runtime_reports_a_stop_without_the_full_reporter() {
    let Some((dir, exe)) = build("stop", &[]) else {
        return;
    };
    let run = relift_proc::command(&exe)
        .env("RELIFT_REPORT_DIR", &dir)
        .output()
        .expect("runs");
    let reports: Vec<_> = std::fs::read_dir(&dir)
        .unwrap()
        .map(|entry| entry.unwrap().path())
        .filter(|path| path.extension().is_some_and(|ext| ext == "txt"))
        .map(|path| std::fs::read(path).unwrap())
        .collect();
    std::fs::remove_dir_all(&dir).unwrap();
    assert_eq!(run.status.code(), Some(70));
    assert_eq!(
        run.stderr,
        b"relift stop report 1\nkind: wasm host test\nsummary: standalone stop 42\nend of report\n"
    );
    assert_eq!(reports, [run.stderr]);
}

#[test]
fn values_objects_functions_and_promises() {
    run("value", &["value.c"]);
}

#[test]
fn the_event_loop_runs_timers_frames_and_messages() {
    run("loop", &["loop.c", "value.c"]);
}
#[test]
fn sdl_canvas_and_input() {
    if !relift_proc::command("pkg-config")
        .args(["--exists", "sdl3"])
        .status()
        .is_ok_and(|s| s.success())
    {
        return;
    }
    run("window", &["window.c", "value.c"]);
}
#[test]
fn workers_clone_messages_between_realms() {
    run("worker", &["worker.c", "loop.c", "value.c"]);
}
