//! The synthetic homebrew image (`relift_vb_formats::synth::homebrew`)
//! discovered from its vectors, lifted ahead of time into the cartridge and
//! entry units, emitted as C and linked with the runtime's core, the V810
//! layer and the Virtual Boy machine, then run headless: the timer handler
//! counted its interrupts in work RAM, the main loop saw the count, the
//! VIP's FRAMESTART flag and a wake from HALT, and the jump table picked
//! its case, with no instruction left unlifted and no dispatch miss. A
//! second image jumps to an address discovery reported and stops with the
//! shared stop report. Skipped with a note when neither clang nor zig is on
//! `PATH`. The C compiles in a pool of at most four compiler processes.

use std::collections::BTreeMap;
use std::path::{Path, PathBuf};

use relift_vb::program;
use relift_vb_analyze::{Config, analyze};
use relift_vb_formats::asm::Asm;
use relift_vb_formats::synth::{self, Spec};

const LEN: usize = 0x1_0000;
const POOL: usize = 4;

fn compiler() -> Option<(PathBuf, Vec<String>)> {
    if let Some(c) = relift_build::find_tool("clang") {
        return Some((c, Vec::new()));
    }
    relift_build::find_tool("zig").map(|z| (z, vec!["cc".to_string()]))
}

fn run_cc(cc: &(PathBuf, Vec<String>), args: &[String]) {
    let out = relift_proc::command(&cc.0)
        .args(&cc.1)
        .args(args)
        .output()
        .expect("the C compiler runs");
    assert!(
        out.status.success(),
        "{} {}:\n{}",
        cc.0.display(),
        args.join(" "),
        String::from_utf8_lossy(&out.stderr)
    );
}

fn c_files(dir: &Path, out: &mut Vec<PathBuf>) {
    for e in std::fs::read_dir(dir).expect("lists the dir") {
        let p = e.expect("entry").path();
        if matches!(p.extension().and_then(|e| e.to_str()), Some("c" | "S")) {
            out.push(p);
        }
    }
}

