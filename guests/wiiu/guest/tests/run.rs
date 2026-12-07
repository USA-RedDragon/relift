//! The first end-to-end program: `fixture/log.c`, built with devkitPPC and
//! wut into `fixture/log.rpx`, lifted to C, linked with the Wii U layer and
//! run headless on this host. Its OS log output is matched against the
//! output of the same C source built natively for the host with OSReport
//! as printf (`fixture/native`): the expected text comes from the compiler's
//! own run of the program, not from this repository's idea of it.

use std::path::PathBuf;
use std::sync::Mutex;

/// One `make` at a time: the tests share the runtime build folder.
static BUILD: Mutex<()> = Mutex::new(());

use relift_wiiu::program::{Program, lift};

const RPX: &[u8] = include_bytes!("fixture/log.rpx");

fn root() -> PathBuf {
    PathBuf::from(concat!(env!("CARGO_MANIFEST_DIR"), "/../../.."))
}

fn tmp(name: &str) -> PathBuf {
    let d = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join(name);
    std::fs::create_dir_all(&d).expect("makes the dir");
    d
}

fn run(cmd: &mut std::process::Command) -> String {
    let out = cmd.output().expect("runs");
    assert!(
        out.status.success(),
        "{cmd:?}\n{}{}",
        String::from_utf8_lossy(&out.stdout),
        String::from_utf8_lossy(&out.stderr)
    );
    String::from_utf8_lossy(&out.stdout).into_owned()
}

/// What the program prints when compiled for the host.
fn native_output() -> String {
    let dir = tmp("wiiu-native");
    let fx = concat!(env!("CARGO_MANIFEST_DIR"), "/tests/fixture");
    let bin = dir.join("log-native");
    run(relift_proc::command("clang")
        .args(["-std=gnu11", "-O1", "-w"])
        .arg(format!("-I{fx}/native"))
        .arg(format!("{fx}/log.c"))
        .arg("-o")
        .arg(&bin));
    run(&mut relift_proc::command(&bin))
}

#[test]
fn the_rpx_lifts_with_every_instruction() {
    let p = Program::load(RPX).expect("loads");
    let l = lift(&p);
    assert!(l.failed.is_empty(), "{:?}", l.failed);
    assert!(l.functions > 100, "{} functions", l.functions);
    assert_eq!(l.data_entries, 0);
}

/// Lifts `rpx`, links it with the runtime and runs it; what it prints.
fn run_rpx(name: &str, rpx: &[u8]) -> String {
    let p = Program::load(rpx).expect("loads");
    let l = lift(&p);
    assert!(l.failed.is_empty(), "{:?}", l.failed);
    let dir = tmp(&format!("wiiu-run-{name}"));
    for f in &l.output.files {
        relift_cache::write_if_changed(&dir.join(&f.name), f.text.as_bytes()).expect("writes");
    }
    relift_cache::write_if_changed(&dir.join(format!("{name}.rlwu")), &p.to_image())
        .expect("writes the image");
    let rt = root().join("runtime");
    let _one_build = BUILD
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    let build = tmp("wiiu-rtb");
    let libs: Vec<PathBuf> = ["librelift_core.a", "librelift_ppc.a", "librelift_wiiu.a"]
        .iter()
        .map(|n| build.join(n))
        .collect();
    run(relift_proc::command("make")
        .arg("-C")
        .arg(&rt)
        .arg("-j8")
        .arg(format!("BUILD={}", build.display()))
        .args(&libs));
    let ldlibs = run(relift_proc::command("make")
        .arg("-s")
        .arg("-C")
        .arg(&rt)
        .arg("print-ldlibs"));
    let bin = dir.join("wiiu-run");
    let mut cc = relift_proc::command("clang");
    cc.args([
        "-std=c11",
        "-O1",
        "-D_GNU_SOURCE",
        "-Wall",
        "-Wno-unused-label",
    ])
    .arg(format!("-I{}", rt.join("core/include").display()))
    .arg(format!("-I{}", rt.join("core").display()))
    .arg(format!("-I{}", rt.join("cpus/ppc/include").display()))
    .arg(format!("-I{}", rt.join("cpus/ppc").display()))
    .arg(format!("-I{}", rt.join("guests/wiiu").display()))
    .arg(format!("-I{}", dir.display()))
    .arg(concat!(env!("CARGO_MANIFEST_DIR"), "/tests/harness.c"));
    for f in l.output.files.iter().filter(|f| f.name.ends_with(".c")) {
        cc.arg(dir.join(&f.name));
    }
    cc.args(&libs)
        .args(&libs)
        .args(ldlibs.split_whitespace())
        .args(["-lpthread", "-lm", "-ldl", "-o"])
        .arg(&bin);
    run(&mut cc);
    run(relift_proc::command(&bin).arg(dir.join(format!("{name}.rlwu"))))
}

#[test]
fn the_log_program_prints_what_it_prints_natively() {
    let want = native_output();
    assert!(want.starts_with("hello relift\n"), "{want}");
    assert_eq!(run_rpx("log", RPX), want);
}

/// What Cemu and decaf-emu print for the program: `fixture/expected/NAME.txt`
/// holds their OSReport lines, taken from the oracle logs by
/// `check/oracle/wiiu/compare.sh`, which fails when the two disagree.
fn expected(name: &str) -> String {
    let path = format!(
        "{}/tests/fixture/expected/{name}.txt",
        env!("CARGO_MANIFEST_DIR")
    );
    std::fs::read_to_string(&path).unwrap_or_else(|e| panic!("{path}: {e}"))
}

macro_rules! oracle_program {
    ($test:ident, $name:literal) => {
        #[test]
        fn $test() {
            let got = run_rpx($name, include_bytes!(concat!("fixture/", $name, ".rpx")));
            assert_eq!(got, expected($name));
        }
    };
}

oracle_program!(
    threads_on_three_cores_print_what_the_oracles_print,
    "threads"
);
oracle_program!(thread_specific_values_are_per_thread, "tls");
oracle_program!(osdynload_gives_system_exports, "dynload");
oracle_program!(osdynload_of_a_missing_module_fails_like_cemu, "dynload_err");
oracle_program!(lswx_and_stswx_run_in_a_lifted_program, "strx");
