//! The spike programs as emitted C: each test DOL is lifted by
//! [`relift_gc::program::lift`] (discovery from the entry with the Gekko
//! frontend, the C emitter with the GameCube address map), compiled with
//! clang against the runtime's GameCube program (`runtime/guests/gc/run`,
//! built by `make` into a scratch folder), run to its halt, and its debug
//! UART output compared with the same expected lines the interpreter test
//! checks (`uart-dolphin.txt`, `ps-expected.txt`). Skipped with a note when
//! clang or make is not on `PATH`.
//!
//! By default it runs uart, ps, sup, midrun and pe (a few minutes, for CI).
//! `RELIFT_GC_EMITTED` names the DOLs to run instead, comma-separated; the
//! libogc hello (`hello`, about 20 minutes: its emitted C is large while
//! every instruction ends in a sync point) is run by hand that way, as
//! `guests/gc/README.md` says.

use std::path::{Path, PathBuf};

const UART: &[u8] = include_bytes!("../../formats/tests/prog/uart.dol");
const UART_DOLPHIN: &str = include_str!("../../formats/tests/prog/uart-dolphin.txt");
const PS: &[u8] = include_bytes!("../../formats/tests/prog/ps.dol");
const PS_EXPECTED: &str = include_str!("../../formats/tests/prog/ps-expected.txt");
const SUP: &[u8] = include_bytes!("../../formats/tests/prog/sup.dol");
const SUP_DOLPHIN: &str = include_str!("../../formats/tests/prog/sup-dolphin-interp.txt");
const PE: &[u8] = include_bytes!("../../formats/tests/prog/pe.dol");
const PE_EXPECTED: &str = include_str!("../../formats/tests/prog/pe-expected.txt");
const MIDRUN: &[u8] = include_bytes!("../../formats/tests/prog/midrun.dol");
const MIDRUN_EXPECTED: &str = include_str!("../../formats/tests/prog/midrun-expected.txt");
const PINGPONG: &[u8] = include_bytes!("../../formats/tests/prog/pingpong.dol");
const PINGPONG_DOLPHIN: &str = include_str!("../../formats/tests/prog/pingpong-dolphin.txt");
const LESSON08: &[u8] = include_bytes!("../../formats/tests/prog/lesson08.dol");
/// A Wii homebrew with libogc's full start-up; `build-wii-boot.sh` builds it from `wiiboot.c`.
const WIIBOOT: &[u8] = include_bytes!("../../formats/tests/prog/wiiboot.dol");
/// A Wii GX homebrew drawing a quad whose vertex colour is an indexed array in
/// MEM2; `build-wii-gx.sh` builds it from `gxmem2.c`.
const GXMEM2: &[u8] = include_bytes!("../../formats/tests/prog/gxmem2.dol");
/// A Wii WPAD probe with libogc's full start-up; `build-wpad.sh` builds it from `wpad.c`.
const WPAD: &[u8] = include_bytes!("../../formats/tests/prog/wpad.dol");
/// Held A, the pointer, the Nunchuk stick right with C, then HOME (frames are the guest's vsyncs).
const WPAD_SCRIPT: &str = "600+30:p1.wii_a,700:mouse.x=0.25,700:mouse.y=0.5,750:mouse.x=0.75,750:mouse.y=0.75,800+60:p1.wii_stick_x=1,800+60:p1.wii_c,1000+30:p1.wii_home";
/// Dolphin 2609's software renderer, frame dumps 1 and 60 of lesson08 (640x528
/// RGB: its dump stretches the 480-line XFB to the EFB's 528 lines).
const LESSON08_DOLPHIN_1: &[u8] =
    include_bytes!("../../formats/tests/prog/lesson08-dolphin-frame1.png");
const LESSON08_DOLPHIN_60: &[u8] =
    include_bytes!("../../formats/tests/prog/lesson08-dolphin-frame60.png");
const HELLO: &[u8] = include_bytes!("../../formats/tests/prog/hello.dol");
const HELLO_DOLPHIN: &str = include_str!("../../formats/tests/prog/hello-dolphin.txt");

/// The macOS deployment target of every object in the test links.
const DEPLOYMENT_TARGET: &str = "14.0";

fn root() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR")).join("../../..")
}

/// A scratch folder under the target dir, emptied.
fn scratch(name: &str) -> PathBuf {
    let base = std::env::var_os("CARGO_TARGET_DIR")
        .map_or_else(|| root().join("target"), PathBuf::from)
        .join("gc-emitted")
        .join(name);
    let _ = std::fs::remove_dir_all(&base);
    std::fs::create_dir_all(&base).expect("the scratch folder is creatable");
    base
}

/// Runs a GPU program with a deadline: a program that never gets its frames (no Vulkan device found) must fail
/// the test, not hold the job until its time limit. On macOS the Vulkan loader is where Homebrew puts it, which
/// dlopen does not search.
fn run_gpu(cmd: &mut std::process::Command, what: &str) {
    if cfg!(target_os = "macos") && Path::new("/opt/homebrew/lib").is_dir() {
        cmd.env("DYLD_FALLBACK_LIBRARY_PATH", "/opt/homebrew/lib");
    }
    let mut child = cmd
        .stdout(std::process::Stdio::piped())
        .stderr(std::process::Stdio::piped())
        .spawn()
        .unwrap_or_else(|e| panic!("{what}: {e}"));
    let start = std::time::Instant::now();
    let status = loop {
        if let Some(s) = child.try_wait().expect("polls the program") {
            break s;
        }
        if start.elapsed() > std::time::Duration::from_secs(300) {
            let _ = child.kill();
            let out = child.wait_with_output().expect("collects the output");
            panic!(
                "{what}: no frames after 300 s (is a Vulkan loader found?):\n{}",
                String::from_utf8_lossy(&out.stderr)
            );
        }
        std::thread::sleep(std::time::Duration::from_millis(200));
    };
    let out = child.wait_with_output().expect("collects the output");
    assert!(
        status.success(),
        "{what} failed:\n{}{}",
        String::from_utf8_lossy(&out.stdout),
        String::from_utf8_lossy(&out.stderr)
    );
}

