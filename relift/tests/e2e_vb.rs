//! End to end for the Virtual Boy guest: the synthetic homebrew image of
//! `relift_vb_formats::synth::homebrew` (a timer handler counting its
//! interrupts in work RAM, a main loop that waits for the count, polls the
//! VIP's FRAMESTART flag, wakes from HALT and picks a jump-table case from
//! the game pad) imported and built through the `relift` CLI with discovery
//! alone, then run headless for three frames; every instruction is lifted,
//! nothing is unresolved and the run's line (interrupt counts, the first
//! words of work RAM and its hash, and the sound unit's stream: 2500 silent
//! stereo frames by the fourth frame start) is pinned. A second image jumps into
//! work RAM, where no code was found, and stops with the shared stop
//! report. A third image counts its boots in cartridge RAM: run twice on one
//! `--save` file it counts 1 then 2, and with `--no-save` it writes no file.
//! Skipped with a note when clang is not on `PATH`.

mod tiny;

use relift_vb_formats::asm::{Asm, cond};
use relift_vb_formats::synth::{self, Spec};

const LEN: usize = 0x1_0000;

/// The headless run's line after three frames.
const LINE: &str = "frames 3 timer 66 vip 0 misses 0 wram 00000042 00000005 0000005a 00000017 00000012 hash 4926ad9c15c4cd1b audio 2500 3813a2b8bd69fbe3";

/// A reset vector that jumps to `0x05000100`, in work RAM.
fn stray() -> Vec<u8> {
    let mut rom = synth::rom(&Spec {
        len: LEN,
        ..Spec::default()
    });
    let mut a = Asm::new(0xFFFF_FFF0);
    a.li(0x0500_0100, 10).jmp(10);
    a.place(&mut rom);
    rom
}

/// Adds 1 to the first byte of cartridge RAM, copies it to work RAM's first
/// byte and waits.
fn counter() -> Vec<u8> {
    let mut rom = synth::rom(&Spec {
        len: LEN,
        ..Spec::default()
    });
    let start = (0x1_0000_0000u64 - LEN as u64) as u32;
    let mut a = Asm::new(start);
    a.movhi(0x0600, 0, 10)
        .ld_b(0, 10, 11)
        .add_i(1, 11)
        .st_b(11, 0, 10)
        .movhi(0x0500, 0, 12)
        .st_b(11, 0, 12);
    let wait = a.here();
    a.halt().b(cond::R, wait);
    a.place(&mut rom);
    rom
}

fn build(name: &str, rom: &[u8]) -> (std::path::PathBuf, std::path::PathBuf, String) {
    let root = tiny::scratch(name);
    let project = root.join("sample");
    std::fs::create_dir_all(&project).expect("the project dir is creatable");
    let image = root.join("cart.vb");
    relift_cache::write_if_changed(&image, rom).expect("the image is writable");
    let cache = root.join("cache").display().to_string();
    let image = image.display().to_string();
    let out = tiny::relift(&project, &["--cache-dir", &cache, "import", &image]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let toml = std::fs::read_to_string(project.join("relift.toml")).expect("relift.toml");
    assert!(toml.contains("guest = \"vb\""), "{toml}");
    let out = tiny::relift(&project, &["--cache-dir", &cache, "-j", "4", "build"]);
    let stderr = String::from_utf8_lossy(&out.stderr).into_owned();
    assert!(out.status.success(), "{stderr}");
    let host = root.join("cache/projects/sample/build/host");
    (root, host, stderr)
}

fn run(root: &std::path::Path, host: &std::path::Path) -> std::process::Output {
    run_with(root, host, &["--no-save"])
}

fn run_with(
    root: &std::path::Path,
    host: &std::path::Path,
    extra: &[&str],
) -> std::process::Output {
    relift_proc::command(host.join("sample"))
        .args(["--headless", "--frames", "3", "--no-audio"])
        .args(extra)
        .env("RELIFT_REPORT_DIR", root)
        .output()
        .expect("the program runs")
}

#[test]
fn the_homebrew_image_builds_through_the_cli_and_runs_headless() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let (root, host, stderr) = build("e2e-vb", &synth::homebrew(LEN));
    assert!(stderr.contains("0 not lifted"), "{stderr}");
    assert!(stderr.contains("0 unresolved"), "{stderr}");
    let unresolved = std::fs::read_to_string(host.join("unresolved.txt")).expect("unresolved.txt");
    assert!(unresolved.is_empty(), "{unresolved}");
    let unlifted = std::fs::read_to_string(host.join("unlifted.txt")).expect("unlifted.txt");
    assert!(unlifted.is_empty(), "{unlifted}");
    let out = run(&root, &host);
    let stdout = String::from_utf8_lossy(&out.stdout);
    assert!(
        out.status.success(),
        "{stdout}\n{}",
        String::from_utf8_lossy(&out.stderr)
    );
    assert_eq!(stdout.trim_end(), LINE, "{stdout}");
    let _ = std::fs::remove_dir_all(&root);
}

#[test]
fn a_jump_to_code_discovery_did_not_find_stops_with_the_report() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let (root, host, _) = build("e2e-vb-stray", &stray());
    let unresolved = std::fs::read_to_string(host.join("unresolved.txt")).expect("unresolved.txt");
    assert!(unresolved.contains("Ram"), "{unresolved}");
    let out = run(&root, &host);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(!out.status.success(), "{stderr}");
    assert!(stderr.contains("missed code"), "{stderr}");
    assert!(stderr.contains("guest 0x05000100 (work RAM"), "{stderr}");
    let _ = std::fs::remove_dir_all(&root);
}

#[test]
fn the_cartridge_ram_is_saved_and_loaded_back() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let (root, host, stderr) = build("e2e-vb-save", &counter());
    assert!(stderr.contains("0 not lifted"), "{stderr}");
    let save = root.join("cart.sav");
    let path = save.display().to_string();
    for boots in 1u8..=2 {
        let out = run_with(&root, &host, &["--save", &path]);
        let stdout = String::from_utf8_lossy(&out.stdout);
        assert!(
            out.status.success(),
            "{stdout}\n{}",
            String::from_utf8_lossy(&out.stderr)
        );
        assert!(stdout.contains(&format!(" wram {boots:08x} ")), "{stdout}");
        let got = std::fs::read(&save).expect("the run writes the save");
        assert_eq!(got.len(), 0x1_0000);
        assert_eq!(got[0], boots);
        assert!(got[1..].iter().all(|b| *b == 0));
    }
    let _ = std::fs::remove_file(&save);
    let out = run_with(&root, &host, &["--no-save"]);
    let stdout = String::from_utf8_lossy(&out.stdout);
    assert!(stdout.contains(" wram 00000001 "), "{stdout}");
    assert!(!save.exists());
    let _ = std::fs::remove_dir_all(&root);
}
