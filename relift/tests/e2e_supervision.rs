//! End to end for the Supervision guest: synthetic 65SC02 cartridges
//! assembled here, imported and built through the `relift` CLI with
//! discovery alone and run headless. The first writes VRAM, calls code in
//! two switched banks and loops on the joypad: every instruction is lifted,
//! nothing is unresolved and the picture's hash is pinned. The second
//! switches to a bank read from RAM, which discovery cannot know, and calls
//! into the window: the target is lifted in every bank and runs. The third
//! jumps into work RAM it never wrote and stops with the shared stop report.
//! The fourth takes the timer IRQ, pending while I is set, after the one
//! instruction that follows CLI and not before or later, under lifted code.
//! Skipped with a note when clang is not on `PATH`.

mod tiny;

const BANK: usize = 0x4000;

/// Four banks of `0xFF`, the last fixed at `0xC000`, with the RESET vector
/// at `reset` and both NMI and IRQ at `irq`.
fn cart(reset: u16, irq: u16) -> Vec<u8> {
    let mut rom = vec![0xFFu8; 4 * BANK];
    let v = 3 * BANK + 0x3FFA;
    let [il, ih] = irq.to_le_bytes();
    let [rl, rh] = reset.to_le_bytes();
    rom[v..v + 6].copy_from_slice(&[il, ih, rl, rh, il, ih]);
    rom
}

fn put(rom: &mut [u8], bank: usize, addr: u16, bytes: &[u8]) {
    let off = bank * BANK + (usize::from(addr) & (BANK - 1));
    rom[off..off + bytes.len()].copy_from_slice(bytes);
}

fn program() -> Vec<u8> {
    let mut rom = cart(0xC000, 0xC100);
    put(
        &mut rom,
        3,
        0xC000,
        &[
            0x78, 0xA2, 0xFF, 0x9A, 0xD8, 0xA9, 0x08, 0x8D, 0x26, 0x20, 0xA2, 0x00, 0x8A, 0x9D,
            0x00, 0x40, 0x9D, 0x00, 0x41, 0xE8, 0xD0, 0xF6, 0x20, 0x00, 0x80, 0xA9, 0x48, 0x8D,
            0x26, 0x20, 0x20, 0x00, 0x80, 0xAD, 0x20, 0x20, 0x8D, 0x02, 0x42, 0x4C, 0x21, 0xC0,
        ],
    );
    put(&mut rom, 3, 0xC100, &[0x40]);
    put(&mut rom, 0, 0x8000, &[0xA9, 0x55, 0x8D, 0x00, 0x42, 0x60]);
    put(&mut rom, 2, 0x8000, &[0xA9, 0xAA, 0x8D, 0x01, 0x42, 0x60]);
    rom
}

fn every_bank() -> Vec<u8> {
    let mut rom = cart(0xC200, 0xC100);
    put(
        &mut rom,
        3,
        0xC200,
        &[
            0x78, 0xA2, 0xFF, 0x9A, 0xD8, 0xA5, 0x10, 0x29, 0xE0, 0x09, 0x08, 0x8D, 0x26, 0x20,
            0x20, 0x00, 0x80, 0x4C, 0x11, 0xC2,
        ],
    );
    put(&mut rom, 3, 0xC100, &[0x40]);
    for b in 0..4 {
        put(&mut rom, b, 0x8000, &[0xE8, 0x60]);
    }
    rom
}

fn stray() -> Vec<u8> {
    let mut rom = cart(0xC000, 0xC100);
    put(
        &mut rom,
        3,
        0xC000,
        &[0x78, 0xA2, 0xFF, 0x9A, 0x4C, 0x00, 0x02],
    );
    put(&mut rom, 3, 0xC100, &[0x40]);
    rom
}

