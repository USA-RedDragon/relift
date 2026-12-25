//! PS3 programs lifted to C ahead of time (the PPU program and its embedded
//! SPU images), built with the runtime's PS3 layer and run headless: the SDK
//! sample `hello-spu-simd`, our own `spu_sync` (four SPU threads on host
//! threads at once, mailboxes, DMA and a counter line shared by getllar and
//! putllc on the SPUs and lwarx and stwcx. on the PPU) and our own threads
//! program (PPU threads and the LV2 wait objects), and our own rsx_clear
//! (the GCM command buffer through the RSX puller: clears and flips whose
//! presented frames are read back exactly), and our own pad program (cellPad
//! read once a frame, driven by an input script). The file each writes
//! under `/dev_hdd0` must equal its expected text. Nothing is interpreted:
//! code discovery missed stops the run with a named report, which fails the
//! test.

use std::path::{Path, PathBuf};

use relift_ps3::program::{Program, lift};

const PPU_ELF: &[u8] = include_bytes!("ps3/hello_spu_simd.elf");
const SYNC_ELF: &[u8] = include_bytes!("ps3/spu_sync/spu_sync.elf");
const THREADS_ELF: &[u8] = include_bytes!("ps3/threads/threads.elf");
const RSX_CLEAR_ELF: &[u8] = include_bytes!("ps3/rsx_clear/rsx_clear.elf");
const PAD_ELF: &[u8] = include_bytes!("ps3/pad/pad.elf");
const IMPORTS: &str = include_str!("ps3/imports.txt");

fn manifest() -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR"))
}

fn tmp(name: &str) -> PathBuf {
    let d = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join(name);
    std::fs::create_dir_all(&d).expect("makes the dir");
    d
}