fn run_ok(cmd: &mut std::process::Command, what: &str) {
    let out = cmd.output().unwrap_or_else(|e| panic!("{what}: {e}"));
    assert!(
        out.status.success(),
        "{what} failed:\n{}{}",
        String::from_utf8_lossy(&out.stdout),
        String::from_utf8_lossy(&out.stderr)
    );
}

/// The runtime's libraries for the GameCube program, built once per test
/// run into `<scratch>/rt`.
fn runtime(build: &Path) -> Vec<PathBuf> {
    runtime_with_flags(build, &[])
}

fn runtime_with_flags(build: &Path, cflags: &[&str]) -> Vec<PathBuf> {
    let libs = [
        "librelift_gc_run.a",
        "librelift_gc.a",
        "librelift_ppc.a",
        "librelift_core.a",
    ];
    let targets: Vec<String> = libs
        .iter()
        .map(|l| build.join(l).display().to_string())
        .collect();
    let mut make = relift_proc::command("make");
    make.current_dir(root().join("runtime"))
        .arg("-j8")
        .arg(format!("BUILD={}", build.display()));
    if !cflags.is_empty() {
        make.arg(format!("CFLAGS={}", cflags.join(" ")));
    }
    run_ok(make.args(&targets), "make (the runtime)");
    libs.iter().map(|l| build.join(l)).collect()
}

fn runtime_ldlibs() -> Vec<String> {
    if !cfg!(target_os = "macos") {
        return vec!["-lpthread".into(), "-lm".into()];
    }
    let output = relift_proc::command("make")
        .current_dir(root().join("runtime"))
        .args(["-s", "print-ldlibs"])
        .output()
        .expect("make prints the runtime link flags");
    assert!(
        output.status.success(),
        "make print-ldlibs failed: {}",
        String::from_utf8_lossy(&output.stderr)
    );
    String::from_utf8(output.stdout)
        .expect("runtime link flags are UTF-8")
        .split_whitespace()
        .map(str::to_owned)
        .collect()
}

const MAIN_C: &str = r#"
#include "gcmain.h"
extern const rl_unit rl_gc_unit;
extern const unsigned char rl_gc_dol[];
extern const unsigned long rl_gc_dol_len;
extern const rl_gc_code_region rl_gc_traced[];
extern const uint32_t rl_gc_traced_count;
int main(int argc, char **argv)
{
    const rl_unit *units[] = {&rl_gc_unit};
    rl_gc_program p = {units, 1, rl_gc_dol, rl_gc_dol_len, rl_gc_traced, rl_gc_traced_count, RL_GC_GAMECUBE};
    return rl_gc_main(&p, argc, argv);
}
"#;

/// Lifts `dol`, builds the program in `dir` and runs it; gives its UART
/// lines.
fn build_and_run(
    cc: &Path,
    dol: &[u8],
    dir: &Path,
    rt: &[PathBuf],
    extra: &[String],
) -> Vec<String> {
    let exe = build(cc, dol, dir, rt, extra);
    let t1 = std::time::Instant::now();
    let uart = dir.join("uart.txt");
    run_ok(
        relift_proc::command(&exe).arg("--uart").arg(&uart),
        "the program",
    );
    eprintln!("run {:.1}s", t1.elapsed().as_secs_f64());
    let text = std::fs::read(&uart).expect("the UART output");
    String::from_utf8_lossy(&text)
        .split(['\r', '\n'])
        .filter(|l| !l.is_empty())
        .map(str::to_owned)
        .collect()
}

/// A devkitPPC build from source, using libogc's Wii cache routines.
#[test]
#[ignore = "requires devkitPPC and Wii libogc"]
fn wii_mem2_timer() {
    let dir = scratch("wii-mem2");
    run_ok(
        relift_proc::command("sh")
            .arg(root().join("guests/gc/formats/tests/prog/build-wii.sh"))
            .arg(&dir),
        "Wii libogc probe",
    );
    let dol = std::fs::read(dir.join("wii.dol")).expect("Wii DOL");
    let main = MAIN_C.replace("RL_GC_GAMECUBE", "RL_GC_WII");
    let cc = relift_build::find_tool("clang").expect("clang");
    let exe = build_with_main(&cc, &dol, &dir, &runtime(&dir), &[], &main, &[]);
    let uart = dir.join("uart.txt");
    run_gpu(
        relift_proc::command(exe).arg("--uart").arg(&uart),
        "Wii probe",
    );
    assert_eq!(
        std::fs::read(uart).expect("UART"),
        b"Wii main: MEM2 timer ok, IOS fs di ok\r"
    );
}