/// The timer IRQ pends while I is set; then `CLI; INC $10; INC $10`. The
/// handler checks that `$10` is 1 (one instruction after CLI ran) and sets
/// `$12`; either check failing jumps to `0x0300`, where nothing is lifted.
fn cli_irq() -> Vec<u8> {
    let mut rom = cart(0xC000, 0xC100);
    put(
        &mut rom,
        3,
        0xC000,
        &[
            0x78, 0xA2, 0xFF, 0x9A, 0xD8, 0xA9, 0x00, 0x85, 0x10, 0x85, 0x12, 0xA9, 0x04, 0x8D,
            0x23, 0x20, 0xA9, 0x0A, 0x8D, 0x26, 0x20, 0xA0, 0x03, 0xA2, 0x00, 0xCA, 0xD0, 0xFD,
            0x88, 0xD0, 0xF8, 0x58, 0xE6, 0x10, 0xE6, 0x10, 0xA2, 0x00, 0xA5, 0x12, 0xD0, 0x06,
            0xCA, 0xD0, 0xF9, 0x4C, 0x00, 0x03, 0x4C, 0x30, 0xC0,
        ],
    );
    put(
        &mut rom,
        3,
        0xC100,
        &[
            0xAD, 0x24, 0x20, 0xA9, 0x08, 0x8D, 0x26, 0x20, 0xA5, 0x10, 0xC9, 0x01, 0xF0, 0x03,
            0x4C, 0x00, 0x03, 0xE6, 0x12, 0x40,
        ],
    );
    rom
}

/// The picture's hash after four frames of [`program`].
const HASH: &str = "062dc13cc811b343";

fn expected_frame(held: u8) -> String {
    let mut hash = 1_469_598_103_934_665_603_u64;
    for y in 0..160 {
        for x in 0..160 {
            let addr = y * 0x30 + x / 4;
            let packed = match addr {
                0..0x200 => addr as u8,
                0x200 => 0x55,
                0x201 => 0xAA,
                0x202 => !held,
                _ => 0,
            };
            let shade = (packed >> (2 * (x % 4))) & 3;
            let pixel = [0xFFFFFF, 0xAAAAAA, 0x555555, 0][usize::from(shade)];
            hash = (hash ^ pixel).wrapping_mul(1_099_511_628_211);
        }
    }
    format!("frames 4 hash {hash:016x}")
}

fn build(name: &str, rom: &[u8]) -> (std::path::PathBuf, std::path::PathBuf, String) {
    let root = tiny::scratch(name);
    let project = root.join("sample");
    std::fs::create_dir_all(&project).expect("the project dir is creatable");
    let image = root.join("cart.sv");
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
    assert!(toml.contains("guest = \"supervision\""), "{toml}");
    let out = tiny::relift(&project, &["--cache-dir", &cache, "-j", "4", "build"]);
    let stderr = String::from_utf8_lossy(&out.stderr).into_owned();
    assert!(out.status.success(), "{stderr}");
    let host = root.join("cache/projects/sample/build/host");
    (root, host, stderr)
}

fn frame_command(root: &std::path::Path, host: &std::path::Path) -> std::process::Command {
    let mut cmd = relift_proc::command(host.join("sample"));
    cmd.args(["--headless", "--frames", "4", "--no-audio"])
        .env("RELIFT_REPORT_DIR", root);
    cmd
}

fn run(root: &std::path::Path, host: &std::path::Path) -> std::process::Output {
    frame_command(root, host)
        .output()
        .expect("the program runs")
}

fn read(host: &std::path::Path, f: &str) -> String {
    std::fs::read_to_string(host.join(f)).unwrap_or_else(|e| panic!("{f}: {e}"))
}

fn no_clang() -> bool {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return true;
    }
    false
}

