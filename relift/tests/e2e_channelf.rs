//! End to end for the Channel F guest: a synthetic cartridge assembled
//! here (it sets the colour, column and row latches, strobes one pixel into
//! video RAM and then loops on a read of the right hand controller) with a
//! synthetic stand-in BIOS of our own (`JMP 0x0802`, not a console BIOS)
//! imported and built through the `relift` CLI with discovery alone, then
//! run headless for four frames; every instruction is lifted, nothing is
//! unresolved and the picture's hash is pinned. A second cartridge jumps
//! into the RAM at 0x2800, where no code was found, and stops with the
//! shared stop report. A third, multicart image writes its bank register
//! with a byte read back from cartridge RAM at run time, which discovery
//! cannot know, and calls into the bank it picked: discovery lifts the
//! code after the write in every bank, the runtime dispatches on the bank
//! register, and the run draws the first cartridge's picture with no stop.
//! With no override, reset hands off to a cartridge that calls DRAWCHAR
//! to put the digit 1 at column 30, rows 16 through 20. Skipped with a
//! note when clang is not on `PATH`.

mod tiny;

/// Our stand-in for the PSU ROMs: `JMP 0x0802` at the reset vector.
fn bios() -> Vec<u8> {
    let mut b = vec![0xFFu8; 0x800];
    b[..3].copy_from_slice(&[0x29, 0x08, 0x02]);
    b
}

fn cart(code: &[u8]) -> Vec<u8> {
    let mut rom = vec![0x55, 0x2B];
    rom.extend_from_slice(code);
    rom.resize(0x800, 0xFF);
    rom
}

/// `LI 0xC0; OUTS 1; LI 0x10; OUTS 4; LI 0x08; OUTS 5; LI 0x60; OUTS 0;
/// LI 0x00; OUTS 0`, then `INS 1; BR -2`.
fn program() -> Vec<u8> {
    cart(&[
        0x20, 0xC0, 0xB1, 0x20, 0x10, 0xB4, 0x20, 0x08, 0xB5, 0x20, 0x60, 0xB0, 0x20, 0x00, 0xB0,
        0xA1, 0x90, 0xFE,
    ])
}

/// `JMP 0x2800`: into cartridge RAM, which holds nothing the build found.
fn stray() -> Vec<u8> {
    cart(&[0x29, 0x28, 0x00])
}

/// A 256 KiB multicart image, `BR -1` loops everywhere but: bank 0 at the
/// entry `DCI 0x2800; LI 1; ST; DCI 0x2800; LM; DCI 0x3000; ST` (the bank
/// becomes the byte read back from RAM); bank 1 at 0x0810 `PI 0x0900;
/// INS 1; BR -2` and at 0x0900 the first cartridge's latch writes, then
/// `POP`.
fn multicart() -> Vec<u8> {
    let mut rom: Vec<u8> = [0x90u8, 0xFF]
        .iter()
        .copied()
        .cycle()
        .take(0x4_0000)
        .collect();
    let mut put = |off: usize, b: &[u8]| rom[off..off + b.len()].copy_from_slice(b);
    put(
        0x0000,
        &[
            0x55, 0x2B, 0x2A, 0x28, 0x00, 0x20, 0x01, 0x17, 0x2A, 0x28, 0x00, 0x16, 0x2A, 0x30,
            0x00, 0x17,
        ],
    );
    put(0x2010, &[0x28, 0x09, 0x00, 0xA1, 0x90, 0xFE]);
    put(
        0x2100,
        &[
            0x20, 0xC0, 0xB1, 0x20, 0x10, 0xB4, 0x20, 0x08, 0xB5, 0x20, 0x60, 0xB0, 0x20, 0x00,
            0xB0, 0x1C,
        ],
    );
    rom
}

/// The picture's hash after four frames.
const HASH: &str = "af89e1ce8e933c53";

fn build(name: &str, rom: &[u8]) -> (std::path::PathBuf, std::path::PathBuf, String) {
    build_with_bios(name, rom, Some(&bios()))
}

