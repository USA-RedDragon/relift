//! End to end for the PC Engine guest: synthetic HuCards hand-assembled
//! here (HuC6280, no game data), imported and built through the `relift`
//! CLI with discovery alone and run headless. The first maps the I/O page
//! and work RAM with TAM, calls two versions of a routine at $2200,
//! writes sixteen palette entries, two tiles and the
//! background map, turns on the background and the vblank interrupt, and
//! sets backdrop blue in its IRQ1 handler. The fourth frame must match the
//! independently constructed pattern, including the interrupt-driven color.
//! The second jumps into work RAM it never wrote and stops with the shared
//! stop report. Skipped only when the CLI finds neither Zig nor clang.

mod tiny;

const BANK: usize = 0x2000;

/// Two banks of `0xFF` with `code` at `$E000` of bank 0 and the vectors
/// (IRQ2, IRQ1, TIMER, NMI, RESET).
fn card(code: &[(u16, &[u8])], vectors: [u16; 5]) -> Vec<u8> {
    let mut rom = vec![0xFFu8; 2 * BANK];
    for (at, bytes) in code {
        let o = usize::from(*at - 0xE000);
        rom[o..o + bytes.len()].copy_from_slice(bytes);
    }
    for (i, v) in vectors.iter().enumerate() {
        rom[BANK - 10 + i * 2..BANK - 8 + i * 2].copy_from_slice(&v.to_le_bytes());
    }
    rom
}

/// SEI, CSH, MPR0 = `$FF` (the I/O page), MPR1 = `$F8` (work RAM), S =
/// `$FF`.
const SETUP: [u8; 13] = [
    0x78, 0xD4, 0xA9, 0xFF, 0x53, 0x01, 0xA9, 0xF8, 0x53, 0x02, 0xA2, 0xFF, 0x9A,
];

/// A nested JSR restores S with TXS and returns past the outer call.
/// Continuing at the inner call site instead would loop before drawing.
/// X starts at $FF. The first RAM call executes INX; the second runs NOP
/// at the same address. Both must reach the shared RTS at $2201 to start
/// the palette loop at X = 0.
fn program() -> Vec<u8> {
    let mut main = SETUP.to_vec();
    main.extend([0x20, 0xE0, 0xE0, 0xA2, 0xFF]);
    main.extend([
        0xA9, 0x60, 0x8D, 0x01, 0x22, 0xA9, 0xE8, 0x8D, 0x00, 0x22, 0x20, 0x00, 0x22, 0xA9, 0xEA,
        0x8D, 0x00, 0x22, 0x20, 0x00, 0x22, 0x9C, 0x02, 0x04, 0x9C, 0x03, 0x04, 0x8A, 0x0A, 0x0A,
        0x0A, 0x8D, 0x04, 0x04, 0x9C, 0x05, 0x04, 0xE8, 0xE0, 0x10, 0xD0, 0xF1, 0x03, 0x00, 0x13,
        0x00, 0x23, 0x10, 0x03, 0x02, 0xA2, 0x00, 0x8E, 0x02, 0x00, 0x8E, 0x03, 0x00, 0xE8, 0xE0,
        0x20, 0xD0, 0xF5, 0x03, 0x00, 0x13, 0x00, 0x23, 0x00, 0x03, 0x02, 0xA0, 0x04, 0xA2, 0x00,
        0x8A, 0x29, 0x01, 0x8D, 0x02, 0x00, 0x23, 0x01, 0xE8, 0xD0, 0xF5, 0x88, 0xD0, 0xF2, 0x03,
        0x0B, 0x13, 0x1F, 0x23, 0x04, 0x03, 0x0D, 0x13, 0xEF, 0x23, 0x00, 0x03, 0x05, 0x13, 0x88,
        0x23, 0x00, 0xA9, 0x05, 0x8D, 0x02, 0x14, 0x64, 0x00, 0x58, 0x80, 0xFE,
    ]);
    assert_eq!(main.len(), 0x87);
    let irq1: &[u8] = &[
        0x48, 0xAD, 0x00, 0x00, 0xE6, 0x00, 0x9C, 0x00, 0x10, 0xAD, 0x00, 0x10, 0x29, 0x0F, 0x85,
        0x01, 0xA9, 0x01, 0x8D, 0x00, 0x10, 0xAD, 0x00, 0x10, 0x29, 0x0F, 0x0A, 0x0A, 0x0A, 0x0A,
        0x05, 0x01, 0x49, 0xF8, 0x9C, 0x02, 0x04, 0x9C, 0x03, 0x04, 0x8D, 0x04, 0x04, 0x9C, 0x05,
        0x04, 0x68, 0x40,
    ];
    card(
        &[
            (0xE000, &main),
            (0xE090, irq1),
            (0xE0D0, &[0x40]),
            (0xE0E0, &[0xBA, 0x20, 0xE6, 0xE0, 0x80, 0xFE, 0x9A, 0x60]),
        ],
        [0xE0D0, 0xE090, 0xE0D0, 0xE0D0, 0xE000],
    )
}

