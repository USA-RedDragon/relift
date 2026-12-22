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
fn gx2_flip_presents_both_screens() {
    let out = run_rpx_env(
        "screens-combined",
        include_bytes!("fixture/screens.rpx"),
        &[
            ("RELIFT_WIIU_FRAMES", "1"),
            ("RELIFT_WIIU_TEST_SCREENS", "1"),
            ("RELIFT_WIIU_SEPARATE_WINDOWS", "0"),
            ("RELIFT_VIDEO", "sdl3"),
        ],
    );
    assert!(
        out.contains("GX2 presenter: blue 1280x720 TV and red 854x480 DRC"),
        "GX2 flip never submitted both screens to the presenter: {out}"
    );
}

#[test]
fn gx2_flip_presents_two_desktop_windows_by_default() {
    let out = run_rpx_env(
        "screens",
        include_bytes!("fixture/screens.rpx"),
        &[
            ("RELIFT_WIIU_FRAMES", "1"),
            ("RELIFT_WIIU_TEST_SCREENS", "1"),
            ("RELIFT_WIIU_SEPARATE_WINDOWS", ""),
            ("RELIFT_VIDEO", "sdl3"),
        ],
    );
    assert!(
        out.contains("GX2 presenter: distinct blue TV and red GamePad windows"),
        "GX2 flip did not draw two desktop windows: {out}"
    );
}

