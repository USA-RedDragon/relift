//! EE programs of ps2autotests lifted to C, built with the runtime's EE
//! layer and run headless: what they print through the IOP's fileio server
//! must equal what a console printed (the `.expected` files), byte for
//! byte.
//!
//! `cpu/ee_fpu/arithmetic.elf` (ISC, with its licence in `tests/data`) runs
//! always. `every_cpu_program_of_ps2autotests` runs every EE ELF of a
//! ps2autotests checkout named by `RELIFT_PS2AUTOTESTS` and prints a table;
//! it checks nothing without the variable.

use std::path::{Path, PathBuf};

use relift_ps2::program::{Elf, lift};

fn manifest() -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR"))
}

/// The runtime libraries the harness links, built once per test process.
fn runtime_libs() -> &'static [PathBuf] {
    static LIBS: std::sync::OnceLock<Vec<PathBuf>> = std::sync::OnceLock::new();
    LIBS.get_or_init(|| {
        let rt = manifest().join("../../../runtime");
        let build = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("ps2run-rtb");
        let libs: Vec<PathBuf> = ["librelift_ps2.a", "librelift_r5900.a", "librelift_core.a"]
            .iter()
            .map(|n| build.join(n))
            .collect();
        let mk = relift_proc::command("make")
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
        libs
    })
}

fn host_ldlibs() -> Vec<String> {
    let out = relift_proc::command("make")
        .arg("-s")
        .arg("-C")
        .arg(manifest().join("../../../runtime"))
        .arg("print-ldlibs")
        .output()
        .expect("runs make");
    String::from_utf8_lossy(&out.stdout)
        .split_whitespace()
        .map(str::to_owned)
        .collect()
}

/// The outcome of one program.
struct Run {
    /// What it printed to stdout.
    stdout: Vec<u8>,
    /// What it printed to stderr.
    stderr: String,
    /// Instructions that did not lift.
    failed: usize,
}

/// Lifts the ELF at `elf`, builds it with the harness under `name` and
/// runs it.
fn run(name: &str, elf: &Path) -> Run {
    let e = Elf::parse(&std::fs::read(elf).expect("reads the ELF")).expect("an EE ELF");
    let l = lift(&e);
    let tmp = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join(format!("ps2run-{name}"));
    std::fs::create_dir_all(&tmp).expect("makes the dir");
    for f in &l.output.files {
        relift_cache::write_if_changed(&tmp.join(&f.name), f.text.as_bytes()).expect("writes");
    }
    let rt = manifest().join("../../../runtime");
    let bin = tmp.join("ps2run");
    let mut cc = relift_proc::command("clang");
    cc.args([
        "-std=c11",
        "-O1",
        "-D_GNU_SOURCE",
        "-Wall",
        "-Wno-unused-label",
    ]);
    for d in [
        "core/include",
        "core",
        "cpus/r5900/include",
        "cpus/r5900",
        "guests/ps2",
        "guests/ps2/include",
    ] {
        cc.arg(format!("-I{}", rt.join(d).display()));
    }
    cc.arg(format!("-I{}", tmp.display()))
        .arg(manifest().join("tests/harness.c"));
    for f in l.output.files.iter().filter(|f| f.name.ends_with(".c")) {
        cc.arg(tmp.join(&f.name));
    }
    let libs = runtime_libs();
    cc.args(libs)
        .args(libs)
        .args(host_ldlibs())
        .args(["-lpthread", "-lm", "-ldl", "-o"])
        .arg(&bin);
    let out = cc.output().expect("runs clang");
    assert!(
        out.status.success(),
        "{name}: {}",
        String::from_utf8_lossy(&out.stderr)
    );
    let mut child = relift_proc::command(&bin)
        .arg(elf)
        .stdout(std::process::Stdio::piped())
        .stderr(std::process::Stdio::piped())
        .spawn()
        .expect("runs");
    let start = std::time::Instant::now();
    while child.try_wait().expect("waits").is_none() {
        if start.elapsed() > std::time::Duration::from_secs(60) {
            child.kill().expect("stops the harness after 60 s");
        }
        std::thread::sleep(std::time::Duration::from_millis(20));
    }
    let out = child.wait_with_output().expect("reads its output");
    Run {
        stdout: out.stdout,
        stderr: String::from_utf8_lossy(&out.stderr).into_owned(),
        failed: l.failed,
    }
}

