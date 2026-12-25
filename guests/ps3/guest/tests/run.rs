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
const RSX_TRI_ELF: &[u8] = include_bytes!("ps3/rsx_tri/rsx_tri.elf");
const RSX_TEX_ELF: &[u8] = include_bytes!("ps3/rsx_tex/rsx_tex.elf");
const IMPORTS: &str = include_str!("ps3/imports.txt");

fn manifest() -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR"))
}

fn tmp(name: &str) -> PathBuf {
    let d = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join(name);
    std::fs::create_dir_all(&d).expect("makes the dir");
    d
}

/// The NV40 translator's static library (gpus/nv40c), built once per test process.
fn nv40_lib() -> &'static Path {
    static LIB: std::sync::OnceLock<PathBuf> = std::sync::OnceLock::new();
    LIB.get_or_init(|| {
        let target = tmp("ps3run-nv40c");
        let out = relift_proc::command("cargo")
            .arg("build")
            .arg("--locked")
            .arg("-q")
            .arg("--manifest-path")
            .arg(manifest().join("../../../gpus/nv40c/Cargo.toml"))
            .arg("--target-dir")
            .arg(&target)
            .output()
            .expect("runs cargo");
        assert!(
            out.status.success(),
            "{}",
            String::from_utf8_lossy(&out.stderr)
        );
        target.join("debug/librelift_gpu_nv40c.a")
    })
}

/// The runtime libraries the harness links, built once per test process.
fn runtime_libs() -> &'static [PathBuf] {
    static LIBS: std::sync::OnceLock<Vec<PathBuf>> = std::sync::OnceLock::new();
    LIBS.get_or_init(|| runtime_libs_in("ps3run-rtb", None))
}

/// The runtime libraries with the RSX draws linked to the NV40 translator.
fn runtime_libs_nv40() -> &'static [PathBuf] {
    static LIBS: std::sync::OnceLock<Vec<PathBuf>> = std::sync::OnceLock::new();
    LIBS.get_or_init(|| runtime_libs_in("ps3run-rtb-nv40", Some(nv40_lib())))
}

fn runtime_libs_in(name: &str, nv40: Option<&Path>) -> Vec<PathBuf> {
    {
        let rt = manifest().join("../../../runtime");
        let build = tmp(name);
        let libs: Vec<PathBuf> = [
            "librelift_ps3.a",
            "librelift_ppc.a",
            "librelift_spu.a",
            "librelift_core.a",
        ]
        .iter()
        .map(|n| build.join(n))
        .collect();
        let mut mk = relift_proc::command("make");
        mk.arg("-C")
            .arg(&rt)
            .arg("-j8")
            .arg(format!("BUILD={}", build.display()));
        if let Some(l) = nv40 {
            mk.arg(format!("NV40_LIB={}", l.display()));
        }
        let mk = mk.args(&libs).output().expect("runs make");
        assert!(
            mk.status.success(),
            "{}",
            String::from_utf8_lossy(&mk.stderr)
        );
        libs
    }
}

fn host_ldlibs(nv40: Option<&Path>) -> Vec<String> {
    let mut mk = relift_proc::command("make");
    mk.arg("-s")
        .arg("-C")
        .arg(manifest().join("../../../runtime"));
    if let Some(l) = nv40 {
        mk.arg(format!("NV40_LIB={}", l.display()));
    }
    let out = mk.arg("print-ldlibs").output().expect("runs make");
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
    build_with(name, elf_bytes, false)
}