fn assert_pad_bindings(root: &std::path::Path, host: &std::path::Path) {
    let out = relift_proc::command(host.join("sample"))
        .arg("--relift-info")
        .output()
        .expect("the program prints its document");
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let info = relift_info::Info::from_bytes(&out.stdout).expect("embedded info");
    let ports = relift_input::native_ports("supervision").expect("native Supervision ports");
    assert_eq!(info.input, relift_input::input_section(&ports));
    let [pad] = info.input.ports.as_slice() else {
        panic!("expected one native pad");
    };
    assert_eq!(pad.id, "pad");
    let controls = ["right", "left", "down", "up", "b", "a", "select", "start"];
    assert_eq!(pad.controls.len(), controls.len());

    let settings = root.join("settings.json");
    relift_cache::write_if_changed(&settings, b"{}").expect("the settings file is writable");
    let check_frame = |script: &str, setting: Option<&str>, held| {
        let out = frame_command(root, host)
            .arg("--relift-settings")
            .arg(&settings)
            .args(
                setting
                    .into_iter()
                    .flat_map(|value| ["--relift-set", value]),
            )
            .env("RELIFT_INPUT_SCRIPT", script)
            .output()
            .expect("the program runs");
        let stdout = String::from_utf8_lossy(&out.stdout);
        let stderr = String::from_utf8_lossy(&out.stderr);
        assert!(
            out.status.success(),
            "{script:?} {setting:?}: {stdout}\n{stderr}"
        );
        assert_eq!(
            stdout.trim(),
            expected_frame(held),
            "{script:?} {setting:?}: {stderr}"
        );
    };
    assert_eq!(expected_frame(0), format!("frames 4 hash {HASH}"));
    check_frame("", None, 0);
    for (bit, id) in controls.into_iter().enumerate() {
        let control = pad.controls.iter().find(|c| c.id == id).expect(id);
        let key = control
            .defaults
            .iter()
            .find_map(|s| s.strip_prefix("key:"))
            .expect(id);
        let script = format!("0+10:key.{key}");
        check_frame(&script, None, 1 << bit);
        if id == "a" {
            let setting = format!("bind.{}.{}=key:f", pad.id, control.id);
            check_frame(&script, Some(&setting), 0);
            check_frame("0+10:key.f", Some(&setting), 1 << bit);
        }
    }
}

#[test]
fn the_synthetic_cartridge_builds_through_the_cli_and_runs_headless() {
    if no_clang() {
        return;
    }
    let (root, host, stderr) = build("e2e-supervision", &program());
    assert!(stderr.contains("0 not lifted"), "{stderr}");
    assert!(stderr.contains("0 unresolved"), "{stderr}");
    assert!(read(&host, "unresolved.txt").is_empty());
    assert!(read(&host, "unlifted.txt").is_empty());
    assert_pad_bindings(&root, &host);
    let _ = std::fs::remove_dir_all(&root);
}

#[test]
fn a_call_under_an_unknown_bank_is_lifted_in_every_bank_and_runs() {
    if no_clang() {
        return;
    }
    let (root, host, stderr) = build("e2e-supervision-banks", &every_bank());
    assert!(stderr.contains("1 targets in every bank"), "{stderr}");
    assert!(stderr.contains("0 unresolved"), "{stderr}");
    let out = run(&root, &host);
    let stdout = String::from_utf8_lossy(&out.stdout);
    assert!(
        out.status.success(),
        "{stdout}\n{}",
        String::from_utf8_lossy(&out.stderr)
    );
    assert!(stdout.starts_with("frames 4 hash "), "{stdout}");
    let _ = std::fs::remove_dir_all(&root);
}

#[test]
fn a_jump_into_ram_it_never_copied_to_stops_with_the_report() {
    if no_clang() {
        return;
    }
    let (root, host, _) = build("e2e-supervision-stray", &stray());
    let unresolved = read(&host, "unresolved.txt");
    assert!(unresolved.contains("c004"), "{unresolved}");
    let out = run(&root, &host);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(!out.status.success(), "{stderr}");
    assert!(stderr.contains("200"), "{stderr}");
    let _ = std::fs::remove_dir_all(&root);
}

#[test]
fn a_pending_irq_is_taken_after_the_instruction_following_cli() {
    if no_clang() {
        return;
    }
    let (root, host, _) = build("e2e-supervision-cli", &cli_irq());
    let out = run(&root, &host);
    let stdout = String::from_utf8_lossy(&out.stdout);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{stdout}\n{stderr}");
    assert!(stdout.starts_with("frames 4 hash "), "{stdout}");
    let _ = std::fs::remove_dir_all(&root);
}
