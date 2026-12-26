//! A clang-built ppc64 test program (`tests/prog`, freestanding, no libc)
//! wrapped as a XEX by `relift_xbox360::wrap`, lifted to C ahead of time,
//! built with the runtime's Xbox 360 layer and run: its output, every line
//! through the xboxkrnl.exe DbgPrint thunk, must equal what the same program
//! built as a Linux ELF prints under qemu-ppc64 (`tests/prog/expected.txt`).
//! Nothing is interpreted: the run must end with no dispatch miss, which the
//! harness reports, and a miss would stop the run with a named report.

use std::path::{Path, PathBuf};

use relift_xbox360::program::{Program, lift};
use relift_xbox360::wrap::wrap_elf;
use relift_xbox360_formats::synth::ImportSpec;

const ELF: &[u8] = include_bytes!("prog/hello-xex.elf");
const EXPECTED: &str = include_str!("prog/expected.txt");
/// The address space the run may use: the 4 GiB guest reservation and its
/// tables, with room; the measured run peaks at 3 MB resident.
const RUN_AS_LIMIT: u64 = 16_000_000_000;

fn manifest() -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR"))
}

fn tmp(name: &str) -> PathBuf {
    let d = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join(name);
    std::fs::create_dir_all(&d).expect("makes the dir");
    d
}

fn program() -> Program {
    let w = wrap_elf(ELF, &[("DbgPrint", ImportSpec::thunk("xboxkrnl.exe", 3))]).expect("wraps");
    let mut p = Program::load(&w.xex).expect("a decrypted XEX");
    p.toc = w.toc;
    p
}

fn runtime_libs() -> Vec<PathBuf> {
    let rt = manifest().join("../../../runtime");
    let build = tmp("xbox360run-rtb");
    let libs: Vec<PathBuf> = ["librelift_xbox360.a", "librelift_ppc.a", "librelift_core.a"]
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

fn clang(rt: &Path) -> std::process::Command {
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
        "cpus/ppc/include",
        "cpus/ppc",
        "guests/xbox360",
    ] {
        cc.arg(format!("-I{}", rt.join(d).display()));
    }
    cc
}

fn build(dir: &Path, p: &Program) -> PathBuf {
    let l = lift(p);
    assert_eq!(l.failed, [], "every instruction lifts");
    assert_eq!(l.unresolved, [], "every computed jump is resolved");
    assert_eq!(l.outside, [], "every function keeps to its .pdata bounds");
    let rt = manifest().join("../../../runtime");
    let mut objs = Vec::new();
    for f in &l.output.files {
        relift_cache::write_if_changed(&dir.join(&f.name), f.text.as_bytes()).expect("writes");
    }
    for f in l.output.files.iter().filter(|f| f.name.ends_with(".c")) {
        let src = dir.join(&f.name);
        let obj = src.with_extension("o");
        let out = clang(&rt)
            .arg(format!("-I{}", dir.display()))
            .arg("-c")
            .arg(&src)
            .arg("-o")
            .arg(&obj)
            .output()
            .expect("runs clang");
        assert!(
            out.status.success(),
            "{}: {}",
            src.display(),
            String::from_utf8_lossy(&out.stderr)
        );
        objs.push(obj);
    }
    let bin = dir.join("xbox360run");
    let libs = runtime_libs();
    let out = clang(&rt)
        .arg(manifest().join("tests/harness.c"))
        .args(&objs)
        .args(&libs)
        .args(&libs)
        .args(host_ldlibs())
        .args(["-lpthread", "-lm", "-ldl", "-o"])
        .arg(&bin)
        .output()
        .expect("runs clang");
    assert!(
        out.status.success(),
        "link: {}",
        String::from_utf8_lossy(&out.stderr)
    );
    bin
}

#[test]
fn the_wrapped_program_loads_with_its_thunk_pdata_and_helpers() {
    let p = program();
    assert_eq!(p.image.base, 0x8200_0000);
    let dbg: Vec<_> = p
        .image
        .imports
        .iter()
        .map(|i| (i.library.as_str(), i.ordinal, i.kind))
        .collect();
    assert_eq!(
        dbg,
        [("xboxkrnl.exe", 3, relift_xbox360_formats::ImportKind::Thunk)]
    );
    assert!(p.image.functions.len() > 8, "{:?}", p.image.functions);
    let names: Vec<String> = p.helpers.iter().map(|h| h.name()).collect();
    for want in [
        "__savegprlr_14",
        "__restgprlr_31",
        "__savefpr_30",
        "__restfpr_14",
        "__savevmx_30",
        "__restvmx_31",
    ] {
        assert!(names.iter().any(|n| n == want), "{want} in {names:?}");
    }
    assert_eq!(names.len(), 6 * 18);
    let roots = p.roots();
    assert!(
        roots
            .iter()
            .all(|r| !p.image.thunk_addresses().contains(&(r.addr as u32)))
    );
}

#[test]
fn the_program_prints_what_qemu_ppc64_prints_with_nothing_interpreted() {
    let p = program();
    let dir = tmp("xbox360run-hello");
    let bin = build(&dir, &p);
    let image = dir.join("hello.rlx3");
    relift_cache::write_if_changed(&image, &p.to_image()).expect("writes the image");
    let mut cmd = if cfg!(target_os = "linux") {
        let mut c = relift_proc::command("prlimit");
        c.arg(format!("--as={RUN_AS_LIMIT}")).arg(&bin);
        c
    } else {
        relift_proc::command(&bin)
    };
    let out = cmd
        .arg(&image)
        .env("RELIFT_AUDIO", "null")
        .output()
        .expect("runs");
    let stdout = String::from_utf8_lossy(&out.stdout);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert_eq!(stdout, EXPECTED, "stderr:\n{stderr}");
    assert_eq!(out.status.code(), Some(0), "stderr:\n{stderr}");
    assert!(
        stderr.contains("xboxbox360: misses 0 interpreted 0"),
        "stderr:\n{stderr}"
    );
}