/// Discovers, lifts and builds `rom`; returns the program and the
/// unresolved report, or `None` when no compiler is found.
fn build(name: &str, rom: &[u8]) -> Option<(PathBuf, String, usize)> {
    let cc = compiler()?;
    let report = analyze(rom, Config::default());
    let code: BTreeMap<u32, u8> = report.instructions.clone();
    let l = program::lift(rom, &code, [3; 32]);
    assert!(l.unlifted.is_empty(), "{:?}", l.unlifted);
    let mut undefined = 0;
    let dir = Path::new(env!("CARGO_TARGET_TMPDIR")).join(format!("{name}-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&dir);
    let mut sources = Vec::new();
    for u in l.units() {
        undefined += u.output.undefined;
        for f in &u.output.files {
            let p = dir.join(&u.dir).join(&f.name);
            std::fs::create_dir_all(p.parent().expect("a parent")).expect("mkdir");
            let text = if name == "vb-runs" && f.text.contains("rl_v810_icache_run(") {
                format!(
                    r#"#include <stdio.h>
#include <stdlib.h>
static int test_hit(int ok) {{
    static int seen;
    if (!ok || getenv("VB_TEST_SLOW")) return 0;
    if (!seen) {{ seen = 1; fputs("cache hit\n", stderr); }}
    return 1;
}}
#define VB_TEST_RUN(...) test_hit(rl_v810_icache_run(__VA_ARGS__))
{}"#,
                    f.text.replace("rl_v810_icache_run(", "VB_TEST_RUN(")
                )
            } else {
                f.text.clone()
            };
            relift_cache::write_if_changed(&p, text.as_bytes()).expect("writes");
            if f.name.ends_with(".c") {
                sources.push(p);
            }
        }
    }
    for (n, t) in [
        ("rom.c", program::rom_c(rom)),
        ("program.c", program::program_c("synth", &l)),
        (
            "info.c",
            "int relift_info_main(void) { return 0; }\n".into(),
        ),
    ] {
        let p = dir.join(n);
        relift_cache::write_if_changed(&p, t.as_bytes()).expect("writes");
        sources.push(p);
    }
    let rt = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../../runtime");
    c_files(&rt.join("core"), &mut sources);
    c_files(&rt.join("cpus/v810"), &mut sources);
    c_files(&rt.join("guests/vb"), &mut sources);
    let mut flags: Vec<String> = vec![
        "-std=gnu11".into(),
        "-O1".into(),
        "-w".into(),
        "-D_GNU_SOURCE".into(),
        "-DRL_BUILDING_RUNTIME".into(),
    ];
    for i in [
        "core/include",
        "core",
        "cpus/v810/include",
        "cpus/v810",
        "guests/vb",
        "guests/vb/include",
    ] {
        flags.push(format!("-I{}", rt.join(i).display()));
    }
    if cfg!(target_arch = "x86_64") {
        flags.push("-mcx16".into());
    }
    if cc.0.ends_with("zig") {
        flags.push("-fno-sanitize=undefined".into());
    }
    let objs: Vec<PathBuf> = (0..sources.len())
        .map(|i| dir.join(format!("o{i}.o")))
        .collect();
    let next = std::sync::atomic::AtomicUsize::new(0);
    std::thread::scope(|s| {
        for _ in 0..POOL {
            s.spawn(|| {
                loop {
                    let i = next.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
                    let Some(src) = sources.get(i) else { break };
                    let mut a = flags.clone();
                    a.extend([
                        "-c".into(),
                        src.display().to_string(),
                        "-o".into(),
                        objs[i].display().to_string(),
                    ]);
                    run_cc(&cc, &a);
                }
            });
        }
    });
    let exe = dir.join("prog");
    let mut a: Vec<String> = objs.iter().map(|o| o.display().to_string()).collect();
    a.extend([
        "-lm".into(),
        "-lpthread".into(),
        "-o".into(),
        exe.display().to_string(),
    ]);
    run_cc(&cc, &a);
    Some((exe, report.unresolved_text(), undefined))
}

fn run(exe: &Path, frames: &str) -> std::process::Output {
    relift_proc::command(exe)
        .args(["--headless", "--frames", frames])
        .env("RELIFT_REPORT_DIR", exe.parent().expect("dir"))
        .output()
        .expect("the program runs")
}

#[test]
fn the_homebrew_image_lifts_ahead_of_time_and_runs_headless() {
    let rom = synth::homebrew(LEN);
    let Some((exe, unresolved, undefined)) = build("vb-homebrew", &rom) else {
        relift_build::skip_test("no clang or zig on PATH");
        return;
    };
    assert!(unresolved.is_empty(), "{unresolved}");
    assert_eq!(undefined, 0, "every instruction is expressed");
    let out = run(&exe, "3");
    let stdout = String::from_utf8_lossy(&out.stdout).to_string();
    assert!(
        out.status.success(),
        "{stdout}\n{}",
        String::from_utf8_lossy(&out.stderr)
    );
    eprintln!("[vb-run] {}", stdout.trim_end());
    let f: Vec<&str> = stdout.split_whitespace().collect();
    let field = |k: &str| f[f.iter().position(|x| *x == k).expect(k) + 1];
    assert_eq!(field("frames"), "3", "{stdout}");
    assert_eq!(field("misses"), "0", "{stdout}");
    let w = f.iter().position(|x| *x == "wram").expect("wram") + 1;
    let word = |i: usize| u32::from_str_radix(f[w + i], 16).expect("hex");
    let count = word(0);
    let timer: u32 = field("timer").parse().expect("a count");
    assert_eq!(count, timer, "the handler counted every timer interrupt");
    assert!(count >= 6, "{stdout}");
    assert_eq!(word(1), 5, "the main loop saw the count reach 5");
    assert_eq!(word(2), 0x5A, "FRAMESTART was seen");
    assert!(word(3) >= 6, "a timer interrupt ended the HALT");
    assert_eq!(word(4), 0x12, "the pad reads 2 (bit 1 of SDLR is set)");
    let _ = std::fs::remove_dir_all(exe.parent().expect("dir"));
}

#[test]
fn cached_runs_preserve_interrupt_clocks_and_tags() {
    let mut rom = synth::homebrew(LEN);
    let mut reset = Asm::new(0xFFFF_FFF0);
    reset.mov_i(2, 1).ldsr(1, 24).li(0x0700_0100, 1).jmp(1);
    reset.place(&mut rom);
    let Some((exe, _, undefined)) = build("vb-runs", &rom) else {
        relift_build::skip_test("no clang or zig on PATH");
        return;
    };
    assert_eq!(undefined, 0);
    let trace = |slow: bool| {
        let log = exe.with_file_name(if slow { "slow.log" } else { "fast.log" });
        let mut cmd = relift_proc::command(&exe);
        cmd.args(["--headless", "--frames", "3", "--no-save"])
            .env("RELIFT_VB_IRQ_LOG", &log)
            .env_remove("VB_TEST_SLOW");
        if slow {
            cmd.env("VB_TEST_SLOW", "1");
        }
        let out = cmd.output().expect("runs");
        let err = String::from_utf8_lossy(&out.stderr);
        assert!(out.status.success(), "{err}");
        assert_eq!(err.contains("cache hit"), !slow, "{err}");
        let irqs = std::fs::read_to_string(log).expect("interrupt trace");
        assert!(irqs.lines().count() >= 6);
        (out.stdout, irqs)
    };
    assert_eq!(trace(true), trace(false));
    let _ = std::fs::remove_dir_all(exe.parent().expect("dir"));
}

#[test]
fn a_jump_discovery_reported_stops_with_the_stop_report() {
    let mut rom = synth::rom(&Spec {
        len: LEN,
        ..Spec::default()
    });
    let mut a = Asm::new(0xFFFF_FFF0);
    a.li(0x0500_0100, 10).jmp(10);
    a.place(&mut rom);
    let Some((exe, unresolved, _)) = build("vb-stray", &rom) else {
        relift_build::skip_test("no clang or zig on PATH");
        return;
    };
    assert!(unresolved.contains("Ram"), "{unresolved}");
    let out = run(&exe, "3");
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert_eq!(out.status.code(), Some(70), "{stderr}");
    assert!(stderr.contains("missed code"), "{stderr}");
    assert!(stderr.contains("guest 0x05000100 (work RAM"), "{stderr}");
    let _ = std::fs::remove_dir_all(exe.parent().expect("dir"));
}

/// The VSU cases of `relift_vb_formats::synth::vsu_cases` as one cartridge,
/// lifted and run: every instruction lifts, nothing misses, and the stream's
/// frame count and hash are pinned. The cartridge, `cases.tsv` and
/// `prog-path` (the path of the program, whose build is kept) are left in
/// `vb-vsu-cases` under the test's temporary directory for
/// `check/oracle/mednafen/vsu-compare.py`.
#[test]
fn the_vsu_cases_lift_and_play() {
    let cases = synth::vsu_cases();
    let (steps, spans) = synth::vsu_program(&cases);
    let rom = synth::vsu(LEN, &steps);
    let Some((exe, unresolved, undefined)) = build("vb-vsu", &rom) else {
        relift_build::skip_test("no clang or zig on PATH");
        return;
    };
    assert!(unresolved.is_empty(), "{unresolved}");
    assert_eq!(undefined, 0, "every instruction is expressed");
    let keep = Path::new(env!("CARGO_TARGET_TMPDIR")).join("vb-vsu-cases");
    let _ = std::fs::remove_dir_all(&keep);
    std::fs::create_dir_all(&keep).expect("mkdir");
    let gap = synth::VSU_UNIT_CLOCKS / 480 * u64::from(synth::VSU_GAP_UNITS);
    let mut tsv = String::from("name\tstart\tlength\tgap\tcontrol\n");
    for (c, (start, len)) in cases.iter().zip(&spans) {
        tsv.push_str(&format!(
            "{}\t{start}\t{len}\t{gap}\t{}\n",
            c.name,
            c.control.unwrap_or("")
        ));
    }
    relift_cache::write_if_changed(&keep.join("cases.tsv"), tsv.as_bytes()).expect("writes");
    relift_cache::write_if_changed(&keep.join("vsu.vb"), &rom).expect("writes");
    relift_cache::write_if_changed(
        &keep.join("prog-path"),
        exe.display().to_string().as_bytes(),
    )
    .expect("writes");
    let (last, len) = spans.last().copied().expect("a case");
    let frames = ((last + len + gap) * 480 / 400_000 + 2).to_string();
    let out = run(&exe, &frames);
    let stdout = String::from_utf8_lossy(&out.stdout).to_string();
    assert!(
        out.status.success(),
        "{stdout}\n{}",
        String::from_utf8_lossy(&out.stderr)
    );
    eprintln!("[vb-vsu] {}", stdout.trim_end());
    let f: Vec<&str> = stdout.split_whitespace().collect();
    let field = |k: &str| f[f.iter().position(|x| *x == k).expect(k) + 1];
    assert_eq!(field("misses"), "0", "{stdout}");
    let a = f.iter().position(|x| *x == "audio").expect("audio") + 1;
    assert_eq!(f[a..a + 2].join(" "), "563334 02bb9e1ac5e2de5d", "{stdout}");
}

/// The timing cart (`synth::timing`): the ticks between each probe's two
/// marks in the VSU write log are its loop's clocks over 4. With the cache
/// off a pass is `ld.b` 5 (2 to fetch its second halfword, 1, then 2 after a
/// branch), `add` 1 and `bne` 3 (1 on the last), and the mark's `st.b` adds
/// 3 before its write: 136 clocks, 34 ticks, whatever the address or WCR
/// (no wait or access clocks). With the cache on the run-time cache model
/// charges the misses' line fills and the alignment clock of each taken
/// branch to the loop, whose first instruction has bit 1 set: 32 ticks,
/// where Mednafen's accurate timing reads 31 only because its LDSR to CHCW
/// takes 1 clock against the Sacred Tech Scroll's 8, which moves the marks'
/// phase in the 4-clock ticks (with LDSR at 1 every mark through this probe
/// lands on Mednafen's tick). The pairs of stores take 11 clocks a pass, the
/// second store 1 after exactly one store (NEC's note 3): 144 clocks, 36 ticks.
/// The cart, its probes and the program's path are kept in
/// the test's `vb-timing-cart` directory for `check/oracle/mednafen`'s
/// `vsu-compare.py --timing-relift`.
#[test]
fn the_timing_cart_pins_fetch_wait_and_access_clocks() {
    let rom = synth::timing(LEN);
    let Some((exe, unresolved, undefined)) = build("vb-timing", &rom) else {
        relift_build::skip_test("no clang or zig on PATH");
        return;
    };
    assert!(unresolved.is_empty(), "{unresolved}");
    assert_eq!(undefined, 0, "every instruction is expressed");
    let keep = Path::new(env!("CARGO_TARGET_TMPDIR")).join("vb-timing-cart");
    let _ = std::fs::remove_dir_all(&keep);
    std::fs::create_dir_all(&keep).expect("mkdir");
    let mut tsv = String::from("name\taddr\twcr\tcache\tstores\n");
    for p in &synth::TIMING_PROBES {
        tsv.push_str(&format!(
            "{}\t{:08x}\t{}\t{}\t{}\n",
            p.name,
            p.addr,
            p.wcr,
            u8::from(p.cache),
            u8::from(p.stores)
        ));
    }
    relift_cache::write_if_changed(&keep.join("probes.tsv"), tsv.as_bytes()).expect("writes");
    relift_cache::write_if_changed(&keep.join("timing.vb"), &rom).expect("writes");
    relift_cache::write_if_changed(
        &keep.join("prog-path"),
        exe.display().to_string().as_bytes(),
    )
    .expect("writes");
    let log = exe.with_file_name("writes.txt");
    let out = relift_proc::command(&exe)
        .args(["--headless", "--frames", "2", "--no-save"])
        .env("RELIFT_REPORT_DIR", exe.parent().expect("dir"))
        .env("RELIFT_VB_VSU_WRITES", &log)
        .output()
        .expect("the program runs");
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let text = std::fs::read_to_string(&log).expect("the write log");
    let ticks: Vec<u64> = text
        .lines()
        .filter(|l| l.split_whitespace().nth(1) == Some("580"))
        .map(|l| {
            l.split_whitespace()
                .next()
                .expect("a tick")
                .parse()
                .expect("a number")
        })
        .collect();
    assert_eq!(ticks.len(), 2 * synth::TIMING_PROBES.len(), "{text}");
    let got: Vec<(&str, u64)> = synth::TIMING_PROBES
        .iter()
        .zip(ticks.chunks(2))
        .map(|(p, m)| (p.name, m[1] - m[0]))
        .collect();
    let want: Vec<(&str, u64)> = synth::TIMING_PROBES
        .iter()
        .map(|p| {
            let ticks = if p.stores {
                36
            } else if p.cache {
                32
            } else {
                34
            };
            (p.name, ticks)
        })
        .collect();
    assert_eq!(got, want);
}

/// The console form of the timing cart (`synth::timing_hw`), which measures
/// each probe with the timer and leaves the counts in cartridge RAM: run
/// with a save file, the counts read back from it give the clocks per pass:
/// 9 with the cache off, 8 with it on (the taken branch's alignment clock:
/// the loop starts at an address with bit 1 set) and 11 for the stores, each
/// within two timer counts (the counter's phase and the reads around the
/// loop).
#[test]
fn the_console_timing_cart_measures_its_probes_with_the_timer() {
    let rom = synth::timing_hw(LEN);
    let Some((exe, unresolved, undefined)) = build("vb-timing-hw", &rom) else {
        relift_build::skip_test("no clang or zig on PATH");
        return;
    };
    assert!(unresolved.is_empty(), "{unresolved}");
    assert_eq!(undefined, 0, "every instruction is expressed");
    let save = exe.with_file_name("timing.sav");
    let _ = std::fs::remove_file(&save);
    let out = relift_proc::command(&exe)
        .args(["--headless", "--frames", "5", "--save"])
        .arg(&save)
        .env("RELIFT_REPORT_DIR", exe.parent().expect("dir"))
        .output()
        .expect("the program runs");
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let sram = std::fs::read(&save).expect("the run writes the save");
    let counts = synth::timing_hw_counts(&sram).expect("the cart finished");
    let passes = i64::from(synth::TIMING_HW_PASSES);
    for (p, c) in synth::TIMING_PROBES.iter().zip(&counts) {
        let per_pass = if p.stores {
            11
        } else if p.cache {
            8
        } else {
            9
        };
        let off = i64::from(*c) * 400 - passes * per_pass;
        assert!(off.abs() <= 800, "{}: {c} counts, {off} clocks off", p.name);
    }
}