/// A Wii homebrew built with libogc's ordinary start-up (`wiiboot.c`, built by
/// `build-wii-boot.sh`): crt0, the IOS reload, ES title queries, the SYSCONF
/// read through ISFS, LWP threads, VIDEO_Init and WPAD_Init (libbte's HCI and
/// L2CAP over the USB Bluetooth endpoints). It draws colour bars over a grey
/// ramp into the external framebuffer; the test checks the UART report and
/// each bar's colour in the scanned-out field against the BT.601 decode of
/// the YUY2 words the program writes. Skipped with a note when there is no
/// clang, make or Vulkan device. `RELIFT_GC_WIIBOOT_OUT` names a folder to
/// leave the PNGs in.
#[test]
fn wii_libogc_boots_through_ios_and_draws_a_frame() {
    let Some(cc) = relift_build::find_tool("clang") else {
        eprintln!("skipped: no clang on PATH");
        return;
    };
    if relift_build::find_tool("make").is_none() || relift_build::find_tool("vulkaninfo").is_none()
    {
        eprintln!("skipped: no make or no vulkaninfo (no Vulkan device to render on)");
        return;
    }
    let base = scratch("wii-boot");
    let rt = runtime(&base.join("rt"));
    let lib = flipperc(&base);
    let dir = base.join("prog");
    std::fs::create_dir_all(&dir).expect("the program folder is creatable");
    let main = MAIN_C.replace("RL_GC_GAMECUBE", "RL_GC_WII");
    let exe = build_with_main(&cc, WIIBOOT, &dir, &rt, &gpu_link(&lib), &main, &[]);
    let out =
        std::env::var_os("RELIFT_GC_WIIBOOT_OUT").map_or_else(|| dir.join("frames"), PathBuf::from);
    std::fs::create_dir_all(&out).expect("the frame folder is creatable");
    let uart = dir.join("uart.txt");
    let save = dir.join("save");
    let mut cmd = relift_proc::command(&exe);
    cmd.env("RELIFT_GC_DUMP", format!("{}:30", out.display()))
        .env("RELIFT_SAVE", &save)
        .env("RELIFT_GC_FRAMES", "30")
        .arg("--uart")
        .arg(&uart);
    run_gpu(&mut cmd, "Wii libogc homebrew");
    let text = String::from_utf8_lossy(&std::fs::read(&uart).expect("UART")).replace('\r', "\n");
    for want in [
        "wiiboot: ios 58 rev",
        "wiiboot: es title 0 ",
        "wiiboot: sysconf 0 ",
        "wiiboot: wpad init 0",
        // 480p: SYSCONF's progressive scan on, the component cable in, so libogc picks TVNtsc480Prog (mode 2).
        "wiiboot: video progressive 1 component 1 mode 2 640x480",
        "wiiboot: net init -",
        "wiiboot: frame drawn",
    ] {
        assert!(text.contains(want), "{want:?} missing from:\n{text}");
    }
    let png = std::fs::read(out.join("gc-frame-30.png"))
        .unwrap_or_else(|_| panic!("no frame 30 in {}", out.display()));
    let (w, h, rgb) = read_png(&png);
    assert_eq!((w, h), (640, 480));
    // The YUY2 words of wiiboot.c's bars (Y0 Cb Y1 Cr), white to black.
    const BARS: [u32; 8] = [
        0xeb80_eb80,
        0xd210_d292,
        0xaaa5_aa10,
        0x903a_9022,
        0x6acc_6adc,
        0x5155_51ef,
        0x29f0_296e,
        0x1080_1080,
    ];
    for (i, word) in BARS.iter().enumerate() {
        let [y, cb, _, cr] = word.to_be_bytes().map(f64::from);
        let l = 1.164 * (y - 16.0);
        let want = [
            l + 1.596 * (cr - 128.0),
            l - 0.392 * (cb - 128.0) - 0.813 * (cr - 128.0),
            l + 2.017 * (cb - 128.0),
        ]
        .map(|v| v.clamp(0.0, 255.0));
        let at = (100 * w + i * 80 + 40) * 3;
        let got = &rgb[at..at + 3];
        for c in 0..3 {
            assert!(
                (f64::from(got[c]) - want[c]).abs() <= 3.0,
                "bar {i}: {got:?}, want {want:?}"
            );
        }
    }
}

/// A Wii game keeps vertex arrays, display lists and textures in MEM2: the GX
/// front end must read them there (`gxmem2.c` draws a red quad whose colour
/// is an indexed attribute in the MEM2 arena; read from MEM1 alone it is
/// black). Skipped with a note when there is no clang, make or Vulkan device.
#[test]
fn wii_gx_reads_a_vertex_array_in_mem2() {
    let Some(cc) = relift_build::find_tool("clang") else {
        eprintln!("skipped: no clang on PATH");
        return;
    };
    if relift_build::find_tool("make").is_none() || relift_build::find_tool("vulkaninfo").is_none()
    {
        eprintln!("skipped: no make or no vulkaninfo (no Vulkan device to render on)");
        return;
    }
    let base = scratch("wii-gxmem2");
    let rt = runtime(&base.join("rt"));
    let lib = flipperc(&base);
    let dir = base.join("prog");
    std::fs::create_dir_all(&dir).expect("the program folder is creatable");
    let main = MAIN_C.replace("RL_GC_GAMECUBE", "RL_GC_WII");
    let exe = build_with_main(&cc, GXMEM2, &dir, &rt, &gpu_link(&lib), &main, &[]);
    let out = dir.join("frames");
    std::fs::create_dir_all(&out).expect("the frame folder is creatable");
    let uart = dir.join("uart.txt");
    let mut cmd = relift_proc::command(&exe);
    cmd.env("RELIFT_GC_DUMP", format!("{}:30", out.display()))
        .env("RELIFT_SAVE", dir.join("save"))
        .env("RELIFT_GC_FRAMES", "30")
        .arg("--uart")
        .arg(&uart);
    run_gpu(&mut cmd, "Wii GX MEM2 homebrew");
    let text = String::from_utf8_lossy(&std::fs::read(&uart).expect("UART")).replace('\r', "\n");
    assert!(
        text.contains("gxmem2: colours at 1"),
        "the array is in MEM2:\n{text}"
    );
    assert!(text.contains("gxmem2: drawn"), "{text}");
    let png = std::fs::read(out.join("gc-frame-30.png"))
        .unwrap_or_else(|_| panic!("no frame 30 in {}", out.display()));
    let (w, _, rgb) = read_png(&png);
    let at = (240 * w + 320) * 3;
    let centre = &rgb[at..at + 3];
    assert!(
        centre[0] > 200 && centre[1] < 40 && centre[2] < 40,
        "the quad's centre is red, got {centre:?}"
    );
    let corner = &rgb[(20 * w + 20) * 3..(20 * w + 20) * 3 + 3];
    assert!(
        corner.iter().all(|&c| c < 40),
        "outside the quad is the black clear, got {corner:?}"
    );
}

