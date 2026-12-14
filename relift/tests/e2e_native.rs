//! `relift build --emit.exec both` of a Switch program writes `program_native.c` (the native patch table of its
//! modules), links it and still runs the program lifted; `--emit.exec native` stops the build saying why.
//! Skipped with a note when clang is not on `PATH`.

use std::path::{Path, PathBuf};

use relift_switch_formats::nso::{NsoSpec, build};

#[path = "tiny/seed.rs"]
mod seed;

const MSG: &[u8] = b"native hello";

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

const NOP: u32 = 0xd503_201f;

const SVC_WRITE: u32 = 0x27;
const SVC_EXIT: u32 = 0x07;

/// Prints MSG with one svc and exits with another.
fn program() -> Vec<u8> {
    [
        adr(0, 0x1000),
        movz(1, MSG.len() as u32),
        svc(SVC_WRITE),
        svc(SVC_EXIT),
        0x1400_0000,
        NOP,
    ]
    .iter()
    .flat_map(|w| w.to_le_bytes())
    .collect()
}

fn scratch(name: &str) -> PathBuf {
    let d = Path::new(env!("CARGO_TARGET_TMPDIR")).join(name);
    let _ = std::fs::remove_dir_all(&d);
    std::fs::create_dir_all(&d).expect("the scratch dir is creatable");
    d
}

fn relift(dir: &Path, args: &[&str]) -> std::process::Output {
    let bin = Path::new(env!("CARGO_BIN_EXE_relift"));
    seed::seeded(dir, args, bin, || {
        relift_proc::command(bin)
            .args(args)
            .env_remove("RELIFT_JOBS")
            .env("RELIFT_LIBVPX_DIR", "off")
            .env("RELIFT_DAV1D_DIR", "off")
            .current_dir(dir)
            .output()
            .expect("the relift binary runs")
    })
}

fn relift_env(dir: &Path, args: &[&str], env: &[(&str, &str)]) -> std::process::Output {
    let bin = Path::new(env!("CARGO_BIN_EXE_relift"));
    let mut c = relift_proc::command(bin);
    c.args(args)
        .env_remove("RELIFT_JOBS")
        .env("RELIFT_LIBVPX_DIR", "off")
        .env("RELIFT_DAV1D_DIR", "off")
        .current_dir(dir);
    for (k, v) in env {
        c.env(k, v);
    }
    c.output().expect("the relift binary runs")
}

/// Imports a one-module program into `root` and runs `relift <flags> -j 3 run`; gives the output and the cache.
fn run_with(name: &str, flags: &[&str]) -> (std::process::Output, PathBuf) {
    run_cmd(name, flags, &[], "run")
}

fn run_cmd(
    name: &str,
    flags: &[&str],
    env: &[(&str, &str)],
    cmd: &str,
) -> (std::process::Output, PathBuf) {
    run_setup(name, flags, env, cmd, &|_| {})
}

