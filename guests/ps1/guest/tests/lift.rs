//! The clang-built test PS-EXE (`cpus/mips/tests/ps1exe`) lifted to C: the
//! files compile as C against the runtime headers, and twins are emitted
//! only where a computed jump or a load reaches them.

use std::path::PathBuf;
use std::process::Command;

use relift_ps1::program::{Exe, lift, twin_regs};

fn exe() -> Exe {
    let p = concat!(
        env!("CARGO_MANIFEST_DIR"),
        "/../../../cpus/mips/tests/ps1exe/t.exe"
    );
    Exe::parse(&std::fs::read(p).expect("reads t.exe")).expect("a PS-EXE")
}

#[test]
fn the_test_exe_lifts_with_every_instruction() {
    let e = exe();
    let l = lift(&e, true);
    assert_eq!(l.failed, 0, "{:?}", l.failures);
    assert!(l.plain > 20, "{} instructions", l.plain);
    assert!(l.functions >= 2);
    assert!(!l.output.files.is_empty());
}

/// Takes about two minutes: the unbounded lift has 300,000 instructions.
#[test]
#[ignore = "two minutes: lifts a twin of every word for every register"]
fn twins_only_where_a_load_or_a_computed_jump_reaches() {
    let e = exe();
    let bounded = lift(&e, true);
    let all = lift(&e, false);
    assert!(!twin_regs(&e).is_empty());
    assert!(bounded.twin < all.twin, "{} vs {}", bounded.twin, all.twin);
    assert!(bounded.c_bytes < all.c_bytes);
    let code = 4 * bounded.plain;
    eprintln!(
        "C bytes per guest byte (the prelude header not counted), over {code} bytes of lifted code: bounded twins {:.0} ({} instructions, {} of them twins); a twin of every word for every register {:.0} ({} instructions, {} twins)",
        bounded.c_bytes as f64 / code as f64,
        bounded.plain + bounded.twin,
        bounded.twin,
        all.c_bytes as f64 / code as f64,
        all.plain + all.twin,
        all.twin
    );
}

#[test]
fn the_emitted_c_passes_clang_syntax_only() {
    let e = exe();
    let l = lift(&e, true);
    let dir: PathBuf = std::env::var_os("RELIFT_PS1_C_OUT")
        .map(PathBuf::from)
        .unwrap_or_else(|| PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("ps1c"));
    std::fs::create_dir_all(&dir).expect("makes the output dir");
    for f in &l.output.files {
        std::fs::write(dir.join(&f.name), &f.text).expect("writes");
    }
    let rt = concat!(env!("CARGO_MANIFEST_DIR"), "/../../../runtime");
    for f in l.output.files.iter().filter(|f| f.name.ends_with(".c")) {
        let out = Command::new("clang")
            .args([
                "-std=c11",
                "-fsyntax-only",
                "-Wall",
                "-Werror",
                "-Wno-unused-label",
            ])
            .arg(format!("-I{rt}/core/include"))
            .arg(format!("-I{rt}/cpus/r3000a/include"))
            .arg(format!("-I{rt}/guests/ps1/run/include"))
            .arg(format!("-I{}", dir.display()))
            .arg(dir.join(&f.name))
            .output()
            .expect("runs clang");
        assert!(
            out.status.success(),
            "{}: {}",
            f.name,
            String::from_utf8_lossy(&out.stderr)
        );
    }
}

/// The test PS-EXE lifted to C, built with the runtime's libraries and run:
/// its stores report the list sum (23), the GTE SQR result (900) and the
/// marker 0xC0FFEE, through lifted code on the runtime, not the IR
/// interpreter.
#[test]
fn the_test_exe_runs_on_the_runtime_with_the_expected_results() {
    let e = exe();
    let l = lift(&e, true);
    let tmp = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("ps1run");
    std::fs::create_dir_all(&tmp).expect("makes the dir");
    for f in &l.output.files {
        std::fs::write(tmp.join(&f.name), &f.text).expect("writes");
    }
    let rt = PathBuf::from(concat!(env!("CARGO_MANIFEST_DIR"), "/../../../runtime"));
    let build = tmp.join("rtb");
    let libs: Vec<PathBuf> = [
        "librelift_core.a",
        "librelift_ps1_run.a",
        "librelift_ps1.a",
        "librelift_r3000a.a",
    ]
    .iter()
    .map(|n| build.join(n))
    .collect();
    let mk = Command::new("make")
        .arg("-C")
        .arg(&rt)
        .arg("-j8")
        .arg(format!("BUILD={}", build.display()))
        .args(&libs)
        .output()
        .expect("runs make");
    assert!(
        mk.status.success(),
        "{}",
        String::from_utf8_lossy(&mk.stderr)
    );
    let bin = tmp.join("ps1run");
    let mut cc = Command::new("clang");
    cc.args([
        "-std=c11",
        "-O1",
        "-D_GNU_SOURCE",
        "-Wall",
        "-Wno-unused-label",
    ])
    .arg(format!("-I{}", rt.join("core/include").display()))
    .arg(format!("-I{}", rt.join("core").display()))
    .arg(format!("-I{}", rt.join("cpus/r3000a/include").display()))
    .arg(format!("-I{}", rt.join("cpus/r3000a").display()))
    .arg(format!("-I{}", rt.join("guests/ps1").display()))
    .arg(format!("-I{}", rt.join("guests/ps1/run").display()))
    .arg(format!("-I{}", rt.join("guests/ps1/run/include").display()))
    .arg(format!("-I{}", tmp.display()))
    .arg(concat!(env!("CARGO_MANIFEST_DIR"), "/tests/harness.c"));
    for f in l.output.files.iter().filter(|f| f.name.ends_with(".c")) {
        cc.arg(tmp.join(&f.name));
    }
    cc.args(&libs)
        .args(&libs)
        .args(["-lpthread", "-lm", "-ldl", "-o"])
        .arg(&bin);
    let out = cc.output().expect("runs clang");
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let exe_path = concat!(
        env!("CARGO_MANIFEST_DIR"),
        "/../../../cpus/mips/tests/ps1exe/t.exe"
    );
    let run = Command::new("timeout")
        .arg("60")
        .arg(&bin)
        .arg(exe_path)
        .output()
        .expect("runs");
    let text = String::from_utf8_lossy(&run.stdout);
    assert!(
        text.contains("run: 23 900 0xC0FFEE"),
        "stdout {text} stderr {}",
        String::from_utf8_lossy(&run.stderr)
    );
}
