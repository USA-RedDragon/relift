//! The setting `emit.fp-mxcsr-entry`: lifted code is compiled with
//! `-DRL_FP_MXCSR_ENTRY` and `program.c` turns the runtime's MXCSR mode on.
//! A program sets FPCR.FZ, squares 2^-70 (a denormal product) and prints
//! when the result flushed to zero, again after a system call, then clears
//! FZ and prints when the product is the denormal. With the setting on and
//! off the program prints the same, on x86-64 and arm64 hosts alike.
//! Skipped with a note when clang is not on `PATH`. A project of another
//! guest refuses the setting.

use std::path::{Path, PathBuf};

use relift_switch_formats::nso::{NsoSpec, build};

#[path = "tiny/seed.rs"]
mod seed;

const FLUSHED: &[u8] = b"flushed";
const STILL: &[u8] = b"still flushed";
const DENORMAL: &[u8] = b"denormal";

fn adr(rd: u32, off: i32) -> u32 {
    let imm = off as u32;
    0x1000_0000 | ((imm & 3) << 29) | (((imm >> 2) & 0x7ffff) << 5) | rd
}

fn movz(rd: u32, imm: u32) -> u32 {
    0xd280_0000 | (imm << 5) | rd
}

fn svc(imm: u32) -> u32 {
    0xd400_0001 | (imm << 5)
}

const MOVZ_X8_FZ: u32 = 0xd2a0_2008; // movz x8, #0x100, lsl #16: FPCR.FZ
const MSR_FPCR_X8: u32 = 0xd51b_4408;
const MSR_FPCR_XZR: u32 = 0xd51b_441f;
const LDR_S1_X9: u32 = 0xbd40_0121;
const FMUL_S0_S1_S1: u32 = 0x1e21_0820;
const FMOV_W2_S0: u32 = 0x1e26_0002;
const CBNZ_W2_16: u32 = 0x3500_0082;
const CBZ_W2_16: u32 = 0x3400_0082;

fn program() -> Vec<u8> {
    let code = [
        MOVZ_X8_FZ,
        MSR_FPCR_X8,
        adr(9, 0x1030 - 0x08),
        LDR_S1_X9,
        FMUL_S0_S1_S1,
        FMOV_W2_S0,
        CBNZ_W2_16,
        adr(0, 0x1000 - 0x1c),
        movz(1, FLUSHED.len() as u32),
        svc(0x27),
        FMUL_S0_S1_S1,
        FMOV_W2_S0,
        CBNZ_W2_16,
        adr(0, 0x1010 - 0x34),
        movz(1, STILL.len() as u32),
        svc(0x27),
        MSR_FPCR_XZR,
        FMUL_S0_S1_S1,
        FMOV_W2_S0,
        CBZ_W2_16,
        adr(0, 0x1020 - 0x50),
        movz(1, DENORMAL.len() as u32),
        svc(0x27),
        svc(0x07),
        0x1400_0000,
    ];
    code.iter().flat_map(|w| w.to_le_bytes()).collect()
}

fn rodata() -> Vec<u8> {
    let mut r = Vec::new();
    for (at, m) in [(0x00, FLUSHED), (0x10, STILL), (0x20, DENORMAL)] {
        r.resize(at, 0);
        r.extend_from_slice(m);
    }
    r.resize(0x30, 0);
    r.extend_from_slice(&0x1c80_0000u32.to_le_bytes()); // 2^-70
    r
}

fn scratch(name: &str) -> PathBuf {
    let d = Path::new(env!("CARGO_TARGET_TMPDIR")).join(name);
    let _ = std::fs::remove_dir_all(&d);
    std::fs::create_dir_all(&d).expect("the scratch dir is creatable");
    d
}

fn relift(dir: &Path, args: &[&str], env: &[(&str, &str)]) -> std::process::Output {
    let bin = Path::new(env!("CARGO_BIN_EXE_relift"));
    seed::seeded(dir, args, bin, || {
        relift_proc::command(bin)
            .args(args)
            .env_remove("RELIFT_JOBS")
            .env_remove("RELIFT_FP_EXACT")
            .env("RELIFT_LIBVPX_DIR", "off")
            .env("RELIFT_DAV1D_DIR", "off")
            .envs(env.iter().copied())
            .current_dir(dir)
            .output()
            .expect("the relift binary runs")
    })
}

