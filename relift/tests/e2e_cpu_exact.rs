//! The host CPU a build is compiled for (`--cpu`) never changes what the
//! guest computes. The program of `tiny/cpuexact.c` runs AArch64 FP, SIMD,
//! crypto and integer instructions over special and random operands under
//! eight FPCR modes and prints a hash of every result and of the FPSR flags
//! each instruction set. It is built for this computer (`native`, with its
//! widest vectors), for `x86-64-v3` (AVX2 and FMA, the diagnostic copies'
//! baseline) and for plain `x86-64` (SSE2 only), and the three programs
//! must print the same lines byte for byte. Skipped with a note when neither
//! Zig nor clang is on `PATH`; x86-64 hosts only.

mod tiny;

use std::path::{Path, PathBuf};

/// Modes the program runs each operation under.
const MODES: usize = 8;

/// The program's operations (`OPS` in `cpuexact.c`).
const OPS: usize = 198;

fn tools() -> bool {
    if !cfg!(target_arch = "x86_64") {
        relift_build::skip_optional_test("needs an x86-64 host");
        return false;
    }
    if ["zig", "clang"]
        .iter()
        .all(|tool| relift_build::find_tool(tool).is_none())
    {
        relift_build::skip_test("no Zig or clang on PATH");
        return false;
    }
    true
}

/// Imports and builds the program for `cpu`; gives the build folder.
fn build(name: &str, cpu: &str) -> PathBuf {
    let root = tiny::scratch(name);
    let project = tiny::dump_cpuexact(&root);
    let cache = root.join("cache").display().to_string();
    let out = tiny::relift(&project, &["--cache-dir", &cache, "import", "../dump"]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let out = tiny::relift(
        &project,
        &["--cache-dir", &cache, "-j", "4", "build", "--cpu", cpu],
    );
    assert!(
        out.status.success(),
        "{cpu}: {}",
        String::from_utf8_lossy(&out.stderr)
    );
    root.join("cache/projects/tiny/build/host")
}

fn run(host: &Path) -> String {
    let out = relift_proc::command(host.join(format!("tiny{}", std::env::consts::EXE_SUFFIX)))
        .current_dir(host)
        .env("RELIFT_VIDEO", "headless")
        .env("RELIFT_AUDIO", "null")
        .output()
        .expect("the program runs");
    let stdout = String::from_utf8_lossy(&out.stdout).into_owned();
    assert!(
        out.status.success(),
        "{}: {}",
        host.display(),
        String::from_utf8_lossy(&out.stderr)
    );
    stdout
}

fn hash_of<'a>(out: &'a str, mode: usize, op: &str) -> &'a str {
    let key = format!("m{mode} {op} ");
    out.lines()
        .find_map(|l| l.strip_prefix(&key))
        .unwrap_or_else(|| panic!("no line {key}"))
}

#[test]
fn the_guest_computes_the_same_for_every_host_cpu() {
    if !tools() {
        return;
    }
    let cpus = [
        ("this-computer", "-march=native", "-mcpu=native"),
        ("x86-64-v3", "-march=x86-64-v3", "-mcpu=x86_64_v3"),
        ("x86-64", "-march=x86-64", "-mcpu=x86_64"),
    ];
    let hosts: Vec<PathBuf> = std::thread::scope(|s| {
        let jobs: Vec<_> = cpus
            .iter()
            .map(|(cpu, _, _)| s.spawn(move || build(&format!("cpu-exact-{cpu}"), cpu)))
            .collect();
        jobs.into_iter().map(|j| j.join().unwrap()).collect()
    });
    for (host, (cpu, clang_flag, zig_flag)) in hosts.iter().zip(cpus) {
        let ninja = std::fs::read_to_string(host.join("build.ninja")).unwrap();
        let cc = ninja.lines().find_map(|l| l.strip_prefix("cc = ")).unwrap();
        let zig = cc.ends_with(" cc") || cc.contains(" cc ");
        let expected = if zig { zig_flag } else { clang_flag };
        let mut count = 0;
        for (edge, flags) in ninja.lines().zip(ninja.lines().skip(1)) {
            if edge.starts_with("build obj/lifted/") && edge.contains(": cc ") {
                let cpu_flags: Vec<_> = flags
                    .split_ascii_whitespace()
                    .filter(|f| f.starts_with("-march=") || f.starts_with("-mcpu="))
                    .collect();
                assert_eq!(cpu_flags, [expected], "{cpu}: {edge}");
                count += 1;
            }
        }
        assert!(count > 0, "{cpu}: no lifted compile lines");
        if zig {
            let link = ninja
                .lines()
                .find_map(|l| l.strip_prefix("  libs = "))
                .unwrap();
            let cpu_flags: Vec<_> = link
                .split_ascii_whitespace()
                .filter(|f| f.starts_with("-march=") || f.starts_with("-mcpu="))
                .collect();
            assert_eq!(cpu_flags, [expected], "{cpu}: {cc} link arguments");
        }
    }
    let outs: Vec<String> = hosts.iter().map(|h| run(h)).collect();
    let base = &outs[0];
    assert_eq!(
        base.lines().count(),
        MODES * OPS + 1,
        "one line per mode and operation, then done:\n{base}"
    );
    assert_eq!(base.lines().last(), Some("done"));
    // The hashes see the mode: a rounding mode changes a sum's last bit,
    // flush-to-zero a denormal product, default NaN a NaN's payload.
    for (op, a, b) in [
        ("fadd_s", 0, 1),
        ("fdiv_d", 2, 3),
        ("fmul_s", 0, 4),
        ("vfadd_s", 0, 5),
        ("fmulx_d", 0, 4),
        ("frecpx_d", 0, 4),
    ] {
        assert_ne!(hash_of(base, a, op), hash_of(base, b, op), "{op} m{a} m{b}");
    }
    for (out, (cpu, _, _)) in outs.iter().zip(cpus).skip(1) {
        let differ: Vec<String> = base
            .lines()
            .zip(out.lines())
            .filter(|(a, b)| a != b)
            .map(|(a, b)| format!("{}: {a} | {cpu}: {b}", cpus[0].0))
            .collect();
        assert!(
            differ.is_empty() && base == out,
            "{} of {} lines differ between {} and {cpu}:\n{}",
            differ.len(),
            base.lines().count(),
            cpus[0].0,
            differ.join("\n")
        );
    }
}

#[test]
fn the_program_binary_is_what_its_source_builds_to() {
    match tiny::cpuexact_matches_source() {
        Some(same) => assert!(same, "run `sh relift/tests/tiny/cpuexact.sh`"),
        None => relift_build::skip_test("no zig on PATH"),
    }
}