/// libogc's WPAD stack (wiiuse over libbte on the IOS Bluetooth device) reading
/// the Wii Remote model (`wpad.c`, built by `build-wpad.sh`): an input script
/// holds A, points the IR pointer, pushes the Nunchuk stick and C, then
/// HOME, and the program prints each change through the UART.
#[test]
fn wii_wpad_reads_buttons_ir_and_the_nunchuk() {
    let Some(cc) = relift_build::find_tool("clang") else {
        eprintln!("skipped: no clang on PATH");
        return;
    };
    if relift_build::find_tool("make").is_none() || relift_build::find_tool("vulkaninfo").is_none()
    {
        eprintln!("skipped: no make or no vulkaninfo (no Vulkan device to render on)");
        return;
    }
    let base = scratch("wii-wpad");
    let rt = runtime(&base.join("rt"));
    let lib = flipperc(&base);
    let dir = base.join("prog");
    std::fs::create_dir_all(&dir).expect("the program folder is creatable");
    let main = MAIN_C.replace("RL_GC_GAMECUBE", "RL_GC_WII");
    let exe = build_with_main(&cc, WPAD, &dir, &rt, &gpu_link(&lib), &main, &[]);
    let script = std::env::var("RELIFT_GC_WPAD_SCRIPT").unwrap_or_else(|_| WPAD_SCRIPT.into());
    // The console's sensor bar above the screen, then below it: the pointer covers the picture both ways.
    for bar in ["above", "below"] {
        let uart = dir.join(format!("uart-{bar}.txt"));
        run_gpu(
            relift_proc::command(&exe)
                .env("RELIFT_INPUT_SCRIPT", &script)
                .env("RELIFT_WII_SENSOR_BAR", bar)
                .env("RELIFT_SAVE", dir.join(format!("save-{bar}")))
                .env("RELIFT_GC_FRAMES", "1200")
                .arg("--uart")
                .arg(&uart),
            "Wii WPAD probe",
        );
        let text =
            String::from_utf8_lossy(&std::fs::read(&uart).expect("UART")).replace('\r', "\n");
        check_wpad(&text);
    }
}

/// The WPAD probe's report for [`WPAD_SCRIPT`].
fn check_wpad(text: &str) {
    let lines: Vec<&str> = text.lines().collect();
    let pos = |want: &str| {
        lines
            .iter()
            .position(|l| l.starts_with(want))
            .unwrap_or_else(|| panic!("{want:?} missing from:\n{text}"))
    };
    pos("wpad init 0");
    pos("connected at ");
    // A (0x0008) held, then released; HOME (0x0080) ends the program.
    let a = pos("buttons 0008");
    let home = pos("buttons 0080");
    assert!(a < home && pos("wpad done") > home, "out of order:\n{text}");
    // The pointer at (1/4, 1/2), then (3/4, 3/4) of the picture: wiiuse's 560x420 pointer (which allows for
    // the sensor bar's place) lands at (140, 210), then (420, 315). After a move its smoothing can settle
    // exactly SMOOTH_IR_RADIUS (8) short of a dot pair that never jitters (`d < radius` never holds at 8),
    // so the second point is allowed 12 units.
    let ir: Vec<(i32, i32)> = lines
        .iter()
        .filter_map(|l| l.strip_prefix("ir 1 "))
        .map(|v| {
            let mut n = v.split(' ').map(|n| n.parse::<i32>().expect("a number"));
            (n.next().expect("x"), n.next().expect("y"))
        })
        .collect();
    let near = |x: i32, y: i32, d: i32| {
        ir.iter()
            .any(|p| (p.0 - x).abs() <= d && (p.1 - y).abs() <= d)
    };
    assert!(
        near(140, 210, 4) && near(420, 315, 12),
        "IR {ir:?}:\n{text}"
    );
    // The Nunchuk stick pushed right (x near 255 from 128) with C (0x02) held.
    let pushed = lines.iter().any(|l| {
        let v: Vec<&str> = l
            .strip_prefix("nunchuk ")
            .map_or_else(Vec::new, |r| r.split(' ').collect());
        v.len() == 3 && v[0].parse::<i32>().is_ok_and(|x| x > 220) && v[2] == "02"
    });
    assert!(pushed, "no Nunchuk stick right with C:\n{text}");
}

/// Links the objects an earlier [`build`] left in `dir/obj` again.
fn link_only(cc: &Path, dir: &Path, rt: &[PathBuf], extra: &[String]) -> PathBuf {
    let mut objs: Vec<PathBuf> = std::fs::read_dir(dir.join("obj"))
        .expect("the object folder")
        .map(|e| e.expect("an entry").path())
        .collect();
    objs.sort();
    let exe = dir.join("prog");
    let mut cmd = relift_proc::command(cc);
    cmd.args(&objs)
        .args(rt)
        .args(extra)
        .args(runtime_ldlibs())
        .arg("-o")
        .arg(&exe);
    run_ok(&mut cmd, "clang (relinking the program)");
    exe
}

/// Lifts `dol` and builds the program in `dir`, linking `rt` and `extra`
/// (more libraries and flags); gives the executable.
fn build(cc: &Path, dol: &[u8], dir: &Path, rt: &[PathBuf], extra: &[String]) -> PathBuf {
    build_with_main(cc, dol, dir, rt, extra, MAIN_C, &[])
}