fn build_with_bios(
    name: &str,
    rom: &[u8],
    firmware: Option<&[u8]>,
) -> (std::path::PathBuf, std::path::PathBuf, String) {
    let root = tiny::scratch(name);
    let project = root.join("sample");
    std::fs::create_dir_all(&project).expect("the project dir is creatable");
    let image = root.join("cart.chf");
    relift_cache::write_if_changed(&image, rom).expect("the image is writable");

    let cache = root.join("cache").display().to_string();
    let image = image.display().to_string();
    let out = tiny::relift(&project, &["--cache-dir", &cache, "import", &image]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let manifest = project.join("relift.toml");
    let mut toml = std::fs::read_to_string(&manifest).expect("relift.toml");
    assert!(toml.contains("guest = \"channelf\""), "{toml}");
    if let Some(bytes) = firmware {
        let bios_path = root.join("stand-in-bios.bin");
        relift_cache::write_if_changed(&bios_path, bytes).expect("the BIOS is writable");
        toml.push_str(&format!(
            "bios = {}\n",
            toml_string(&bios_path.display().to_string())
        ));
        relift_cache::write_if_changed(&manifest, toml.as_bytes())
            .expect("relift.toml is writable");
    }
    let out = tiny::relift(&project, &["--cache-dir", &cache, "-j", "4", "build"]);
    let stderr = String::from_utf8_lossy(&out.stderr).into_owned();
    assert!(out.status.success(), "{stderr}");
    let host = root.join("cache/projects/sample/build/host");
    (root, host, stderr)
}

fn toml_string(s: &str) -> String {
    format!("\"{}\"", s.replace('\\', "\\\\").replace('"', "\\\""))
}

#[test]
fn default_bios_resets_and_draws_a_character() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let rom = cart(&[
        0x20, 0x41, 0x50, 0x20, 0x20, 0x51, 0x20, 0x10, 0x52, 0x28, 0x06, 0x79, 0xA1, 0x90, 0xFE,
    ]);
    let (root, host, _) = build_with_bios("e2e-channelf-default", &rom, None);
    let out = relift_proc::command(host.join("sample"))
        .args(["--headless", "--frames", "4", "--no-audio"])
        .env("RELIFT_REPORT_DIR", &root)
        .output()
        .expect("the program runs");
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    assert_eq!(
        String::from_utf8_lossy(&out.stdout).trim_end(),
        "frames 4 hash 78400d4a699fcbd6"
    );
    let _ = std::fs::remove_dir_all(&root);
}

#[test]
fn the_synthetic_cartridge_builds_through_the_cli_and_runs_headless() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let (root, host, stderr) = build("e2e-channelf", &program());
    assert!(stderr.contains("0 not lifted"), "{stderr}");
    assert!(stderr.contains("0 unresolved"), "{stderr}");
    let unresolved = std::fs::read_to_string(host.join("unresolved.txt")).expect("unresolved.txt");
    assert!(unresolved.is_empty(), "{unresolved}");
    let unlifted = std::fs::read_to_string(host.join("unlifted.txt")).expect("unlifted.txt");
    assert!(unlifted.is_empty(), "{unlifted}");
    let out = relift_proc::command(host.join("sample"))
        .args(["--headless", "--frames", "4", "--no-audio"])
        .env("RELIFT_REPORT_DIR", &root)
        .output()
        .expect("the program runs");
    let stdout = String::from_utf8_lossy(&out.stdout);
    assert!(
        out.status.success(),
        "{stdout}\n{}",
        String::from_utf8_lossy(&out.stderr)
    );
    assert_eq!(
        stdout.trim_end(),
        format!("frames 4 hash {HASH}"),
        "{stdout}"
    );
    let _ = std::fs::remove_dir_all(&root);
}

#[test]
fn a_jump_to_code_discovery_did_not_find_stops_with_the_report() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let (root, host, _) = build("e2e-channelf-stray", &stray());
    let unresolved = std::fs::read_to_string(host.join("unresolved.txt")).expect("unresolved.txt");
    assert!(unresolved.contains("0802"), "{unresolved}");
    let out = relift_proc::command(host.join("sample"))
        .args(["--headless", "--frames", "4", "--no-audio"])
        .env("RELIFT_REPORT_DIR", &root)
        .output()
        .expect("the program runs");
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(!out.status.success(), "{stderr}");
    assert!(stderr.contains("missed code"), "{stderr}");
    assert!(stderr.contains("0x2800"), "{stderr}");
    let _ = std::fs::remove_dir_all(&root);
}

#[test]
fn a_bank_picked_at_run_time_runs_the_code_lifted_for_every_bank() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let (root, host, stderr) = build("e2e-channelf-multicart", &multicart());
    assert!(stderr.contains("0 not lifted"), "{stderr}");
    assert!(stderr.contains("0 unresolved"), "{stderr}");
    assert!(stderr.contains("64 banks"), "{stderr}");
    let unresolved = std::fs::read_to_string(host.join("unresolved.txt")).expect("unresolved.txt");
    assert!(unresolved.is_empty(), "{unresolved}");
    let assumed = std::fs::read_to_string(host.join("assumed.txt")).expect("assumed.txt");
    assert!(assumed.is_empty(), "{assumed}");
    let out = relift_proc::command(host.join("sample"))
        .args(["--headless", "--frames", "4", "--no-audio"])
        .env("RELIFT_REPORT_DIR", &root)
        .output()
        .expect("the program runs");
    let stdout = String::from_utf8_lossy(&out.stdout);
    assert!(
        out.status.success(),
        "{stdout}\n{}",
        String::from_utf8_lossy(&out.stderr)
    );
    assert_eq!(
        stdout.trim_end(),
        format!("frames 4 hash {HASH}"),
        "{stdout}"
    );
    let _ = std::fs::remove_dir_all(&root);
}