fn run_setup(
    name: &str,
    flags: &[&str],
    env: &[(&str, &str)],
    cmd: &str,
    setup: &dyn Fn(&Path),
) -> (std::process::Output, PathBuf) {
    let root = scratch(name);
    let exefs = root.join("dump/exefs");
    std::fs::create_dir_all(&exefs).expect("the dump dir is creatable");
    let nso = build(&NsoSpec {
        text: program(),
        rodata: MSG.to_vec(),
        data: vec![0; 0x10],
        bss: 0x10,
        compress: true,
        ..NsoSpec::default()
    });
    relift_cache::write_if_changed(&exefs.join("main"), &nso).expect("main writes");
    let npdm = relift_switch_formats::npdm::build("native", 0x0100_0000_0000_1236, 0x10000, &[]);
    relift_cache::write_if_changed(&exefs.join("main.npdm"), &npdm).expect("npdm writes");
    let project = root.join("native");
    std::fs::create_dir_all(&project).expect("the project dir is creatable");
    let cache = root.join("cache").display().to_string();
    let out = relift(&project, &["--cache-dir", &cache, "import", "../dump"]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    setup(&project);
    let mut args = vec!["--cache-dir", cache.as_str(), "-j", "3"];
    args.extend_from_slice(flags);
    args.push(cmd);
    for (k, v) in env {
        // SAFETY-free: the variable is only read by the child, through `relift`'s env below.
        let _ = (k, v);
    }
    let out = if env.is_empty() {
        relift(&project, &args)
    } else {
        relift_env(&project, &args, env)
    };
    (out, root.join("cache/projects/native/build/host/c"))
}

#[test]
fn exec_both_writes_and_links_the_native_table_and_still_runs_lifted() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let (out, c) = run_with("e2e-native-both", &["--emit.exec", "both"]);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{stderr}");
    assert_eq!(
        String::from_utf8_lossy(&out.stdout),
        "native hello\n",
        "{stderr}"
    );
    assert!(
        stderr.contains("native: main: 2 patched (2 svc), 0 outside"),
        "{stderr}"
    );
    assert!(stderr.contains("still runs lifted"), "{stderr}");
    let native =
        std::fs::read_to_string(c.join("program_native.c")).expect("program_native.c is written");
    assert!(native.contains("rl_program_native[] = {"), "{native}");
    assert!(native.contains("rl_program_native_count = 1u"), "{native}");
    assert!(native.contains(", 0x"), "a site row");
}

#[test]
fn the_default_build_writes_no_native_table() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let (out, c) = run_with("e2e-native-lifted", &[]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    assert!(!c.join("program_native.c").exists());
}

#[test]
fn exec_native_stops_the_build_and_says_it_is_not_built() {
    let (out, c) = run_with("e2e-native-only", &["--emit.exec", "native"]);
    assert!(!out.status.success());
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(
        stderr.contains("emit.exec = native") && stderr.contains("not built yet"),
        "{stderr}"
    );
    assert!(!c.join("program_native.c").exists());
}

#[test]
fn table_only_stops_after_analysis_with_the_native_report_and_no_lifted_c() {
    let (out, c) = run_cmd(
        "e2e-native-table-only",
        &["--emit.exec", "both"],
        &[("RELIFT_NATIVE_TABLE_ONLY", "1")],
        "build",
    );
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(
        !out.status.success(),
        "the build stops after the table: {stderr}"
    );
    assert!(
        stderr.contains("native: main: 2 patched (2 svc), 0 outside"),
        "{stderr}"
    );
    assert!(stderr.contains("table only"), "{stderr}");
    assert!(c.join("program_native.c").exists());
    assert!(!c.join("0_main").exists(), "no lifted shards are emitted");
}

#[test]
fn exec_both_refuses_bundled_mod_hooks_and_names_the_symbol() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let setup = |project: &Path| {
        std::fs::create_dir_all(project.join("mods")).expect("mods dir");
        relift_cache::write_if_changed(
            &project.join("mods/h.c"),
            b"#include <relift/mod.h>\n\nRL_HOOK_ENTRY(main, 0x0, RL_ARG(0, uint64_t, a)) {\n    a = 1;\n}\n",
        )
        .expect("mod source");
        let p = project.join("relift.toml");
        let mut t = std::fs::read_to_string(&p).unwrap_or_default();
        t.push_str("\n[[mods.bundled]]\nname = \"h\"\nsource = \"mods/h.c\"\n");
        relift_cache::write_if_changed(&p, t.as_bytes()).expect("relift.toml");
    };
    let (out, c) = run_setup(
        "e2e-native-hooks",
        &["--emit.exec", "both"],
        &[],
        "build",
        &setup,
    );
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(!out.status.success(), "{stderr}");
    assert!(
        stderr.contains("bundled-mod hooks are not supported natively yet")
            && stderr.contains("rl_hook_"),
        "{stderr}"
    );
    assert!(!c.join("program_native.c").exists());
}