fn build_with_main(
    cc: &Path,
    dol: &[u8],
    dir: &Path,
    rt: &[PathBuf],
    extra: &[String],
    main: &str,
    cflags: &[&str],
) -> PathBuf {
    let t0 = std::time::Instant::now();
    let lifted = relift_gc::program::lift(dol).expect("a DOL");
    let t_lift = t0.elapsed();
    assert!(
        lifted.failures.is_empty(),
        "instructions that do not lift: {:#x?}",
        lifted.failures
    );
    assert_eq!(lifted.output.undefined, 0, "every instruction is expressed");
    let mut sources = Vec::new();
    for f in &lifted.output.files {
        let p = dir.join(&f.name);
        relift_cache::write_if_changed(&p, f.text.as_bytes()).expect("writes the emitted C");
        if f.name.ends_with(".c") {
            sources.push(p);
        }
    }
    let mut dol_c = String::from("const unsigned char rl_gc_dol[] = {");
    for b in dol {
        dol_c.push_str(&format!("{b},"));
    }
    dol_c.push_str(&format!(
        "}};\nconst unsigned long rl_gc_dol_len = {}ul;\n",
        dol.len()
    ));
    for (name, text) in [("main.c", main), ("dol.c", dol_c.as_str())] {
        let p = dir.join(name);
        relift_cache::write_if_changed(&p, text.as_bytes()).expect("writes the harness");
        sources.push(p);
    }
    let rtd = root().join("runtime");
    let exe = dir.join("prog");
    let incs: Vec<String> = [
        "core/include",
        "core",
        "cpus/ppc/include",
        "cpus/ppc",
        "guests/gc",
        "guests/gc/run",
        "guests/gc/run/include",
    ]
    .iter()
    .map(|i| format!("-I{}", rtd.join(i).display()))
    .chain(std::iter::once(format!("-I{}", dir.display())))
    .collect();
    // Each source to an object of its own, in parallel and kept: the next
    // build of the same program (a new GPU library, say) only relinks.
    let objdir = dir.join("obj");
    std::fs::create_dir_all(&objdir).expect("the object folder");
    let next = std::sync::atomic::AtomicUsize::new(0);
    let jobs = std::thread::available_parallelism().map_or(4, usize::from);
    let objs: Vec<PathBuf> = sources
        .iter()
        .map(|s| {
            objdir.join(
                s.file_name()
                    .expect("a file")
                    .to_string_lossy()
                    .replace(".c", ".o"),
            )
        })
        .collect();
    let t1 = std::time::Instant::now();
    std::thread::scope(|sc| {
        for _ in 0..jobs {
            sc.spawn(|| {
                loop {
                    let k = next.fetch_add(1, std::sync::atomic::Ordering::SeqCst);
                    let Some(src) = sources.get(k) else { break };
                    let obj = &objs[k];
                    let fresh = match (std::fs::metadata(src), std::fs::metadata(obj)) {
                        (Ok(s), Ok(o)) => o.modified().ok() >= s.modified().ok(),
                        _ => false,
                    };
                    if fresh {
                        continue;
                    }
                    let mut cmd = relift_proc::command(cc);
                    cmd.args([
                        "-std=c11",
                        "-O1",
                        "-w",
                        "-D_GNU_SOURCE",
                        "-fno-strict-aliasing",
                        "-c",
                    ])
                    .args(cflags)
                    .args(&incs)
                    .arg(src)
                    .arg("-o")
                    .arg(obj);
                    run_ok(&mut cmd, "clang (a source of the program)");
                }
            });
        }
    });
    let mut cmd = relift_proc::command(cc);
    cmd.args(&objs)
        .args(&incs)
        .args(["-D_GNU_SOURCE", "-fno-strict-aliasing"])
        .args(rt)
        .args(extra)
        .args(runtime_ldlibs())
        .arg("-o")
        .arg(&exe);
    run_ok(&mut cmd, "clang (linking the program)");
    let t_cc = t1.elapsed();
    eprintln!(
        "{}: lift {:.1}s, compile {:.1}s, {} C files, {} bytes of C",
        dir.display(),
        t_lift.as_secs_f64(),
        t_cc.as_secs_f64(),
        lifted.output.files.len(),
        lifted
            .output
            .files
            .iter()
            .map(|f| f.text.len())
            .sum::<usize>()
    );
    exe
}

fn differences(got: &[String], want: &str) -> Vec<String> {
    let want: Vec<&str> = want.lines().collect();
    let mut d: Vec<String> = (0..got.len().max(want.len()))
        .filter(|&i| got.get(i).map(String::as_str) != want.get(i).copied())
        .map(|i| {
            format!(
                "{}: emitted {:?}, expected {:?}",
                i + 1,
                got.get(i),
                want.get(i)
            )
        })
        .collect();
    d.truncate(40);
    d
}

/// Even modules that reuse guest addresses must link without rewriting C or objects.
#[test]
fn two_modules_have_disjoint_link_symbols() {
    let Some(cc) = relift_build::find_tool("clang") else {
        eprintln!("skipped: no clang on PATH");
        return;
    };
    let dir = scratch("two-modules");
    let mut link = relift_proc::command(cc);
    link.args(["-std=c11", "-D_GNU_SOURCE", "-nostdlib", "-r", "-o"])
        .arg(dir.join("combined.o"));
    for inc in [
        "core/include",
        "core",
        "cpus/ppc/include",
        "cpus/ppc",
        "guests/gc",
        "guests/gc/run",
        "guests/gc/run/include",
    ] {
        link.arg("-I").arg(root().join("runtime").join(inc));
    }
    let mut dol = UART.to_vec();
    dol[0x100..0x104].copy_from_slice(&0x4800_0000u32.to_be_bytes()); // b .
    for id in [1, 2] {
        let module = relift_gc::program::lift_module(&dol, id).unwrap();
        assert!(module.functions > 0);
        let out = dir.join(id.to_string());
        std::fs::create_dir(&out).unwrap();
        for file in module.output.files {
            let path = out.join(&file.name);
            relift_cache::write_if_changed(&path, file.text.as_bytes()).unwrap();
            if file.name.ends_with(".c") {
                link.arg(path);
            }
        }
    }
    run_ok(&mut link, "linking two GC modules");
}

/// Put lifted text more than 2 GiB from the runtime without a multi-GiB fixture.
#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
#[test]
fn distant_lifted_text() {
    let Some(cc) = relift_build::find_tool("clang") else {
        return;
    };
    if relift_build::find_tool("ld.lld").is_none() {
        return;
    }
    let dir = scratch("far");
    let script = dir.join("far.ld");
    let exe = dir.join("far");
    let layout = relift_build::COLD_SCRIPT.replace("relift_cold :", "relift_cold 0x90000000 :");
    relift_cache::write_if_changed(&script, layout.as_bytes()).expect("write the layout");
    for opt in ["-O0", "-O2"] {
        run_ok(
            relift_proc::command(&cc)
                .args([opt, "-fuse-ld=lld", "-I"])
                .arg(root().join("runtime/core/include"))
                .args(relift_build::FAR_CFLAGS.split_ascii_whitespace())
                .arg("-T")
                .arg(&script)
                .arg(root().join("guests/gc/guest/tests/far.c"))
                .arg("-o")
                .arg(&exe),
            "link distant lifted text",
        );
        run_ok(&mut relift_proc::command(&exe), "call distant lifted text");
    }
}