/// The runtime libraries the harness links, built once per test process.
fn runtime_libs() -> &'static [PathBuf] {
    static LIBS: std::sync::OnceLock<Vec<PathBuf>> = std::sync::OnceLock::new();
    LIBS.get_or_init(|| {
        let rt = manifest().join("../../../runtime");
        let build = tmp("ps3run-rtb");
        let libs: Vec<PathBuf> = [
            "librelift_ps3.a",
            "librelift_ppc.a",
            "librelift_spu.a",
            "librelift_core.a",
        ]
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

/// Compiles the C files of `files` in `dir` to objects with the include
/// directories `incs` of the runtime; gives the objects.
fn compile(dir: &Path, files: &[relift_emit::File], incs: &[&str]) -> Vec<PathBuf> {
    let rt = manifest().join("../../../runtime");
    std::fs::create_dir_all(dir).expect("makes the dir");
    for f in files {
        relift_cache::write_if_changed(&dir.join(&f.name), f.text.as_bytes()).expect("writes");
    }
    let mut objs = Vec::new();
    for f in files.iter().filter(|f| f.name.ends_with(".c")) {
        let src = dir.join(&f.name);
        let obj = src.with_extension("o");
        let mut cc = relift_proc::command("clang");
        cc.args([
            "-std=c11",
            "-O1",
            "-D_GNU_SOURCE",
            "-Wall",
            "-Wno-unused-label",
            "-c",
        ]);
        for d in incs {
            cc.arg(format!("-I{}", rt.join(d).display()));
        }
        cc.arg(format!("-I{}", dir.display()))
            .arg(&src)
            .arg("-o")
            .arg(&obj);
        let out = cc.output().expect("runs clang");
        assert!(
            out.status.success(),
            "{}: {}",
            src.display(),
            String::from_utf8_lossy(&out.stderr)
        );
        objs.push(obj);
    }
    objs
}

/// What one run gave.
struct Run {
    /// The harness's exit status.
    status: Option<i32>,
    /// What it printed to stderr: the tty and any stop report.
    stderr: String,
    /// The run directory, whose `dev_hdd0` is the program's.
    dir: PathBuf,
}

/// Lifts the PPU ELF elf and its SPU images and links them with the runtime in a dir of its own named name; gives the
/// harness binary and the ELF's path.
fn build(name: &str, elf_bytes: &[u8]) -> (PathBuf, PathBuf) {
    let mut p = Program::load(elf_bytes).expect("a PPU ELF");
    p.name_imports(IMPORTS.lines());
    let l = lift(&p);
    assert_eq!(l.failed, [], "every PPU instruction lifts");
    let dir = tmp(&format!("ps3run-{name}"));
    let ppu = compile(
        &dir.join("ppu"),
        &l.output.files,
        &["core/include", "core", "cpus/ppc/include", "cpus/ppc"],
    );
    let mut spu_objs = Vec::new();
    for s in &l.spu {
        assert_eq!(s.failed, [], "every SPU instruction lifts");
        let d = dir.join(format!("spu_{:016x}", s.hash));
        std::fs::create_dir_all(&d).expect("makes the dir");
        spu_objs.extend(compile(
            &d,
            &s.output.files,
            &["core/include", "core", "cpus/spu/include", "cpus/spu"],
        ));
    }
    let rt = manifest().join("../../../runtime");
    let bin = dir.join("ps3run");
    let mut cc = relift_proc::command("clang");
    cc.args(["-std=c11", "-O1", "-D_GNU_SOURCE", "-Wall"]);
    for d in ["core/include", "core", "guests/ps3"] {
        cc.arg(format!("-I{}", rt.join(d).display()));
    }
    let spu_units: Vec<String> = l.spu.iter().map(|s| s.unit_symbol.clone()).collect();
    if !spu_units.is_empty() {
        cc.arg(format!("-DRL_PS3_SPU_UNITS={}", spu_units.join(",")));
    }
    cc.arg(manifest().join("tests/harness.c"))
        .args(&ppu)
        .args(&spu_objs);
    let libs = runtime_libs();
    cc.args(libs)
        .args(libs)
        .args(host_ldlibs())
        .args(["-lpthread", "-lm", "-ldl", "-o"])
        .arg(&bin);
    let out = cc.output().expect("runs clang");
    assert!(
        out.status.success(),
        "link: {}",
        String::from_utf8_lossy(&out.stderr)
    );
    let elf = dir.join(format!("{name}.elf"));
    relift_cache::write_if_changed(&elf, elf_bytes).expect("writes the ELF");
    (bin, elf)
}

/// Runs the harness bin on elf in the fresh run directory root.
fn run_in(bin: &Path, elf: &Path, root: PathBuf) -> Run {
    run_with(bin, elf, root, &[])
}

/// As [`run_in`] with extra environment variables.
fn run_with(bin: &Path, elf: &Path, root: PathBuf, env: &[(&str, &str)]) -> Run {
    let _ = std::fs::remove_dir_all(&root);
    std::fs::create_dir_all(root.join("dev_hdd0/tmp")).expect("makes the run dir");
    let mut child = relift_proc::command(bin)
        .arg(elf)
        .arg(&root)
        .env("RELIFT_AUDIO", "null")
        .envs(env.iter().copied())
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
        status: out.status.code(),
        stderr: String::from_utf8_lossy(&out.stderr).into_owned(),
        dir: root,
    }
}

/// The value of a `#define NAME 0x...u` in the runtime's ps3.h.
fn ps3_h_define(name: &str) -> u32 {
    let h = std::fs::read_to_string(manifest().join("../../../runtime/guests/ps3/ps3.h"))
        .expect("reads ps3.h");
    let line = h
        .lines()
        .find_map(|l| l.strip_prefix(&format!("#define {name} ")))
        .unwrap_or_else(|| panic!("ps3.h defines {name}"));
    let hex = line.trim().trim_end_matches('u');
    u32::from_str_radix(hex.trim_start_matches("0x"), 16).expect("a hex value")
}

#[test]
fn the_import_window_is_the_runtimes_and_outside_user_memory() {
    assert_eq!(
        ps3_h_define("RL_PS3_IMPORT_BASE"),
        relift_ps3::program::IMPORT_BASE
    );
    let user = u64::from(ps3_h_define("RL_PS3_USER_BASE"));
    let end = user + u64::from(ps3_h_define("RL_PS3_USER_MEMORY"));
    assert!(end <= u64::from(relift_ps3::program::IMPORT_BASE));
}

#[test]
fn hello_spu_simd_runs_natively_and_writes_what_its_spu_computed() {
    let r = run();
    let got = std::fs::read_to_string(r.dir.join("dev_hdd0/tmp/hello_spu_simd.txt"))
        .unwrap_or_else(|e| {
            panic!(
                "no output file ({e}); status {:?}; stderr:\n{}",
                r.status, r.stderr
            )
        });
    assert!(
        got == include_str!("ps3/expected.txt"),
        "the file differs; stderr:\n{}\n{got}",
        r.stderr
    );
    assert_eq!(r.status, Some(0), "stderr:\n{}", r.stderr);
    assert!(!r.stderr.contains("stop"), "stderr:\n{}", r.stderr);
}

fn run() -> Run {
    let (bin, elf) = build("hello_spu_simd", PPU_ELF);
    run_in(&bin, &elf, elf.with_file_name("root"))
}

/// Runs spu_sync 20 times: each run's file must equal its expected text, the counter exact whatever the
/// interleaving of the five host threads.
#[test]
fn spu_sync_runs_four_spu_threads_at_once_and_shares_the_counter_line_with_the_ppu() {
    let (bin, elf) = build("spu_sync", SYNC_ELF);
    let want = include_str!("ps3/spu_sync/expected.txt");
    for i in 0..20 {
        let r = run_in(&bin, &elf, elf.with_file_name(format!("root{i}")));
        let got =
            std::fs::read_to_string(r.dir.join("dev_hdd0/tmp/spu_sync.txt")).unwrap_or_else(|e| {
                panic!(
                    "run {i}: no output file ({e}); status {:?}; stderr:\n{}",
                    r.status, r.stderr
                )
            });
        assert!(
            got == want,
            "run {i}: the file differs; stderr:\n{}\n{got}",
            r.stderr
        );
        assert_eq!(r.status, Some(0), "run {i}: stderr:\n{}", r.stderr);
        let _ = std::fs::remove_dir_all(&r.dir);
    }
}

/// Runs of the threads program: its threads race on the host, so one run
/// passing proves little; every run must give the same bytes.
const THREAD_RUNS: usize = 20;

#[test]
fn ppu_threads_and_lv2_sync_give_the_same_totals_on_every_run() {
    let (bin, elf) = build("threads", THREADS_ELF);
    let want = include_str!("ps3/threads/expected.txt");
    for i in 0..THREAD_RUNS {
        let r = run_in(&bin, &elf, elf.with_file_name(format!("root{i}")));
        let got =
            std::fs::read_to_string(r.dir.join("dev_hdd0/tmp/threads.txt")).unwrap_or_else(|e| {
                panic!(
                    "run {i}: no output file ({e}); status {:?}; stderr:\n{}",
                    r.status, r.stderr
                )
            });
        assert!(
            got == want,
            "run {i}: the file differs; stderr:\n{}\n{got}",
            r.stderr
        );
        assert_eq!(r.status, Some(0), "run {i}: stderr:\n{}", r.stderr);
        let _ = std::fs::remove_dir_all(&r.dir);
    }
}
/// The input script the pad program reads: cross, then L2 three quarters with the left stick up, square, and Start
/// pressed and released, which ends it. Steps are 20 vsyncs apart, so the program, reading once a frame, sees each.
const PAD_SCRIPT: &str =
    "30+20:p1.cross,70+20:p1.l2=0.75,70+20:p1.lstick_y=1,110+20:p1.square,150+20:p1.start";

#[test]
fn the_pad_program_logs_the_input_scripts_button_changes() {
    let (bin, elf) = build("pad", PAD_ELF);
    let r = run_with(
        &bin,
        &elf,
        elf.with_file_name("root"),
        &[("RELIFT_INPUT_SCRIPT", PAD_SCRIPT)],
    );
    let got = std::fs::read_to_string(r.dir.join("dev_hdd0/tmp/pad.txt")).unwrap_or_else(|e| {
        panic!(
            "no output file ({e}); status {:?}; stderr:\n{}",
            r.status, r.stderr
        )
    });
    assert!(
        got == include_str!("ps3/pad/expected.txt"),
        "the file differs; stderr:\n{}\n{got}",
        r.stderr
    );
    assert_eq!(r.status, Some(0), "stderr:\n{}", r.stderr);
}

/// The colours rsx_clear clears its three frames to, as the presenter gets them (RGB).
const RSX_CLEAR_COLOURS: [[u8; 3]; 3] =
    [[0xFF, 0x00, 0x00], [0x00, 0xFF, 0x00], [0x20, 0x40, 0xC0]];

/// A binary PPM the harness wrote: width, height and the RGB bytes.
fn read_ppm(path: &Path) -> (usize, usize, Vec<u8>) {
    let b = std::fs::read(path).unwrap_or_else(|e| panic!("{}: {e}", path.display()));
    let mut fields = Vec::new();
    let mut at = 0;
    while fields.len() < 4 {
        while b[at].is_ascii_whitespace() {
            at += 1;
        }
        let start = at;
        while !b[at].is_ascii_whitespace() {
            at += 1;
        }
        fields.push(String::from_utf8_lossy(&b[start..at]).into_owned());
    }
    assert_eq!(fields[0], "P6");
    let w: usize = fields[1].parse().expect("a width");
    let h: usize = fields[2].parse().expect("a height");
    (w, h, b[at + 1..].to_vec())
}

#[test]
fn rsx_clear_flips_three_cleared_frames_with_exact_pixels() {
    let (bin, elf) = build("rsx_clear", RSX_CLEAR_ELF);
    let r = run_in(&bin, &elf, elf.with_file_name("root"));
    let got =
        std::fs::read_to_string(r.dir.join("dev_hdd0/tmp/rsx_clear.txt")).unwrap_or_else(|e| {
            panic!(
                "no output file ({e}); status {:?}; stderr:\n{}",
                r.status, r.stderr
            )
        });
    assert!(
        got == include_str!("ps3/rsx_clear/expected.txt"),
        "the file differs; stderr:\n{}\n{got}",
        r.stderr
    );
    assert_eq!(r.status, Some(0), "stderr:\n{}", r.stderr);
    for (i, colour) in RSX_CLEAR_COLOURS.iter().enumerate() {
        let (w, h, rgb) = read_ppm(&r.dir.join(format!("frames/frame-{}.ppm", i + 1)));
        assert_eq!((w, h), (1280, 720), "frame {}", i + 1);
        assert_eq!(rgb.len(), w * h * 3, "frame {}", i + 1);
        let off = rgb.as_chunks::<3>().0.iter().position(|p| p != colour);
        assert_eq!(
            off,
            None,
            "frame {}: a pixel differs from {colour:02x?}",
            i + 1
        );
    }
    assert!(
        !r.dir.join("frames/frame-4.ppm").exists(),
        "exactly three flips"
    );
}