#[test]
fn wiiu_window_mode_is_loaded_from_a_runtime_settings_file() {
    let settings = tmp("wiiu-window-setting").join("settings.json");
    relift_cache::write_if_changed(&settings, br#"{"video.wiiu_separate_windows": false}"#)
        .expect("writes settings");
    let (ok, out, err) = run_rpx_status_args(
        "screens-runtime-setting",
        include_bytes!("fixture/screens.rpx"),
        &[
            ("RELIFT_WIIU_FRAMES", "1"),
            ("RELIFT_WIIU_TEST_SCREENS", "1"),
            ("RELIFT_WIIU_SEPARATE_WINDOWS", ""),
            ("RELIFT_VIDEO", "sdl3"),
        ],
        None,
        &[
            "--relift-settings",
            settings.to_str().expect("a UTF-8 path"),
        ],
    );
    assert!(ok, "fixture failed: {out}{err}");
    assert!(
        out.contains("GX2 presenter: blue 1280x720 TV and red 854x480 DRC"),
        "runtime settings did not combine the outputs: {out}{err}"
    );
}

#[test]
fn gx2_flip_combines_screens_when_no_second_display_exists() {
    let out = run_rpx_env(
        "screens-physical-display",
        include_bytes!("fixture/screens.rpx"),
        &[
            ("RELIFT_WIIU_FRAMES", "1"),
            ("RELIFT_WIIU_TEST_SCREENS", "physical"),
            ("RELIFT_WIIU_SEPARATE_WINDOWS", ""),
            ("RELIFT_VIDEO", "sdl3"),
        ],
    );
    assert!(
        out.contains("GX2 presenter: blue 1280x720 TV and red 854x480 DRC"),
        "a non-desktop output split across physical displays: {out}"
    );
}

#[test]
fn gx2_flip_keeps_resident_colors_on_an_rgb_only_output() {
    let lib = r700_lib();
    let Some(log) = run_gx2_frame(
        "blend-rgb-only",
        include_bytes!("fixture/gx2_blend/gx2_blend.rpx"),
        &[
            ("RELIFT_WIIU_FRAMES", "2"),
            (
                "RELIFT_WIIU_CONTENT",
                concat!(env!("CARGO_MANIFEST_DIR"), "/tests/fixture/gx2_blend"),
            ),
            ("RELIFT_WIIU_TEST_SCREENS", "rgb-only"),
            ("RELIFT_WIIU_SEPARATE_WINDOWS", ""),
            ("RELIFT_WIIU_DUMP", ""),
            ("RELIFT_VIDEO", "sdl3"),
        ],
        &lib,
    ) else {
        return;
    };
    assert!(
        log.contains("GX2 RGB-only GamePad received distinct GPU-drawn colors"),
        "the RGB-only GamePad did not receive GPU-drawn scanout: {log}"
    );
}

#[cfg(unix)]
#[test]
fn native_close_exits_a_guest_that_never_polls_procui() {
    let rpx = include_bytes!("fixture/no_procui.rpx");
    let program = Program::load(rpx).expect("loads the non-ProcUI fixture");
    assert!(
        !program
            .imports()
            .iter()
            .any(|(import, _)| import.module == "proc_ui")
    );
    let (ok, out, err) = run_rpx_status(
        "no-procui",
        rpx,
        &[
            ("RELIFT_WIIU_TEST_SCREENS", "close"),
            ("RELIFT_WIIU_SEPARATE_WINDOWS", ""),
            ("RELIFT_WIIU_FRAMES", ""),
            ("RELIFT_VIDEO", "sdl3"),
        ],
        None,
    );
    assert!(
        out.contains("Closing TV while the guest is still running"),
        "fixture never reached native close: {out}{err}"
    );
    assert!(
        ok,
        "native close did not exit successfully before the test alarm: {out}{err}"
    );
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
    run_rpx_env(name, rpx, &[])
}

/// [`run_rpx`] with environment variables for the run.
fn run_rpx_env(name: &str, rpx: &[u8], env: &[(&str, &str)]) -> String {
    run_rpx_with(name, rpx, env, None).0
}

/// The R700 translator's static library (gpus/r700c), built for the tests.
fn r700_lib() -> PathBuf {
    let dir = root().join("gpus/r700c");
    let target = tmp("wiiu-r700-target");
    run(relift_proc::command("cargo")
        .arg("build")
        .arg("--locked")
        .arg("-q")
        .arg("--manifest-path")
        .arg(dir.join("Cargo.toml"))
        .arg("--target-dir")
        .arg(&target));
    target.join("debug/librelift_gpu_r700c.a")
}

/// [`run_rpx_env`], linked with the R700 translator when `r700` is given,
/// so GX2 draws run on the host's Vulkan device.
fn run_rpx_with(
    name: &str,
    rpx: &[u8],
    env: &[(&str, &str)],
    r700: Option<&std::path::Path>,
) -> (String, String) {
    let (ok, out, err) = run_rpx_status(name, rpx, env, r700);
    assert!(ok, "{name} failed\n{out}{err}");
    (out, err)
}

/// A GX2 frame test's run. `None` is a skip: this host has no Vulkan loader or device (the macOS runner), so the
/// draws cannot run at all, and the run's own error says so. `RELIFT_REQUIRE_NATIVE` (set by the Linux CI jobs,
/// which install lavapipe) turns that skip into a failure, so those jobs still run every frame test.
fn run_gx2_frame(
    name: &str,
    rpx: &[u8],
    env: &[(&str, &str)],
    r700: &std::path::Path,
) -> Option<String> {
    let (ok, out, err) = run_rpx_status(name, rpx, env, Some(r700));
    let log = format!("{out}{err}");
    if ok {
        return Some(log);
    }
    let no_device = log.contains("no Vulkan loader found")
        || log.contains("gx2: draw 1: no host Vulkan device");
    assert!(
        no_device,
        "{name} failed for a reason other than a missing Vulkan device\n{log}"
    );
    assert!(
        std::env::var_os("RELIFT_REQUIRE_NATIVE").is_none(),
        "RELIFT_REQUIRE_NATIVE is set and the host has no Vulkan device (install Mesa's lavapipe):\n{log}"
    );
    eprintln!("{name}: no host Vulkan device, skipped");
    None
}

fn run_rpx_status(
    name: &str,
    rpx: &[u8],
    env: &[(&str, &str)],
    r700: Option<&std::path::Path>,
) -> (bool, String, String) {
    run_rpx_status_args(name, rpx, env, r700, &[])
}

fn run_rpx_status_args(
    name: &str,
    rpx: &[u8],
    env: &[(&str, &str)],
    r700: Option<&std::path::Path>,
    args: &[&str],
) -> (bool, String, String) {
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
    let build = tmp(if r700.is_some() {
        "wiiu-rtb-r700"
    } else {
        "wiiu-rtb"
    });
    let r700_arg = r700.map(|l| format!("R700_LIB={}", l.display()));
    let libs: Vec<PathBuf> = ["librelift_core.a", "librelift_ppc.a", "librelift_wiiu.a"]
        .iter()
        .map(|n| build.join(n))
        .collect();
    run(relift_proc::command("make")
        .arg("-C")
        .arg(&rt)
        .arg("-j8")
        .arg(format!("BUILD={}", build.display()))
        .args(&r700_arg)
        .args(&libs));
    let ldlibs = run(relift_proc::command("make")
        .arg("-s")
        .arg("-C")
        .arg(&rt)
        .args(&r700_arg)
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
    let mut cmd = relift_proc::command(&bin);
    cmd.arg(dir.join(format!("{name}.rlwu")))
        .args(args)
        .args([
            "--relift-set",
            "picture.aa=off",
            "--relift-set",
            "picture.upscaler=off",
        ])
        .env("HOME", &dir)
        .env("XDG_DATA_HOME", &dir)
        .env("XDG_CONFIG_HOME", &dir)
        .env("RELIFT_VIDEO", "headless");
    for (k, v) in env {
        cmd.env(k, v);
    }
    let out = cmd.output().expect("runs");
    (
        out.status.success(),
        String::from_utf8_lossy(&out.stdout).into_owned(),
        String::from_utf8_lossy(&out.stderr).into_owned(),
    )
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
oracle_program!(gx2_surface_layouts_are_cemus, "surfaces");

/// The RGB bytes and size of a PNG.
fn png_rgb(path: &std::path::Path) -> (u32, u32, Vec<u8>) {
    let file = std::fs::File::open(path).unwrap_or_else(|e| panic!("{}: {e}", path.display()));
    let mut dec = png::Decoder::new(std::io::BufReader::new(file));
    dec.set_transformations(png::Transformations::EXPAND | png::Transformations::STRIP_16);
    let mut r = dec.read_info().expect("a PNG");
    let mut buf = vec![0; r.output_buffer_size().expect("a size")];
    let info = r.next_frame(&mut buf).expect("a frame");
    let ch = info.color_type.samples();
    let rgb = buf[..info.buffer_size()]
        .chunks(ch)
        .flat_map(|p| [p[0], p[1], p[2]])
        .collect();
    (info.width, info.height, rgb)
}

/// `fixture/clear.c` clears a 1280x720 colour buffer to blue with GX2 and
/// shows it: the first TV frame equals Cemu's capture of the same program
/// (its F12 screenshot, the TV texture at its own size) byte for byte, and
/// the buffer layouts it prints are the ones Cemu's GX2 gives.
/// The frame tests that compare with Cemu's llvmpipe captures need Mesa's lavapipe. A host without it (macOS: Apple's
/// Vulkan is MoltenVK) reports a skip, as the native-library tests do (`RELIFT_REQUIRE_NATIVE`, set by the Linux CI
/// jobs, turns that skip into a failure).
fn no_llvmpipe_here(log: &str) -> bool {
    if log.contains("gx2: draws run on llvmpipe") {
        return false;
    }
    assert!(
        std::env::var_os("RELIFT_REQUIRE_NATIVE").is_none(),
        "RELIFT_REQUIRE_NATIVE is set and the draws did not run on llvmpipe (install Mesa's lavapipe):\n{log}"
    );
    eprintln!("skipped: the draws did not run on llvmpipe");
    true
}

#[test]
fn the_gx2_clear_frame_is_cemus() {
    let dump = tmp("wiiu-clear-dump");
    let _ = std::fs::remove_file(dump.join("tv-0001.png"));
    let got = run_rpx_env(
        "clear",
        include_bytes!("fixture/clear.rpx"),
        &[
            ("RELIFT_WIIU_FRAMES", "1"),
            ("RELIFT_WIIU_VSYNC", "free"),
            ("RELIFT_WIIU_DUMP", dump.to_str().expect("a UTF-8 path")),
        ],
    );
    assert_eq!(got, format!("{}done\n", expected("clear")));
    let ours = png_rgb(&dump.join("tv-0001.png"));
    let cemu = png_rgb(std::path::Path::new(concat!(
        env!("CARGO_MANIFEST_DIR"),
        "/tests/fixture/expected/clear-cemu-tv.png"
    )));
    assert_eq!((ours.0, ours.1), (1280, 720));
    assert_eq!((ours.0, ours.1), (cemu.0, cemu.1));
    let differ = ours
        .2
        .chunks(3)
        .zip(cemu.2.chunks(3))
        .filter(|(a, b)| a != b)
        .count();
    assert_eq!(differ, 0, "{differ} pixels differ from Cemu's frame");
}

/// Latte's colour export for GX2's RGBA8 UNORM buffers (CB_COLORn_INFO
/// BLEND_FLOAT32 0, ROUND_BY_HALF, EXPORT_NORM; gpus/r700/src/export.rs):
/// flush below 2^-15, cut to a 12-bit mantissa, clamp, `floor(x * 255 +
/// 1/2)`. Exact in f64 (a 24-bit mantissa times 255, plus 1/2).
fn latte_unorm8(bits: u32) -> u8 {
    let e = bits >> 23 & 0xff;
    if e == 255 && bits & 0x7f_ffff != 0 {
        return 0;
    }
    let b = if e < 0x70 { bits & 0x8000_0000 } else { bits } & !0x7ff;
    let x = f64::from(f32::from_bits(b)).clamp(0.0, 1.0);
    (x * 255.0 + 0.5).floor() as u8
}

/// What Cemu on llvmpipe gives the same float: `x * 255` in fp32 (which
/// rounds 227.49999 to 227.5), then rounded to nearest.
fn host_unorm8(bits: u32) -> u8 {
    let x = f32::from_bits(bits).clamp(0.0, 1.0);
    (x * 255.0).round() as u8
}

/// Compares relift's frame with Cemu's where Cemu hands the full float to
/// the host's UNORM conversion and relift applies Latte's documented rule:
/// using the exported floats the run kept (`RELIFT_WIIU_EXPORT_RAW`, the TV
/// buffer's file: the largest), every covered pixel must be the rule's
/// result, and every pixel that differs from Cemu must differ only in
/// channels where the rule and round-to-nearest of the same float differ,
/// with Cemu holding the latter. The number of differing pixels.
fn differing_by_the_export_rule(
    ours: &(u32, u32, Vec<u8>),
    cemu: &(u32, u32, Vec<u8>),
    raw_dir: &std::path::Path,
) -> usize {
    assert_eq!((ours.0, ours.1), (cemu.0, cemu.1));
    let raw = std::fs::read_dir(raw_dir)
        .expect("the raw export folder")
        .filter_map(Result::ok)
        .filter(|e| e.file_name().to_string_lossy().starts_with("raw-"))
        .max_by_key(|e| e.metadata().map(|m| m.len()).unwrap_or(0))
        .expect("a raw export file");
    let raw = std::fs::read(raw.path()).expect("reads");
    let (w, h) = (ours.0 as usize, ours.1 as usize);
    // The buffer's pitch: the width in 32-pixel steps (1920, and 864 for
    // the GamePad's 854), rows past the height padding the tiling.
    let pitch = w.next_multiple_of(32);
    assert!(
        raw.len() >= pitch * h * 16,
        "raw exports of {} bytes",
        raw.len()
    );
    let word = |x: usize, y: usize, c: usize| {
        let a = ((y * pitch + x) * 4 + c) * 4;
        u32::from_le_bytes(raw[a..a + 4].try_into().expect("4 bytes"))
    };
    let mut n = 0;
    for y in 0..h {
        for x in 0..w {
            let p = (y * w + x) * 3;
            let covered = (0..4).any(|c| word(x, y, c) != u32::MAX);
            for c in 0..3 {
                let (o, k) = (ours.2[p + c], cemu.2[p + c]);
                if covered {
                    let b = word(x, y, c);
                    assert_eq!(o, latte_unorm8(b), "({x},{y}) channel {c}: {b:#010x}");
                    if o != k {
                        assert_eq!(k, host_unorm8(b), "({x},{y}) channel {c}: {b:#010x}");
                    }
                } else {
                    assert_eq!(o, k, "({x},{y}) channel {c}: no draw wrote it");
                }
            }
            n += usize::from(ours.2[p..p + 3] != cemu.2[p..p + 3]);
        }
    }
    n
}

/// wut's gx2_triangle sample (devkitPro wiiu-examples, public domain),
/// drawn by its own fetch shader and programs through the R700 translator:
/// TV frame 46 is Cemu's F12 capture (a frame whose animated colours are
/// frame 46's) when both run on llvmpipe (Cemu's OpenGL, relift's Vulkan),
/// except in the 47,363 pixels where Latte's documented colour export
/// (the 12-bit mantissa cut) gives one level less than the host's
/// conversion Cemu uses; each is checked against the rule. The frame is
/// 1920x1080, the TV mode Cemu reports.
#[test]
fn the_gx2_triangle_frame_is_cemus() {
    let dump = tmp("wiiu-tri-dump");
    let _ = std::fs::remove_file(dump.join("tv-0046.png"));
    let content = concat!(env!("CARGO_MANIFEST_DIR"), "/tests/fixture/gx2_triangle");
    let lib = r700_lib();
    let Some(log) = run_gx2_frame(
        "gx2_triangle",
        include_bytes!("fixture/gx2_triangle/gx2_triangle.rpx"),
        &[
            ("RELIFT_WIIU_FRAMES", "46"),
            ("RELIFT_WIIU_DUMP_FRAMES", "46"),
            ("RELIFT_WIIU_VSYNC", "free"),
            ("RELIFT_WIIU_CONTENT", content),
            ("RELIFT_VK_DEVICE", "llvmpipe"),
            ("RELIFT_WIIU_DUMP", dump.to_str().expect("a UTF-8 path")),
            (
                "RELIFT_WIIU_EXPORT_RAW",
                dump.to_str().expect("a UTF-8 path"),
            ),
        ],
        &lib,
    ) else {
        return;
    };
    // A host without llvmpipe falls back to its GPU, whose interpolation
    // differs in the last bit: the comparison holds only for llvmpipe.
    if no_llvmpipe_here(&log) {
        return;
    }
    assert!(
        log.contains("gx2: draws run on llvmpipe"),
        "the draws did not run on llvmpipe (install Mesa's lavapipe):\n{log}"
    );
    let ours = png_rgb(&dump.join("tv-0046.png"));
    let cemu = png_rgb(std::path::Path::new(concat!(
        env!("CARGO_MANIFEST_DIR"),
        "/tests/fixture/expected/gx2_triangle-cemu-tv-46.png"
    )));
    assert_eq!((ours.0, ours.1), (1920, 1080));
    let n = differing_by_the_export_rule(&ours, &cemu, &dump);
    assert_eq!(n, 47363, "{n} pixels differ from Cemu's frame");
}

/// wut's gx2_gyro_cube sample: an indexed cube (36 big-endian 16-bit
/// indices), its model-view-projection matrix in the vertex constant file
/// and a FLOAT_R32 depth buffer with the LESS test. With a still GamePad
/// every frame is the same; TV frame 2 on llvmpipe is Cemu's F12 capture
/// except in the 15,291 pixels Latte's colour export rule moves (each
/// checked against the rule).
#[test]
fn the_gx2_gyro_cube_frame_is_cemus() {
    let dump = tmp("wiiu-cube-dump");
    let _ = std::fs::remove_file(dump.join("tv-0002.png"));
    let content = concat!(env!("CARGO_MANIFEST_DIR"), "/tests/fixture/gx2_gyro_cube");
    let lib = r700_lib();
    let Some(log) = run_gx2_frame(
        "gx2_gyro_cube",
        include_bytes!("fixture/gx2_gyro_cube/gx2_gyro_cube.rpx"),
        &[
            ("RELIFT_WIIU_FRAMES", "2"),
            ("RELIFT_WIIU_DUMP_FRAMES", "2"),
            ("RELIFT_WIIU_VSYNC", "free"),
            ("RELIFT_WIIU_CONTENT", content),
            ("RELIFT_VK_DEVICE", "llvmpipe"),
            ("RELIFT_WIIU_DUMP", dump.to_str().expect("a UTF-8 path")),
            (
                "RELIFT_WIIU_EXPORT_RAW",
                dump.to_str().expect("a UTF-8 path"),
            ),
        ],
        &lib,
    ) else {
        return;
    };
    if no_llvmpipe_here(&log) {
        return;
    }
    assert!(
        log.contains("gx2: draws run on llvmpipe"),
        "the draws did not run on llvmpipe (install Mesa's lavapipe):\n{log}"
    );
    let ours = png_rgb(&dump.join("tv-0002.png"));
    let cemu = png_rgb(std::path::Path::new(concat!(
        env!("CARGO_MANIFEST_DIR"),
        "/tests/fixture/expected/gx2_gyro_cube-cemu-tv.png"
    )));
    assert_eq!((ours.0, ours.1), (1920, 1080));
    let n = differing_by_the_export_rule(&ours, &cemu, &dump);
    assert_eq!(n, 15291, "{n} pixels differ from Cemu's frame");
}

/// `fixture/gx2_cull/main.c` (built from wut's gx2_triangle sample): four
/// quadrants, each drawing a red triangle counter-clockwise in clip space
/// and a green one clockwise, under GX2SetCullOnlyControl front CCW / CW
/// with back / front culling. Cemu keeps red top left, green top right,
/// green bottom left and red bottom right, with clip-space y up the
/// screen: PA_SU_SC_MODE_CNTL.FACE 0 makes a triangle counter-clockwise on
/// screen the front one. TV frame 2 on llvmpipe equals Cemu's F12 capture
/// in every pixel (flat colours, which the colour export rule keeps).
#[test]
fn the_gx2_cull_frame_is_cemus() {
    let dump = tmp("wiiu-cull-dump");
    let _ = std::fs::remove_file(dump.join("tv-0002.png"));
    let content = concat!(env!("CARGO_MANIFEST_DIR"), "/tests/fixture/gx2_cull");
    let lib = r700_lib();
    let Some(log) = run_gx2_frame(
        "gx2_cull",
        include_bytes!("fixture/gx2_cull/gx2_cull.rpx"),
        &[
            ("RELIFT_WIIU_FRAMES", "2"),
            ("RELIFT_WIIU_DUMP_FRAMES", "2"),
            ("RELIFT_WIIU_VSYNC", "free"),
            ("RELIFT_WIIU_CONTENT", content),
            ("RELIFT_VK_DEVICE", "llvmpipe"),
            ("RELIFT_WIIU_DUMP", dump.to_str().expect("a UTF-8 path")),
            (
                "RELIFT_WIIU_EXPORT_RAW",
                dump.to_str().expect("a UTF-8 path"),
            ),
        ],
        &lib,
    ) else {
        return;
    };
    if no_llvmpipe_here(&log) {
        return;
    }
    assert!(
        log.contains("gx2: draws run on llvmpipe"),
        "the draws did not run on llvmpipe (install Mesa's lavapipe):\n{log}"
    );
    let ours = png_rgb(&dump.join("tv-0002.png"));
    let cemu = png_rgb(std::path::Path::new(concat!(
        env!("CARGO_MANIFEST_DIR"),
        "/tests/fixture/expected/gx2_cull-cemu-tv.png"
    )));
    assert_eq!((ours.0, ours.1), (1920, 1080));
    let n = differing_by_the_export_rule(&ours, &cemu, &dump);
    assert_eq!(n, 0, "{n} pixels differ from Cemu's frame");
}

/// `fixture/gx2_blend/main.c`: four vertical strips drawn over a cleared TV
/// (0.2, 0.4, 0.6, 1) with CB blending on target 0: red at alpha 1/2 and
/// green at alpha 1/4 under SRC_ALPHA / INV_SRC_ALPHA, white at alpha 1/2
/// under ONE / ONE (alpha SRC_ALPHA / ZERO), white under BLEND_FACTOR / ZERO
/// with the constant (1/4, 1/2, 3/4, 1). The guide gives no blend-unit
/// precision, so relift blends on the host GPU (approximate): this compares
/// TV frame 2 on llvmpipe with Cemu's F12 capture (Cemu blends on its host
/// too) and reports the per-channel difference; it is not required to be 0.
#[test]
fn the_gx2_blend_frame_is_close_to_cemus() {
    let dump = tmp("wiiu-blend-dump");
    let _ = std::fs::remove_file(dump.join("tv-0002.png"));
    let content = concat!(env!("CARGO_MANIFEST_DIR"), "/tests/fixture/gx2_blend");
    let lib = r700_lib();
    let Some(log) = run_gx2_frame(
        "gx2_blend",
        include_bytes!("fixture/gx2_blend/gx2_blend.rpx"),
        &[
            ("RELIFT_WIIU_FRAMES", "2"),
            ("RELIFT_WIIU_DUMP_FRAMES", "2"),
            ("RELIFT_WIIU_VSYNC", "free"),
            ("RELIFT_WIIU_CONTENT", content),
            ("RELIFT_VK_DEVICE", "llvmpipe"),
            ("RELIFT_WIIU_DUMP", dump.to_str().expect("a UTF-8 path")),
        ],
        &lib,
    ) else {
        return;
    };
    if no_llvmpipe_here(&log) {
        return;
    }
    assert!(
        log.contains("gx2: draws run on llvmpipe"),
        "the draws did not run on llvmpipe (install Mesa's lavapipe):\n{log}"
    );
    let ours = png_rgb(&dump.join("tv-0002.png"));
    let cemu = png_rgb(std::path::Path::new(concat!(
        env!("CARGO_MANIFEST_DIR"),
        "/tests/fixture/expected/gx2_blend-cemu-tv.png"
    )));
    assert_eq!((ours.0, ours.1), (cemu.0, cemu.1));
    // Per channel: pixels that differ and the largest difference.
    let mut differ = [0usize; 3];
    let mut worst = [0u8; 3];
    let mut pixels = 0usize;
    for (a, b) in ours.2.chunks(3).zip(cemu.2.chunks(3)) {
        pixels += usize::from(a != b);
        for c in 0..3 {
            let d = a[c].abs_diff(b[c]);
            differ[c] += usize::from(d != 0);
            worst[c] = worst[c].max(d);
        }
    }
    eprintln!(
        "gx2_blend vs Cemu: {pixels} of {} pixels differ; per channel R/G/B differing {differ:?}, largest difference {worst:?}",
        ours.2.len() / 3
    );
    // Both blend on a host GPU's float-to-UNORM path: a rounding step.
    assert!(
        worst.iter().all(|&w| w <= 1),
        "blending differs from Cemu by more than one step: {worst:?}"
    );
}