/// Compare the guest-linked module at two load addresses, crossing HA's carry boundary.
#[test]
fn linked_rel_matches_dolphin() {
    let Some(cc) = relift_build::find_tool("clang") else {
        return;
    };
    if relift_build::find_tool("make").is_none() {
        return;
    }
    let dir = scratch("rel");
    let rt = runtime(&dir.join("rt"));
    let dol = include_bytes!("../../formats/tests/prog/rel.dol");
    let module = include_bytes!("../../formats/tests/prog/module.rel");
    let uart = dir.join("uart.txt");
    let lifted = relift_gc::program::lift_rel(module).expect("fixture REL");
    assert!(lifted.failures.is_empty());
    std::fs::create_dir_all(dir.join("module")).expect("module directory");
    let mut extra = Vec::new();
    for f in lifted.output.files {
        let path = dir.join("module").join(&f.name);
        relift_cache::write_if_changed(&path, f.text.as_bytes()).expect("write module");
        if f.name.ends_with(".c") {
            extra.push(path.display().to_string());
        }
    }
    let registry = relift_gc::program::lift_with_rels(dol, &[(7, module.to_vec())].into())
        .expect("disc lift")
        .output
        .files
        .into_iter()
        .find(|f| f.name == "rels.h")
        .expect("registry");
    relift_cache::write_if_changed(&dir.join("rels.h"), registry.text.as_bytes())
        .expect("write registry");
    let main = MAIN_C
        .replace("int main(", "#include \"rels.h\"\nint main(")
        .replace(
            "return rl_gc_main",
            "rl_gc_register_rels(); return rl_gc_main",
        );
    // Apple's linker requires the GPU front end even for a UART-only program.
    if cfg!(target_os = "macos") {
        extra.extend(gpu_link(&flipperc(&dir)));
    }
    let exe = build_with_main(&cc, dol, &dir, &rt, &extra, &main, &[]);
    run_ok(
        relift_proc::command(&exe).arg("--uart").arg(&uart),
        "linked REL",
    );
    let got = std::fs::read_to_string(uart).expect("UART bytes");
    assert_eq!(
        got.replace('\r', "\n"),
        include_str!("../../formats/tests/prog/rel-dolphin.txt")
    );
}

/// Enter through the core's lookup so only the emitted bctrl uses the
/// inline PPC lookup. No GC miss hook: a rebind could hide a bad index.
#[test]
fn indirect_call_in_uart_with_code_windows() {
    let Some(cc) = relift_build::find_tool("clang") else {
        eprintln!("skipped: no clang on PATH");
        return;
    };
    if relift_build::find_tool("make").is_none() {
        eprintln!("skipped: no make on PATH");
        return;
    }
    let dir = scratch("windows");
    let flags = ["-DRL_CODE_WINDOWS"];
    let rt = runtime_with_flags(&dir.join("rt"), &flags);
    // Replace the UART DOL's startup with a register-only program. The
    // second call also makes the leaf discoverable even without a trace.
    let mut dol = UART.to_vec();
    for (slot, word) in dol[0x100..].as_chunks_mut::<4>().0.iter_mut().zip([
        0x4e80_0421u32, // bctrl (CTR supplied by the harness)
        0x4800_0021,    // bl 0x80003124
        0x4800_0000,    // b .
    ]) {
        *slot = word.to_be_bytes();
    }
    dol[0x124..0x128].copy_from_slice(&0x3863_0001u32.to_be_bytes()); // addi r3,r3,1
    dol[0x128..0x12c].copy_from_slice(&0x4e80_0020u32.to_be_bytes()); // blr
    let main = r#"
#include "gcmain.h"
#include "ppc.h"
#include <assert.h>
extern const rl_unit rl_gc_unit;
int main(void)
{
    static const rl_guest_desc guest = {.name = "gc", .page_size = 0x1000, .address_bits = 32, .tick_hz = RL_GC_CPU_HZ};
    const uint64_t ranges[] = {0, 0x1000, 0x80003100, 0x8000312c};
    const rl_unit *units[] = {&rl_gc_unit};
    assert(rl_core_init(&guest, rl_ppc_cpu()) == 0);
    assert(rl_dispatch_windows(ranges, 2) == 0);
    assert(rl_units_register(units, 1) == 0);
    struct rl_thread *t = rl_thread_alloc();
    assert(t);
    rl_thread_bind(t);
    rl_ctx *c = t->ctx;
    c->pc = 0x80003100;
    c->ctr = 0x80003124;
    rl_fn start = rl_dispatch_find(c->pc);
    assert(start && rl_dispatch_find(c->ctr));
    uint8_t mem[1] = {0};
    assert(start(c, mem) == RL_PENDING && c->pend.kind == RL_PEND_EXIT_PROCESS);
    assert(c->pend.code == 0 && c->r[3] == 2 && rl_ppc_get_stats()->misses == 0);
    assert(rl_find(c, 0x80003124) == rl_dispatch_find(0x80003124));
    assert(!rl_find(c, 0x80003125) && !rl_find(c, 0x40003124));
    return 0;
}
"#;
    let exe = build_with_main(&cc, &dol, &dir, &rt, &[], main, &flags);
    run_ok(&mut relift_proc::command(exe), "the windowed program");
}

