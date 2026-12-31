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

#[path = "../../guests/supervision/analyze/tests/support/programs.rs"]
mod programs;
use programs::{cli_irq, every_bank, program, stray};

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
    let out = tiny::relift(&project, &["--cache-dir", &cache, "-j", "3", "build"]);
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
        .args(["--relift-set", "picture.monochrome_palette=grayscale"])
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
    let colors = info
        .settings
        .runtime
        .iter()
        .find(|s| s.key == "picture.monochrome_palette")
        .expect("Screen colors in the launcher's settings");
    assert_eq!(colors.default, "original");
    assert_eq!(colors.apply, relift_info::Apply::Live);
    assert_eq!(colors.ui.choice_labels, ["Original", "Black and white"]);
    let original = frame_command(root, host)
        .arg("--relift-settings")
        .arg(&settings)
        .env("RELIFT_INPUT_SCRIPT", "")
        .output()
        .expect("the program runs with the original screen colors");
    assert!(original.status.success());
    assert_eq!(
        String::from_utf8_lossy(&original.stdout).trim(),
        "frames 4 hash 800bb7b9a54199f7"
    );
    let check_frame = |script: &str, setting: Option<&str>, held| {
        let out = frame_command(root, host)
            .arg("--relift-settings")
            .arg(&settings)
            .args(["--relift-set", "picture.monochrome_palette=grayscale"])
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
fn wasi_cartridge_streams_the_lcd_and_samples_the_browser_pad() {
    for tool in ["zig", "node"] {
        if relift_build::find_tool(tool).is_none() {
            relift_build::skip_test(&format!("no {tool} on PATH"));
            return;
        }
    }
    let root = tiny::scratch("e2e-supervision-wasi");
    let project = root.join("sample");
    std::fs::create_dir_all(&project).unwrap();
    let image = root.join("cart.sv");
    relift_cache::write_if_changed(&image, &program()).unwrap();
    let cache = root.join("cache").display().to_string();
    let image = image.display().to_string();
    for args in [
        &["--cache-dir", &cache, "import", &image][..],
        &["--cache-dir", &cache, "build", "--target", "wasm32-wasip1"],
    ] {
        let out = tiny::relift(&project, args);
        assert!(
            out.status.success(),
            "{}",
            String::from_utf8_lossy(&out.stderr)
        );
    }
    assert!(project.join("index.html").is_file());
    for (usages, held) in [
        (&[][..], 0),
        (&[27], 0x20),
        (&[29], 0x10),
        (&[229, 40, 79, 81], 0xc5),
        (&[80, 82], 0x0a),
    ] {
        let channel = root.join(format!("channel-{held}"));
        std::fs::create_dir(&channel).unwrap();
        let mut input = Vec::new();
        for &usage in usages {
            input.extend([b'E', 0, 0, 0, 16, 0, 0, 0]);
            for word in [11_u32, usage, 1, 0] {
                input.extend(word.to_le_bytes());
            }
        }
        input.extend([b'K', 0, 0, 0, 4, 0, 0, 0, 0, 0, 0, 0].repeat(4));
        relift_cache::write_if_changed(&channel.join("in"), &input).unwrap();
        relift_cache::write_if_changed(&channel.join("out"), &[]).unwrap();
        let out = relift_proc::command("node")
            .arg("-e")
            .arg(
                r"const { WASI } = require('node:wasi');
const wasi = new WASI({version: 'preview1', preopens: {'/relift': process.argv[1]},
    args: ['program.wasm', '--relift-set', 'picture.monochrome_palette=grayscale']});
const moduleBytes = require('node:fs').readFileSync(process.argv[2]);
const instance = new WebAssembly.Instance(new WebAssembly.Module(moduleBytes),
    {wasi_snapshot_preview1: wasi.wasiImport});
process.exitCode = wasi.start(instance);",
            )
            .arg(&channel)
            .arg(project.join("program.wasm"))
            .output()
            .unwrap();
        assert!(
            out.status.success(),
            "{}",
            String::from_utf8_lossy(&out.stderr)
        );
        assert!(!String::from_utf8_lossy(&out.stderr).contains("the game names no id"));
        let stream = std::fs::read(channel.join("out")).unwrap();
        let mut packets = stream.as_slice();
        let mut frames = Vec::new();
        let mut samples = 0;
        let mut clocks = 0;
        while !packets.is_empty() {
            let n = u32::from_le_bytes(packets[4..8].try_into().unwrap()) as usize;
            let body = &packets[8..8 + n];
            match packets[0] {
                b'V' => {
                    assert_eq!(&body[..4], &[160, 0, 160, 0]);
                    assert_eq!(body.len(), 4 + 160 * 160 * 3);
                    frames.push(&body[4..]);
                }
                b'A' => {
                    assert_eq!(&body[..4], &44100u32.to_le_bytes());
                    assert_eq!(&body[4..8], &[2, 0, 0, 0]);
                    samples += (n - 8) / 4;
                }
                b'T' => {
                    assert_eq!(&body[..4], &4_000_000u32.to_le_bytes());
                    clocks += u32::from_le_bytes(body[4..].try_into().unwrap());
                }
                kind => panic!("unexpected packet {kind}"),
            }
            packets = &packets[8 + n..];
        }
        assert_eq!(frames.len(), 4);
        let lcd = 4 * 2 * 41 * 6 * 160;
        assert!((lcd..lcd + 4096).contains(&clocks), "{clocks} clocks");
        assert_eq!(
            samples,
            (u64::from(clocks) * 44100).div_ceil(4_000_000) as usize
        );
        let mut hash = 1_469_598_103_934_665_603_u64;
        for rgb in frames[3].as_chunks::<3>().0 {
            let pixel = u32::from_be_bytes([0, rgb[0], rgb[1], rgb[2]]);
            hash = (hash ^ u64::from(pixel)).wrapping_mul(1_099_511_628_211);
        }
        assert_eq!(format!("frames 4 hash {hash:016x}"), expected_frame(held));
    }
    std::fs::remove_dir_all(root).unwrap();
}

#[test]
fn import_refuses_cartridges_beyond_the_standard_bank_register() {
    let root = tiny::scratch("e2e-supervision-size");
    let image = root.join("cart.sv");
    let cache = root.join("cache");
    std::fs::create_dir_all(&root).expect("scratch directory");
    for kib in [144, 256, 512] {
        relift_cache::write_if_changed(&image, &vec![0; kib * 1024]).expect("write image");
        let out = tiny::relift(
            &root,
            &[
                "--cache-dir",
                cache.to_str().expect("UTF-8 cache path"),
                "import",
                image.to_str().expect("UTF-8 image path"),
            ],
        );
        let stderr = String::from_utf8_lossy(&out.stderr);
        assert!(!out.status.success(), "import accepted {kib} KiB");
        let reason = format!(
            "relift can't run Supervision cartridges over 128 KiB yet (this image is {kib} KiB)."
        );
        assert!(stderr.contains(&reason), "{stderr}");
        assert!(!root.join("relift.toml").exists());
    }
    let _ = std::fs::remove_dir_all(&root);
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

/// Both bank calls must return past a nested JSR rather than re-enter its loop.
#[test]
fn a_restored_stack_can_return_across_banks() {
    if no_clang() {
        return;
    }
    let mut rom = program();
    for bank in [0, 2] {
        let at = bank * 0x4000 + 5;
        rom[at..at + 8].copy_from_slice(&[0xBA, 0x20, 0x0B, 0x80, 0x80, 0xFE, 0x9A, 0x60]);
    }
    let (root, host, _) = build("e2e-supervision-stack", &rom);
    let out = run(&root, &host);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    assert_eq!(
        String::from_utf8_lossy(&out.stdout).trim(),
        expected_frame(0)
    );
    let _ = std::fs::remove_dir_all(&root);
}

/// A zero-initialized RAM byte makes the selector unknown to discovery.
/// Bank one alone writes the expected marker. Bank zero's continuation
/// is also lifted, so a stale direct edge returns the wrong picture.
fn window_switch() -> Vec<u8> {
    let mut rom = program();
    rom[..3].copy_from_slice(&[0x4c, 0x00, 0x81]);
    rom[0x100..0x107].copy_from_slice(&[0xa5, 0x10, 0x09, 0x28, 0x8d, 0x26, 0x20]);
    for bank in 0..4 {
        let at = bank * 0x4000 + 0x107;
        let marker = if bank == 1 { 0x55 } else { 0 };
        rom[at..at + 6].copy_from_slice(&[0xa9, marker, 0x8d, 0x00, 0x42, 0x60]);
    }
    rom
}

#[test]
fn a_window_store_continues_in_the_new_bank() {
    if no_clang() {
        return;
    }
    let (root, host, stderr) = build("e2e-supervision-switch", &window_switch());
    let out = run(&root, &host);
    assert!(
        out.status.success(),
        "{stderr}\n{}",
        String::from_utf8_lossy(&out.stderr)
    );
    assert_eq!(
        String::from_utf8_lossy(&out.stdout).trim(),
        expected_frame(0)
    );
    assert!(read(&host, "unresolved.txt").is_empty());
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

/// A jump through a pointer whose low byte depends on uninitialized work RAM.
fn missed_window() -> Vec<u8> {
    let mut rom = stray();
    let reset = [
        0x78, 0xA9, 0x40, 0x8D, 0x26, 0x20, 0xA5, 0x10, 0x09, 0x23, 0x85, 0x20, 0xA9, 0x81, 0x85,
        0x21, 0x6C, 0x20, 0,
    ];
    rom[0xC000..0xC000 + reset.len()].copy_from_slice(&reset);
    rom[0x8123..0x8125].copy_from_slice(&[0x80, 0xFE]);
    rom
}

fn stop_file(root: &std::path::Path) -> std::path::PathBuf {
    let files: Vec<_> = std::fs::read_dir(root)
        .unwrap()
        .map(|e| e.unwrap().path())
        .filter(|p| {
            p.file_name()
                .unwrap()
                .to_string_lossy()
                .starts_with("relift-stop-")
        })
        .collect();
    assert_eq!(files.len(), 1, "{files:?}");
    files[0].clone()
}

#[test]
fn a_missed_window_start_adds_only_its_bank_and_runs_after_rebuilding() {
    if no_clang() {
        return;
    }
    let (root, host, _) = build("e2e-supervision-hint", &missed_window());
    let project = root.join("sample");
    let cache = root.join("cache").display().to_string();
    let out = run(&root, &host);
    assert_eq!(
        out.status.code(),
        Some(70),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let file = stop_file(&root);
    let report = std::fs::read_to_string(&file).unwrap();
    assert!(report.contains("target: 0x8123"), "{report}");
    assert!(report.contains("target words: unreadable"), "{report}");
    assert!(!report.contains("words 0x"), "{report}");
    let place = "target where: ROM bank 2 offset 0x8123";
    assert!(report.contains(place), "{report}");
    let add = |text: &str| {
        relift_cache::write_if_changed(&file, text.as_bytes()).unwrap();
        let output = tiny::relift(
            &project,
            &["--cache-dir", &cache, "report", file.to_str().unwrap()],
        );
        assert!(
            output.status.success(),
            "{}",
            String::from_utf8_lossy(&output.stderr)
        );
        String::from_utf8(output.stdout).unwrap()
    };
    let original = read(&project, "relift.toml");
    assert!(add(&report.replace(place, "")).contains("run the game again with a new build"));
    for bad in [
        report.replace("bank 2", "bank 1"),
        report.replace("bank 2", "bank fixed"),
        report.replace("image: ", "image: f"),
        report.replace("offset 0x8123", "offset 0x123"),
    ] {
        assert!(add(&bad).contains("no hint added"));
    }
    assert_eq!(read(&project, "relift.toml"), original);
    assert!(add(&report).contains("added rom+0x123@2"));
    let saved = read(&project, "relift.toml");
    assert!(saved.contains("rom+0x123@2") && !saved.contains("rom+0x123@1"));
    assert!(add(&report).contains("already a hint"));
    assert_eq!(read(&project, "relift.toml"), saved);
    let out = tiny::relift(&project, &["--cache-dir", &cache, "-j", "4", "build"]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let out = run(&root, &host);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    assert!(String::from_utf8_lossy(&out.stdout).starts_with("frames 4 hash "));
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
    let project = root.join("sample");
    let before = read(&project, "relift.toml");
    let file = stop_file(&root);
    let out = tiny::relift(
        &project,
        &[
            "--cache-dir",
            root.join("cache").to_str().unwrap(),
            "report",
            file.to_str().unwrap(),
        ],
    );
    assert!(out.status.success());
    let stdout = String::from_utf8_lossy(&out.stdout);
    assert!(
        stdout.contains("0x200 is not in cartridge ROM; no hint added"),
        "{stdout}"
    );
    assert_eq!(read(&project, "relift.toml"), before);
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

/// Three direct calls establish the same counters as the JMP through $02ff
/// must. With the timer pending, CLI lets the low-byte store finish before
/// IRQ calls the half-updated trampoline. RTI resumes at the high-byte load.
fn ram_jump(tail: &[u8]) -> Vec<u8> {
    let mut rom = vec![0xFF; 0x4000];
    let mut body = vec![
        0x78, 0xA2, 0xFF, 0x9A, 0xD8, 0x64, 0x20, 0x64, 0x21, 0x64, 0x22, 0x20, 0x80, 0xC2, 0x20,
        0x90, 0xC2, 0x20, 0x90, 0xC3, 0xA9, 0x4C, 0x8D, 0xFF, 0x02, 0xA9, 0x80, 0x8D, 0x00, 0x03,
        0xA9, 0xC2, 0x8D, 0x01, 0x03, 0x20, 0xFF, 0x02, 0xA9, 0x04, 0x8D, 0x23, 0x20, 0xA9, 0x0A,
        0x8D, 0x26, 0x20, 0xA0, 0x03, 0xA2, 0x00, 0xCA, 0xD0, 0xFD, 0x88, 0xD0, 0xF8, 0xA9, 0x90,
        0x58, 0x8D, 0x00, 0x03, 0xA9, 0xC3, 0x8D, 0x01, 0x03, 0x20, 0xFF, 0x02,
    ];
    for counter in 0x20..=0x22 {
        body.extend([0xA5, counter, 0xC9, 2, 0xF0, 3, 0x4C, 0, 4]);
    }
    body.extend(tail);
    body.extend([0x80, 0xFE]);
    rom[..body.len()].copy_from_slice(&body);
    rom[0x100..0x107].copy_from_slice(&[0xAD, 0x24, 0x20, 0x20, 0xFF, 2, 0x40]);
    for (off, counter) in [(0x280, 0x20), (0x290, 0x21), (0x390, 0x22)] {
        rom[off..off + 3].copy_from_slice(&[0xE6, counter, 0x60]);
    }
    rom[0x3FFA..].copy_from_slice(&[0, 0xC1, 0, 0xC0, 0, 0xC1]);
    rom
}

#[test]
fn a_ram_jump_reads_both_operands_live_across_an_irq() {
    if no_clang() {
        return;
    }
    let (root, host, _) = build("e2e-supervision-ram", &ram_jump(&[]));
    let out = run(&root, &host);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{stderr}");
    assert!(String::from_utf8_lossy(&out.stdout).starts_with("frames 4 hash "));
    let _ = std::fs::remove_dir_all(&root);
}

#[test]
fn cpu_and_dma_overwrites_of_a_ram_opcode_stop_at_the_next_entry() {
    if no_clang() {
        return;
    }
    let cpu = [0x9C, 0xFF, 2, 0x20, 0xFF, 2];
    let dma = [
        0xA9, 0xFF, 0x8D, 0x08, 0x20, 0xA9, 2, 0x8D, 0x09, 0x20, 0xA9, 1, 0x8D, 0x0C, 0x20, 0xA9,
        0x80, 0x8D, 0x0D, 0x20, 0x20, 0xFF, 2,
    ];
    for (name, tail) in [
        ("e2e-supervision-ram-cpu", cpu.as_slice()),
        ("e2e-supervision-ram-dma", dma.as_slice()),
    ] {
        let (root, host, _) = build(name, &ram_jump(tail));
        let out = run(&root, &host);
        let stderr = String::from_utf8_lossy(&out.stderr);
        assert_eq!(out.status.code(), Some(70), "{name}: {stderr}");
        assert!(
            stderr.contains("2ff") && stderr.contains("versions there:"),
            "{name}: {stderr}"
        );
        let _ = std::fs::remove_dir_all(&root);
    }
}