#[test]
fn ee_fpu_arithmetic_prints_what_a_console_printed() {
    let r = run("arithmetic", &manifest().join("tests/data/arithmetic.elf"));
    let want = std::fs::read(
        manifest().join("../../../cpus/mips/tests/data/ps2autotests/ee_fpu/arithmetic.expected"),
    )
    .expect("reads the expected output");
    assert_eq!(r.failed, 0);
    assert!(
        r.stdout == want,
        "stdout differs from the console's ({} vs {} bytes); stderr: {}\n{}",
        r.stdout.len(),
        want.len(),
        r.stderr,
        String::from_utf8_lossy(&r.stdout)
    );
}

/// The first line where `got` and `want` differ, for the table.
fn first_difference(got: &[u8], want: &[u8]) -> String {
    let (g, w) = (String::from_utf8_lossy(got), String::from_utf8_lossy(want));
    let (gl, wl): (Vec<&str>, Vec<&str>) = (g.lines().collect(), w.lines().collect());
    let same = gl.iter().zip(&wl).filter(|(a, b)| a == b).count();
    match gl.iter().zip(&wl).position(|(a, b)| a != b) {
        Some(i) => format!(
            "{same} of {} lines equal; line {}: got {:?}, want {:?}",
            wl.len(),
            i + 1,
            gl[i],
            wl[i]
        ),
        None => format!(
            "{same} of {} lines equal; {} lines printed",
            wl.len(),
            gl.len()
        ),
    }
}

#[test]
fn every_cpu_program_of_ps2autotests() {
    let Some(dir) = std::env::var_os("RELIFT_PS2AUTOTESTS") else {
        eprintln!("skip: RELIFT_PS2AUTOTESTS not set; the ps2autotests table is not run");
        return;
    };
    let tests = PathBuf::from(dir).join("tests");
    let mut rows = Vec::new();
    for group in [
        "cpu/ee",
        "cpu/ee_fpu",
        "cpu/ee_simd",
        "cpu/vu0_macro",
        "cpu/ee_cop0",
        "memory/ee",
    ] {
        let mut elfs: Vec<PathBuf> = std::fs::read_dir(tests.join(group))
            .map(|d| d.filter_map(|e| e.ok().map(|e| e.path())).collect())
            .unwrap_or_default();
        elfs.retain(|p| p.extension().is_some_and(|x| x == "elf"));
        elfs.sort();
        for elf in elfs {
            let stem = elf.file_stem().and_then(|s| s.to_str()).unwrap_or("?");
            let name = format!("{}-{stem}", group.replace('/', "-"));
            let only = std::env::var("RELIFT_PS2_ONLY").unwrap_or_default();
            if !only.is_empty() && !only.split(',').any(|o| format!("{group}/{stem}") == o) {
                continue;
            }
            let want = std::fs::read(elf.with_extension("expected")).unwrap_or_default();
            let r = run(&name, &elf);
            let pass = r.stdout == want;
            let dir = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join(format!("ps2run-{name}"));
            relift_cache::write_if_changed(&dir.join("got.txt"), &r.stdout)
                .expect("writes got.txt");
            relift_cache::write_if_changed(&dir.join("stderr.txt"), r.stderr.as_bytes())
                .expect("writes stderr.txt");
            let why = if pass {
                String::new()
            } else {
                let stop = r
                    .stderr
                    .lines()
                    .find(|l| !l.trim().is_empty())
                    .unwrap_or("");
                format!("{}; {stop}", first_difference(&r.stdout, &want))
            };
            rows.push(format!(
                "| {group}/{stem} | {} | {} | {why} |",
                if pass { "pass" } else { "fail" },
                r.failed
            ));
        }
    }
    println!("| program | result | not lifted | first difference |\n|---|---|---|---|");
    for r in rows {
        println!("{r}");
    }
}
