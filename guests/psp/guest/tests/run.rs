//! PSP modules lifted to C, built with the runtime's PSP layer and run
//! headless: what they print through the firmware's stdout must equal the
//! expected output byte for byte, and their exit status must be the one
//! they pass to the firmware.
//!
//! `tests/data/hello.prx` is relift's own MIT fixture (`hello.c` beside it,
//! built with pspdev as its README says).

use std::path::{Path, PathBuf};

use relift_psp::program::{PRX_BASE, Program, lift};

fn manifest() -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR"))
}

/// The runtime libraries the harness links, built once per test process.
fn runtime_libs() -> &'static [PathBuf] {
    static LIBS: std::sync::OnceLock<Vec<PathBuf>> = std::sync::OnceLock::new();
    LIBS.get_or_init(|| {
        let rt = manifest().join("../../../runtime");
        let build = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("psprun-rtb");
        let libs: Vec<PathBuf> = [
            "librelift_psp.a",
            "librelift_allegrex.a",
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

/// The outcome of one program.
struct Run {
    /// What it printed to stdout.
    stdout: Vec<u8>,
    /// What it printed to stderr.
    stderr: String,
    /// Its exit status.
    status: Option<i32>,
    /// Instructions that did not lift.
    failed: usize,
}

/// Lifts the module at `file`, builds it with the harness under `name`
/// using `zig cc` and runs it.
fn run(name: &str, file: &Path) -> Run {
    run_in(name, file, None)
}

/// [`run`] with the directory `root` mounted as `host0:`, `ms0:`, `umd0:`
/// and `disc0:`.
fn run_in(name: &str, file: &Path, root: Option<&Path>) -> Run {
    run_env(name, file, root, &[])
}

/// [`run_in`] with the variables `env` set for the program.
fn run_env(name: &str, file: &Path, root: Option<&Path>, env: &[(&str, &std::ffi::OsStr)]) -> Run {
    let bytes = std::fs::read(file).expect("reads the module");
    let p = Program::load(&file.display().to_string(), &bytes).expect("a PSP module");
    let l = lift(&p);
    let tmp = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join(format!("psprun-{name}"));
    std::fs::create_dir_all(&tmp).expect("makes the dir");
    for f in &l.output.files {
        relift_cache::write_if_changed(&tmp.join(&f.name), f.text.as_bytes()).expect("writes");
    }
    let image = tmp.join("image.bin");
    relift_cache::write_if_changed(&image, &p.image).expect("writes the image");
    let rt = manifest().join("../../../runtime");
    let bin = tmp.join("psprun");
    let mut cc = relift_proc::command("zig");
    cc.args([
        "cc",
        "-std=c11",
        "-O1",
        "-D_GNU_SOURCE",
        "-Wall",
        "-Wno-unused-label",
        "-fno-sanitize=undefined",
    ]);
    for d in [
        "core/include",
        "core",
        "cpus/allegrex/include",
        "cpus/allegrex",
        "guests/psp",
        "guests/psp/include",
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
    let out = cc.output().expect("runs zig cc");
    assert!(
        out.status.success(),
        "{name}: {}",
        String::from_utf8_lossy(&out.stderr)
    );
    let mut child = relift_proc::command(&bin)
        .arg(&image)
        .arg(format!("{:#x}", p.base))
        .arg(format!("{:#x}", p.entry))
        .arg(format!("{:#x}", p.gp))
        .args(root)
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
        stdout: out.stdout,
        stderr: String::from_utf8_lossy(&out.stderr).into_owned(),
        status: out.status.code(),
        failed: l.failed,
    }
}

#[test]
fn hello_loads_at_the_user_base_with_its_imports_resolved() {
    let bytes = std::fs::read(manifest().join("tests/data/hello.prx")).expect("reads");
    let p = Program::load("hello.prx", &bytes).expect("a PSP module");
    assert!(p.prx);
    assert_eq!(p.base, PRX_BASE);
    assert_eq!(p.name, "relift_hello");
    let mut names: Vec<&str> = p
        .imports
        .iter()
        .map(|i| i.known.map_or("?", |k| k.name))
        .collect();
    names.sort_unstable();
    assert_eq!(
        names,
        [
            "sceIoWrite",
            "sceKernelCreateCallback",
            "sceKernelExitGame",
            "sceKernelExitGameWithStatus",
            "sceKernelRegisterExitCallback",
            "sceKernelStdout",
        ]
    );
    let l = lift(&p);
    assert_eq!(l.failed, 0, "{:?}", l.failures);
    assert!(l.unknown_imports.is_empty());
    let table = l
        .output
        .files
        .iter()
        .find(|f| f.name == "psp_imports.c")
        .expect("the import table");
    assert!(table.text.contains("RL_PSP_HLE_IO_WRITE"));
}

#[test]
fn hello_prints_and_exits_with_its_status() {
    let r = run("hello", &manifest().join("tests/data/hello.prx"));
    let want = std::fs::read(manifest().join("tests/data/hello.expected")).expect("reads");
    assert_eq!(r.failed, 0);
    assert!(
        r.stdout == want,
        "stdout differs ({} vs {} bytes); stderr: {}\n{}",
        r.stdout.len(),
        want.len(),
        r.stderr,
        String::from_utf8_lossy(&r.stdout)
    );
    assert_eq!(r.status, Some(7), "stderr: {}", r.stderr);
}

fn check(name: &str, root: Option<&Path>, status: i32) {
    let r = run_in(
        name,
        &manifest().join(format!("tests/data/{name}.prx")),
        root,
    );
    let want =
        std::fs::read(manifest().join(format!("tests/data/{name}.expected"))).expect("reads");
    assert_eq!(r.failed, 0);
    assert!(
        r.stdout == want,
        "stdout differs ({} vs {} bytes); stderr: {}\n{}",
        r.stdout.len(),
        want.len(),
        r.stderr,
        String::from_utf8_lossy(&r.stdout)
    );
    assert_eq!(r.status, Some(status), "stderr: {}", r.stderr);
}

#[test]
fn kernel_threads_semaphores_event_flags_callbacks_and_memory() {
    check("kernel", None, 3);
}

#[test]
fn a_one_microsecond_timeout_waits_past_the_next_calls_of_other_threads() {
    check("timeouts", None, 4);
}

#[test]
fn alarms_go_off_on_time_even_while_a_thread_spins_without_kernel_calls() {
    check("alarms", None, 5);
}

#[test]
fn callbacks_run_in_creation_order_and_nest_one_level() {
    check("callbacks", None, 6);
}

#[test]
fn a_thread_started_while_dispatch_is_suspended_runs_at_once() {
    check("dispatch", None, 8);
}

#[test]
fn the_vertical_blank_times_waits_counters_and_its_interrupt_handler() {
    check("vsync", None, 6);
}

#[test]
fn files_read_list_and_write_on_the_mounted_tree() {
    let root = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("psprun-files-tree");
    let _ = std::fs::remove_dir_all(&root);
    std::fs::create_dir_all(root.join("data/sub")).expect("makes the tree");
    for (f, text) in [
        ("data/hello.txt", "hello, tree\nsecond line\n"),
        ("data/b.txt", "b\n"),
        ("data/sub/keep", "x"),
    ] {
        relift_cache::write_if_changed(&root.join(f), text.as_bytes()).expect("writes the tree");
    }
    check("files", Some(&root), 5);
    assert!(!root.join("out.txt").exists());
}

#[test]
fn an_eboot_pbp_loads_its_data_psp() {
    let prx = std::fs::read(manifest().join("tests/data/hello.prx")).expect("reads");
    let mut pbp = b"\0PBP".to_vec();
    pbp.extend_from_slice(&0x0001_0000u32.to_le_bytes());
    for i in 0..8u32 {
        let off = 0x28 + if i < 7 { 0 } else { prx.len() as u32 };
        pbp.extend_from_slice(&off.to_le_bytes());
    }
    let mut pbp6 = pbp.clone();
    pbp6.extend_from_slice(&prx);
    let a = Program::load("EBOOT.PBP", &pbp6).expect("a PBP");
    let b = Program::load("hello.prx", &prx).expect("a PRX");
    assert_eq!(a, b);
}

/// Runs the fixture `name` with `env` and checks its stdout and exit status.
fn check_env(name: &str, env: &[(&str, &std::ffi::OsStr)], status: i32) {
    let r = run_env(
        name,
        &manifest().join(format!("tests/data/{name}.prx")),
        None,
        env,
    );
    let want =
        std::fs::read(manifest().join(format!("tests/data/{name}.expected"))).expect("reads");
    assert_eq!(r.failed, 0);
    assert!(
        r.stdout == want,
        "stdout differs ({} vs {} bytes); stderr: {}\n{}",
        r.stdout.len(),
        want.len(),
        r.stderr,
        String::from_utf8_lossy(&r.stdout)
    );
    assert_eq!(r.status, Some(status), "stderr: {}", r.stderr);
}

/// The 480 x 272 RGB888 picture of `pixel` (x, y).
fn picture(pixel: impl Fn(u32, u32) -> [u8; 3]) -> Vec<u8> {
    let mut v = Vec::with_capacity(480 * 272 * 3);
    for y in 0..272 {
        for x in 0..480 {
            v.extend_from_slice(&pixel(x, y));
        }
    }
    v
}

fn x5(v: u32) -> u8 {
    ((v << 3) | (v >> 2)) as u8
}

#[test]
fn the_display_shows_latched_framebuffers_at_the_vertical_blank() {
    let frames = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("psprun-frame.rgb");
    let _ = std::fs::remove_file(&frames);
    check_env("frame", &[("RELIFT_PSP_FRAMES", frames.as_os_str())], 5);
    let shown = std::fs::read(&frames).expect("reads the frames");
    let a = picture(|x, y| [(x & 255) as u8, y as u8, (((x ^ y) & 255) | (y >> 8)) as u8]);
    let b = picture(|x, y| {
        let g = (y >> 2) & 63;
        [
            x5((x >> 3) & 31),
            ((g << 2) | (g >> 4)) as u8,
            x5(((x + y) >> 4) & 31),
        ]
    });
    let size = 480 * 272 * 3;
    assert_eq!(
        shown.len(),
        3 * size,
        "black, then the 8888 and 565 pictures"
    );
    assert!(shown[..size].iter().all(|&p| p == 0));
    assert!(shown[size..2 * size] == a[..], "the 8888 picture differs");
    assert!(shown[2 * size..] == b[..], "the 565 picture differs");
}

#[test]
fn the_pad_reads_what_the_input_script_holds() {
    check_env(
        "pad",
        &[("RELIFT_INPUT_SCRIPT", std::ffi::OsStr::new(PAD_SCRIPT))],
        6,
    );
}

/// The input script of the `pad` fixture: guest frames are vertical blanks.
const PAD_SCRIPT: &str = "8+4:p1.cross,14+3:p1.start,14+3:p1.l,20+6:p1.stick_x=1,22+2:p1.up,30+2:p1.stick_y=-1,45+4:p1.circle";