#[test]
fn the_test_dols_as_emitted_c_print_the_expected_lines() {
    let Some(cc) = relift_build::find_tool("clang") else {
        eprintln!("skipped: no clang on PATH");
        return;
    };
    if relift_build::find_tool("make").is_none() {
        eprintln!("skipped: no make on PATH");
        return;
    }
    let base = scratch("run");
    let t = std::time::Instant::now();
    let rt = runtime(&base.join("rt"));
    let extra = gpu_link(&flipperc(&base));
    eprintln!("runtime libraries: {:.1}s", t.elapsed().as_secs_f64());
    let all = [
        ("uart", UART, UART_DOLPHIN),
        ("ps", PS, PS_EXPECTED),
        ("sup", SUP, SUP_DOLPHIN),
        ("midrun", MIDRUN, MIDRUN_EXPECTED),
        ("pe", PE, PE_EXPECTED),
        ("hello", HELLO, HELLO_DOLPHIN),
        ("pingpong", PINGPONG, PINGPONG_DOLPHIN),
    ];
    let names =
        std::env::var("RELIFT_GC_EMITTED").unwrap_or_else(|_| "uart,ps,sup,midrun,pe".into());
    let wanted: Vec<&str> = names.split(',').map(str::trim).collect();
    for n in &wanted {
        assert!(
            all.iter().any(|(a, _, _)| a == n),
            "RELIFT_GC_EMITTED names {n:?}, not one of the test DOLs"
        );
    }
    for (name, dol, want) in all.into_iter().filter(|(n, _, _)| wanted.contains(n)) {
        let dir = base.join(name);
        std::fs::create_dir_all(&dir).expect("the program folder is creatable");
        let got = build_and_run(&cc, dol, &dir, &rt, &extra);
        let d = differences(&got, want);
        assert!(
            d.is_empty(),
            "{name}.dol: {} lines, differences:\n{}",
            got.len(),
            d.join("\n")
        );
    }
}

/// The GPU front end's static library (`gpus/flipperc`), built in `dir`.
fn flipperc(dir: &Path) -> PathBuf {
    let target = dir.join("target");
    run_ok(
        relift_proc::command("cargo")
            .current_dir(root().join("gpus/flipperc"))
            .env("CARGO_TARGET_DIR", &target)
            // One macOS deployment target for the Rust and the C objects of the
            // library (the cc crate otherwise takes the host's latest, and
            // the test link warns on every object built for a newer macOS).
            .env("MACOSX_DEPLOYMENT_TARGET", DEPLOYMENT_TARGET)
            .args(["build", "--release", "--locked"]),
        "cargo build (gpus/flipperc)",
    );
    target.join("release/librelift_gpu_flipperc.a")
}

/// The link flags that bring the GPU front end into a program: its entry points
/// by name (the runtime refers to them weakly, which pulls no archive member on
/// ELF and is an undefined symbol for Apple's linker without the library), the
/// library and the system libraries.
fn gpu_link(lib: &Path) -> Vec<String> {
    // Apple's linker takes -u names with the C symbol's leading underscore.
    let prefix = if cfg!(target_os = "macos") { "_" } else { "" };
    let undefined: Vec<String> = [
        "new",
        "free",
        "write",
        "error",
        "set_pe",
        "set_stamps",
        "zcontrol",
    ]
    .iter()
    .map(|f| format!("-u,{prefix}rlfl_{f}"))
    .collect();
    vec![
        format!("-Wl,{}", undefined.join(",")),
        lib.display().to_string(),
        "-ldl".into(),
        "-lpthread".into(),
        "-lm".into(),
    ]
}

/// An RGB(A) PNG's width, height and RGB bytes.
fn read_png(bytes: &[u8]) -> (usize, usize, Vec<u8>) {
    let mut reader = png::Decoder::new(std::io::Cursor::new(bytes))
        .read_info()
        .expect("a PNG");
    let mut buf = vec![0; reader.output_buffer_size().expect("a sized PNG")];
    let info = reader.next_frame(&mut buf).expect("a decodable PNG");
    let px = info.color_type.samples();
    let rgb = buf[..info.buffer_size()]
        .chunks_exact(px)
        .flat_map(|p| [p[0], p[1], p[2]])
        .collect();
    (info.width as usize, info.height as usize, rgb)
}

/// Mean absolute difference per channel, the share of pixels with a channel
/// off by more than 8, and by more than 32, between relift's 640x480 frame
/// and Dolphin's 640x528 dump of the same frame. Dolphin stretches the 480
/// lines to 528, so each of its rows takes relift's row
/// `floor((y + 0.5) * 480 / 528)`.
fn frame_difference(
    ours: &(usize, usize, Vec<u8>),
    dolphin: &(usize, usize, Vec<u8>),
) -> (f64, f64, f64) {
    assert_eq!(
        (ours.0, ours.1),
        (640, 480),
        "relift's frame is the 640x480 XFB"
    );
    assert_eq!(
        (dolphin.0, dolphin.1),
        (640, 528),
        "Dolphin's dump is 640x528"
    );
    let (mut sum, mut over8, mut over32) = (0u64, 0u64, 0u64);
    for y in 0..528 {
        let our_row = ((2 * y + 1) * 480 / (2 * 528)).min(479);
        for x in 0..640 {
            let o = &ours.2[(our_row * 640 + x) * 3..][..3];
            let d = &dolphin.2[(y * 640 + x) * 3..][..3];
            let worst = (0..3).map(|k| o[k].abs_diff(d[k])).max().unwrap_or(0);
            sum += (0..3).map(|k| u64::from(o[k].abs_diff(d[k]))).sum::<u64>();
            over8 += u64::from(worst > 8);
            over32 += u64::from(worst > 32);
        }
    }
    let n = (640 * 528) as f64;
    (sum as f64 / (n * 3.0), over8 as f64 / n, over32 as f64 / n)
}