/// HDW=31 and VDW=239. Alternating tiles $100/$101 have the same byte
/// in both low planes, then that byte plus eight in both high planes.
/// Each pair contributes either zero or both bits. Palette entry n is
/// GRB=n<<3, except entry zero, which IRQ1 changes to blue.
fn expected_frame(held: u8) -> String {
    let width = 32_u64 * 8;
    let height = 240_u64;
    let mix = |hash: u64, word: u64| (hash ^ word).wrapping_mul(1_099_511_628_211);
    let mut hash = mix(1_469_598_103_934_665_603, width << 32 | height);
    for y in 0..height {
        for x in 0..width {
            let row = (x / 8 % 2) * 16 + y % 8;
            let mask = 0x80 >> (x % 8);
            let low = if row & mask == 0 { 0 } else { 3 };
            let high = if (row + 8) & mask == 0 { 0 } else { 12 };
            let index: u64 = low + high;
            let grb = if index == 0 {
                u64::from(held ^ 7)
            } else {
                index << 3
            };
            let rgb = (((grb >> 3) & 7) * 255 / 7) << 16
                | (((grb >> 6) & 7) * 255 / 7) << 8
                | ((grb & 7) * 255 / 7);
            hash = mix(hash, rgb);
        }
    }
    format!("frames 4 size {width}x{height} hash {hash:016x}")
}

fn stray() -> Vec<u8> {
    let mut main = SETUP.to_vec();
    main.extend([0x4C, 0x00, 0x22]);
    card(
        &[(0xE000, &main), (0xE080, &[0x40])],
        [0xE080, 0xE080, 0xE080, 0xE080, 0xE000],
    )
}

fn build(name: &str, rom: &[u8]) -> Option<(std::path::PathBuf, std::path::PathBuf, String)> {
    let root = tiny::scratch(name);
    let project = root.join("sample");
    std::fs::create_dir_all(&project).expect("the project dir is creatable");
    let image = root.join("card.pce");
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
    assert!(toml.contains("guest = \"pce\""), "{toml}");
    let out = tiny::relift(&project, &["--cache-dir", &cache, "-j", "3", "build"]);
    let stderr = String::from_utf8_lossy(&out.stderr).into_owned();
    if !out.status.success() && stderr.contains("no clang or zig on PATH") {
        relift_build::skip_test("no clang or zig on PATH");
        let _ = std::fs::remove_dir_all(&root);
        return None;
    }
    assert!(out.status.success(), "{stderr}");
    let host = root.join("cache/projects/sample/build/host");
    Some((root, host, stderr))
}

fn frame_command(root: &std::path::Path, host: &std::path::Path) -> std::process::Command {
    let mut cmd = relift_proc::command(host.join("sample"));
    cmd.args(["--headless", "--frames", "4", "--no-audio"])
        .env("RELIFT_REPORT_DIR", root);
    cmd
}

fn read(host: &std::path::Path, f: &str) -> String {
    std::fs::read_to_string(host.join(f)).unwrap_or_else(|e| panic!("{f}: {e}"))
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
    let ports = relift_input::native_ports("pce").expect("native PC Engine ports");
    assert_eq!(info.input, relift_input::input_section(&ports));
    let [pad] = info.input.ports.as_slice() else {
        panic!("expected one native pad");
    };
    assert_eq!(pad.id, "pad");
    let controls = ["i", "ii", "select", "run", "up", "right", "down", "left"];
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
        if bit == 0 {
            let setting = format!("bind.{}.{}=key:f", pad.id, control.id);
            check_frame(&script, Some(&setting), 0);
            check_frame("0+10:key.f", Some(&setting), 1 << bit);
        }
    }
}

#[test]
fn the_synthetic_hucard_builds_through_the_cli_and_runs_headless() {
    let Some((root, host, stderr)) = build("e2e-pce", &program()) else {
        return;
    };
    assert!(stderr.contains("0 not lifted"), "{stderr}");
    assert!(stderr.contains("0 unresolved"), "{stderr}");
    assert!(read(&host, "unresolved.txt").is_empty());
    assert!(read(&host, "unlifted.txt").is_empty());
    assert_pad_bindings(&root, &host);
    for value in ["-1", " -1", "0", "18446744073709551616", "12x"] {
        let bad = relift_proc::command(host.join("sample"))
            .args(["--headless", "--frames", value, "--invalid"])
            .output()
            .expect("the program runs");
        let stderr = String::from_utf8_lossy(&bad.stderr);
        assert_eq!(bad.status.code(), Some(2), "{value}: {stderr}");
        assert!(
            stderr.contains("--frames needs a positive number"),
            "{value}: {stderr}"
        );
    }
    let _ = std::fs::remove_dir_all(&root);
}

#[test]
fn a_jump_into_ram_it_never_wrote_stops_with_the_report() {
    let Some((root, host, _)) = build("e2e-pce-stray", &stray()) else {
        return;
    };
    let unresolved = read(&host, "unresolved.txt");
    assert_eq!(unresolved.trim(), "2200 1f0200  ram-unknown");
    let out = frame_command(&root, &host)
        .output()
        .expect("the program runs");
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert_eq!(out.status.code(), Some(70), "{stderr}");
    for field in ["kind: missed code", "guest layer: pce", "target: 0x2200"] {
        assert!(stderr.lines().any(|line| line == field), "{stderr}");
    }
    let _ = std::fs::remove_dir_all(&root);
}