/// [`build`], with the RSX draws linked to the NV40 translator when `draws` is set.
fn build_with(name: &str, elf_bytes: &[u8], draws: bool) -> (PathBuf, PathBuf) {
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
    let (libs, nv40) = if draws {
        (runtime_libs_nv40(), Some(nv40_lib()))
    } else {
        (runtime_libs(), None)
    };
    cc.args(libs)
        .args(libs)
        .args(host_ldlibs(nv40))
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
        .env("RELIFT_VK_DEVICE", "llvmpipe")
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

/// The colours rsx_tri draws, as the presenter gets them (RGB): the clear, the triangle's vertex colour and the
/// colour the PPU patched into the quad's fragment program.
const RSX_TRI_BACKGROUND: [u8; 3] = [0x20, 0x40, 0x80];
const RSX_TRI_TRIANGLE: [u8; 3] = [0xFF, 0x80, 0x40];
const RSX_TRI_QUAD: [u8; 3] = [0x00, 0xFF, 0xFF];

/// Which colour rsx_tri's frame has at the centre of pixel (x, y), or `None` within a pixel of an edge, where
/// coverage is the host rasterizer's (Vulkan's top-left rule) and not checked. The triangle's corners in window
/// coordinates are (320, 540), (960, 540), (640, 180); the quad covers x 64 to 192, y 36 to 108.
fn rsx_tri_expected(x: usize, y: usize) -> Option<[u8; 3]> {
    let (px, py) = (x as f64 + 0.5, y as f64 + 0.5);
    let corners = [(320.0, 540.0), (960.0, 540.0), (640.0, 180.0)];
    let mut inside = true;
    let mut near = false;
    for i in 0..3 {
        let (ax, ay) = corners[i];
        let (bx, by) = corners[(i + 1) % 3];
        let (ex, ey) = (bx - ax, by - ay);
        let d = (ex * (py - ay) - ey * (px - ax)) / (ex * ex + ey * ey).sqrt();
        near |= d.abs() < 1.0;
        inside &= d < 0.0;
    }
    let qd = [px - 64.0, 192.0 - px, py - 36.0, 108.0 - py];
    if qd.iter().all(|&d| d > 0.0) && !near {
        return Some(RSX_TRI_QUAD);
    }
    if near || qd.iter().all(|&d| d > -1.0) {
        return None;
    }
    Some(if inside {
        RSX_TRI_TRIANGLE
    } else {
        RSX_TRI_BACKGROUND
    })
}

#[test]
fn rsx_tri_draws_a_triangle_and_a_patched_quad_with_exact_pixels() {
    let (bin, elf) = build_with("rsx_tri", RSX_TRI_ELF, true);
    let r = run_in(&bin, &elf, elf.with_file_name("root"));
    if r.stderr.contains("no host Vulkan device") {
        eprintln!("skipped: this host has no Vulkan device\n{}", r.stderr);
        return;
    }
    let got = std::fs::read_to_string(r.dir.join("dev_hdd0/tmp/rsx_tri.txt")).unwrap_or_else(|e| {
        panic!(
            "no output file ({e}); status {:?}; stderr:\n{}",
            r.status, r.stderr
        )
    });
    assert!(
        got == include_str!("ps3/rsx_tri/expected.txt"),
        "the file differs; stderr:\n{}\n{got}",
        r.stderr
    );
    assert_eq!(r.status, Some(0), "stderr:\n{}", r.stderr);
    let (w, h, rgb) = read_ppm(&r.dir.join("frames/frame-1.ppm"));
    assert_eq!((w, h), (1280, 720));
    let px = rgb.as_chunks::<3>().0;
    let mut checked = 0;
    for y in 0..h {
        for x in 0..w {
            if let Some(want) = rsx_tri_expected(x, y) {
                assert_eq!(px[y * w + x], want, "pixel {x},{y}");
                checked += 1;
            }
        }
    }
    assert!(checked > w * h * 99 / 100, "{checked} pixels checked");
    assert!(
        !r.dir.join("frames/frame-2.ppm").exists(),
        "exactly one flip"
    );
}

/// A 5-bit or 6-bit texel field widened to 8 bits by bit replication.
fn widen(v: u32, bits: u32) -> u8 {
    (v << (8 - bits) | v >> (2 * bits - 8)) as u8
}

/// Which colour rsx_tex's frame has at pixel (x, y). Quad and texel edges fall on pixel edges, so every pixel has
/// one: the swizzled 4x4 A8R8G8B8 quad covers x 64 to 320, y 64 to 320 (64 pixels a texel), the linear 8x2 one x 384
/// to 640, y 64 to 128 (32), the DXT1 one x 704 to 832, y 64 to 192 (64 a block) and the swizzled 4x2 R5G6B5 one x
/// 384 to 640, y 256 to 384 (64); the rest is the clear colour.
fn rsx_tex_expected(x: usize, y: usize) -> [u8; 3] {
    let inside = |x0, y0, x1, y1| x >= x0 && x < x1 && y >= y0 && y < y1;
    if inside(64, 64, 320, 320) {
        let (tx, ty) = ((x - 64) / 64, (y - 64) / 64);
        return [0x10 + 0x40 * tx as u8, 0x10 + 0x40 * ty as u8, 0xC0];
    }
    if inside(384, 64, 640, 128) {
        let (tx, ty) = ((x - 384) / 32, (y - 64) / 32);
        return [0x20 * tx as u8, 0x30 + 0x80 * ty as u8, 0x55];
    }
    if inside(704, 64, 832, 192) {
        let solid = [[0xFF, 0, 0], [0, 0xFF, 0], [0, 0, 0xFF], [0xFF; 3]];
        return solid[(y - 64) / 64 * 2 + (x - 704) / 64];
    }
    if inside(384, 256, 640, 384) {
        let (tx, ty) = (((x - 384) / 64) as u32, ((y - 256) / 64) as u32);
        return [
            widen(8 * tx + 3, 5),
            widen(32 * ty + 11, 6),
            widen(31 - 8 * tx, 5),
        ];
    }
    [0x10, 0x20, 0x30]
}

#[test]
fn rsx_tex_samples_swizzled_linear_dxt1_and_r5g6b5_textures_with_exact_pixels() {
    let (bin, elf) = build_with("rsx_tex", RSX_TEX_ELF, true);
    let r = run_in(&bin, &elf, elf.with_file_name("root"));
    if r.stderr.contains("no host Vulkan device") {
        eprintln!("skipped: this host has no Vulkan device\n{}", r.stderr);
        return;
    }
    let got = std::fs::read_to_string(r.dir.join("dev_hdd0/tmp/rsx_tex.txt")).unwrap_or_else(|e| {
        panic!(
            "no output file ({e}); status {:?}; stderr:\n{}",
            r.status, r.stderr
        )
    });
    assert!(
        got == include_str!("ps3/rsx_tex/expected.txt"),
        "the file differs; stderr:\n{}\n{got}",
        r.stderr
    );
    assert_eq!(r.status, Some(0), "stderr:\n{}", r.stderr);
    let (w, h, rgb) = read_ppm(&r.dir.join("frames/frame-1.ppm"));
    assert_eq!((w, h), (1280, 720));
    let px = rgb.as_chunks::<3>().0;
    let mut counts = std::collections::BTreeMap::new();
    for y in 0..h {
        for x in 0..w {
            let want = rsx_tex_expected(x, y);
            assert_eq!(px[y * w + x], want, "pixel {x},{y}");
            *counts.entry(want).or_insert(0usize) += 1;
        }
    }
    assert_eq!(counts.len(), 1 + 16 + 16 + 4 + 8);
    assert_eq!(
        counts[&[0x10, 0x20, 0x30]],
        1280 * 720 - 256 * 256 - 256 * 64 - 128 * 128 - 256 * 128
    );
    assert_eq!(counts[&[0x50, 0x90, 0xC0]], 64 * 64);
    assert_eq!(counts[&[0xC0, 0xB0, 0x55]], 32 * 32);
    assert_eq!(counts[&[0xFF, 0xFF, 0xFF]], 64 * 64);
    assert_eq!(counts[&[0x5A, 0x2C, 0xBD]], 64 * 64);
    assert!(
        !r.dir.join("frames/frame-2.ppm").exists(),
        "exactly one flip"
    );
}