/// The devkitPro GX example lesson08 (a textured, lit, blended cube) lifted,
/// linked with the GPU front end and the Vulkan renderer, and run headless
/// until its 61st frame is copied out. Relift's copies 2 and 61 are Dolphin's
/// dumps 1 and 60 (Dolphin dumps the first copy's picture after the clear
/// frame): each must match Dolphin's software renderer pixel by pixel within
/// a mean absolute difference of 1.0 a channel, at most 6% of pixels with a
/// channel off by more than 8 and at most 0.5% by more than 32 (the texture
/// filter's rounding and the edges of the face; observed 0.4-0.5, 1.7%,
/// 0.15%). A face without its texture is 18 off on average, so this fails
/// for it. Skipped with a note when there is no clang, make, cargo or Vulkan
/// device. `RELIFT_GC_LESSON08_OUT` names a folder to leave the PNGs in.
#[test]
fn lesson08_renders_its_cube_headless() {
    let Some(cc) = relift_build::find_tool("clang") else {
        eprintln!("skipped: no clang on PATH");
        return;
    };
    // RELIFT_GC_LESSON08_BUILD_ONLY builds the program and leaves it (to run
    // it on a host that has the Vulkan device).
    let build_only = std::env::var_os("RELIFT_GC_LESSON08_BUILD_ONLY").is_some();
    if relift_build::find_tool("make").is_none()
        || (!build_only && relift_build::find_tool("vulkaninfo").is_none())
    {
        eprintln!("skipped: no make or no vulkaninfo (no Vulkan device to render on)");
        return;
    }
    let base = scratch("lesson08");
    let rt = runtime(&base.join("rt"));
    let lib = flipperc(&base);
    let dir = base.join("prog");
    std::fs::create_dir_all(&dir).expect("the program folder is creatable");
    let extra = gpu_link(&lib);
    let exe = build(&cc, LESSON08, &dir, &rt, &extra);
    #[cfg(target_os = "macos")]
    {
        let output = relift_proc::command("make")
            .current_dir(root().join("runtime"))
            .args(["-s", "print-ldlibs"])
            .output()
            .expect("make prints the runtime link flags");
        assert!(output.status.success(), "make print-ldlibs failed");
        if String::from_utf8_lossy(&output.stdout)
            .split_whitespace()
            .any(|flag| flag == "-lMoltenVK")
        {
            let output = relift_proc::command("otool")
                .arg("-L")
                .arg(&exe)
                .output()
                .expect("otool lists the emitted executable dependencies");
            assert!(output.status.success(), "otool -L failed");
            assert!(
                String::from_utf8_lossy(&output.stdout).contains("libMoltenVK.dylib"),
                "the emitted executable must link the runtime's MoltenVK provider"
            );
        }
    }
    if build_only {
        eprintln!("built: {}", exe.display());
        return;
    }
    let out = std::env::var_os("RELIFT_GC_LESSON08_OUT")
        .map_or_else(|| dir.join("frames"), PathBuf::from);
    std::fs::create_dir_all(&out).expect("the frame folder is creatable");
    let mut cmd = relift_proc::command(&exe);
    cmd.env("RELIFT_GC_DUMP", format!("{}:2,61", out.display()))
        .arg("--raw-efb")
        .env("RELIFT_GC_FRAMES", "61");
    run_gpu(&mut cmd, "lesson08");
    for (ours, dolphin, name) in [
        (2, LESSON08_DOLPHIN_1, "Dolphin frame 1"),
        (61, LESSON08_DOLPHIN_60, "Dolphin frame 60"),
    ] {
        let png = out.join(format!("gc-frame-{ours}.png"));
        let bytes = std::fs::read(&png).expect("the frame was written");
        let (mean, over8, over32) = frame_difference(&read_png(&bytes), &read_png(dolphin));
        eprintln!("{name}: mean {mean:.3}, over 8: {over8:.4}, over 32: {over32:.4}");
        assert!(mean <= 1.0, "{name}: mean difference {mean}");
        assert!(
            over8 <= 0.06,
            "{name}: {over8} of pixels off by more than 8"
        );
        assert!(
            over32 <= 0.005,
            "{name}: {over32} of pixels off by more than 32"
        );
    }
}

/// Any DOL as emitted C with the GPU, for the GX examples and the sweep.
/// `RELIFT_GC_GX_DOLS` names `name=path` pairs, comma-separated;
/// `RELIFT_GC_GX_OUT` the folder (a `<name>/` inside each: the program and
/// its frames); `RELIFT_GC_GX_FRAMES` the copies to dump (default `2,61`)
/// and `RELIFT_GC_GX_COPIES` the copy to stop after (default the last
/// dumped one); `RELIFT_GC_GX_BUILD_ONLY` builds without running. Without
/// `RELIFT_GC_GX_DOLS` it does nothing: it is the by-hand driver of
/// `gx/run-examples.sh`.
#[test]
fn gx_dols_from_the_environment() {
    let Some(list) = std::env::var_os("RELIFT_GC_GX_DOLS") else {
        eprintln!("RELIFT_GC_GX_DOLS is not set: nothing to run");
        return;
    };
    let cc = relift_build::find_tool("clang").expect("clang on PATH");
    let out = PathBuf::from(std::env::var_os("RELIFT_GC_GX_OUT").expect("RELIFT_GC_GX_OUT"));
    let frames = std::env::var("RELIFT_GC_GX_FRAMES").unwrap_or_else(|_| "2,61".into());
    let last = frames
        .split(',')
        .filter_map(|n| n.parse::<u32>().ok())
        .max()
        .expect("RELIFT_GC_GX_FRAMES lists copies");
    let copies = std::env::var("RELIFT_GC_GX_COPIES").unwrap_or_else(|_| last.to_string());
    let build_only = std::env::var_os("RELIFT_GC_GX_BUILD_ONLY").is_some();
    // A persistent build folder (the runtime and the GPU library rebuild
    // incrementally); RELIFT_GC_GX_RELINK relinks programs built before
    // instead of lifting them again (a change in the GPU or the renderer).
    let relink = std::env::var_os("RELIFT_GC_GX_RELINK").is_some();
    let base = out.join("_build");
    std::fs::create_dir_all(&base).expect("the build folder");
    let rt = runtime(&base.join("rt"));
    let lib = flipperc(&base);
    for item in list.to_string_lossy().split(',') {
        let (name, path) = item.split_once('=').expect("name=path");
        let dol = std::fs::read(path).expect("the DOL");
        let dir = out.join(name);
        std::fs::create_dir_all(&dir).expect("the program folder");
        let extra = gpu_link(&lib);
        let exe = if relink && dir.join("obj").is_dir() {
            link_only(&cc, &dir, &rt, &extra)
        } else {
            build(&cc, &dol, &dir, &rt, &extra)
        };
        eprintln!("built: {}", exe.display());
        if build_only {
            continue;
        }
        let mut cmd = relift_proc::command(&exe);
        cmd.env("RELIFT_GC_DUMP", format!("{}:{frames}", dir.display()))
            .arg("--raw-efb")
            .env("RELIFT_GC_FRAMES", &copies);
        run_gpu(&mut cmd, name);
    }
}