/// Builds and runs the program with `emit.fp-mxcsr-entry` = `on`; gives
/// stdout, stderr, program.c and the dev build's ninja file.
fn build_and_run(name: &str, on: bool) -> (String, String, String, String) {
    let root = scratch(name);
    let exefs = root.join("dump/exefs");
    std::fs::create_dir_all(&exefs).expect("the dump dir is creatable");
    let nso = build(&NsoSpec {
        text: program(),
        rodata: rodata(),
        data: vec![0; 0x10],
        bss: 0x10,
        compress: true,
        ..NsoSpec::default()
    });
    relift_cache::write_if_changed(&exefs.join("main"), &nso).expect("main writes");
    let npdm = relift_switch_formats::npdm::build("mxcsr", 0x0100_0000_0000_1236, 0x10000, &[]);
    relift_cache::write_if_changed(&exefs.join("main.npdm"), &npdm).expect("npdm writes");
    let project = root.join("mxcsr");
    std::fs::create_dir_all(&project).expect("the project dir is creatable");
    let cache = root.join("cache").display().to_string();
    let out = relift(&project, &["--cache-dir", &cache, "import", "../dump"], &[]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let env = [(
        "RELIFT_EMIT_FP_MXCSR_ENTRY",
        if on { "true" } else { "false" },
    )];
    let out = relift(&project, &["--cache-dir", &cache, "-j", "4", "run"], &env);
    let stdout = String::from_utf8_lossy(&out.stdout).into_owned();
    let stderr = String::from_utf8_lossy(&out.stderr).into_owned();
    assert!(out.status.success(), "{stderr}");
    let host = root.join("cache/projects/mxcsr/build/host");
    let prog = std::fs::read_to_string(host.join("c/program.c")).expect("program.c is readable");
    let ninja = std::fs::read_to_string(host.join("dev/build.ninja")).unwrap_or_default();
    (stdout, stderr, prog, ninja)
}

const EXPECTED: &str = "flushed\nstill flushed\ndenormal\n";

#[test]
fn with_the_setting_fz_flushes_until_fpcr_clears_it() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let (stdout, stderr, prog, ninja) = build_and_run("e2e-mxcsr-on", true);
    assert!(prog.contains("rl_arm64_set_fp_mxcsr(2);"), "{prog}");
    assert!(ninja.contains("-DRL_FP_MXCSR_ENTRY"), "{ninja}");
    assert_eq!(stdout, EXPECTED, "{stderr}");
}

#[test]
fn without_the_setting_the_program_prints_the_same() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let (stdout, stderr, prog, ninja) = build_and_run("e2e-mxcsr-off", false);
    assert!(!prog.contains("rl_arm64_set_fp_mxcsr"), "{prog}");
    assert!(!ninja.contains("RL_FP_MXCSR_ENTRY"), "{ninja}");
    assert_eq!(stdout, EXPECTED, "{stderr}");
}

/// Builds the project in `dir`, whose `relift.toml` is `toml`, with the
/// setting on; gives the build's output.
fn build_with_the_setting(dir: &Path, toml: &str) -> std::process::Output {
    relift_cache::write_if_changed(&dir.join("relift.toml"), toml.as_bytes())
        .expect("relift.toml writes");
    let cache = dir.join("cache").display().to_string();
    relift(
        dir,
        &["--cache-dir", &cache, "build"],
        &[("RELIFT_EMIT_FP_MXCSR_ENTRY", "true")],
    )
}

#[test]
fn a_linux_project_refuses_the_setting() {
    let dir = scratch("e2e-mxcsr-linux");
    let out = build_with_the_setting(&dir, "[game]\nguest = \"linux\"\n");
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(!out.status.success(), "{stderr}");
    assert!(
        stderr.contains("emit.fp-mxcsr-entry is for Switch projects")
            && stderr.contains("Linux guest's system calls"),
        "{stderr}"
    );
}
