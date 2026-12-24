//! End to end for the Neo Geo Pocket guest: the synthetic Pocket Color
//! cartridge of `ngp_emit.rs` (three palette colors, one tile, a VBlank
//! user vector stored to 0x6FCC, `VECT_RTCGET` through `SWI 1`, interrupts
//! on) imported and built through the `relift` CLI with discovery alone,
//! then run headless for four frames; the picture's hash is the one the
//! hand-linked build of `ngp_emit.rs` gives. A second cartridge jumps to an
//! address no code was found for and stops with the shared stop report.
//! Skipped with a note when clang is not on `PATH`.

mod tiny;

const CART: usize = 0x20_0000;
const START: usize = 0x20_0040;

fn header(start: usize) -> Vec<u8> {
    let mut h = Vec::new();
    h.extend_from_slice(b" LICENSED BY SNK CORPORATION");
    h.extend_from_slice(&(start as u32).to_le_bytes());
    h.extend_from_slice(&[0x00, 0x00, 0x01, 0x10]);
    h.extend_from_slice(b"RELIFT TEST ");
    h.extend_from_slice(&[0; 16]);
    h
}

fn program(handler: u32) -> Vec<u8> {
    let mut p = vec![0x08, 0x6F, 0x4E];
    for (at, color) in [
        (0x8282u16, 0x000Fu16),
        (0x8284, 0x00F0),
        (0x8286, 0x0F00),
        (0x9000, 0x0001),
    ] {
        p.extend_from_slice(&[
            0xF1,
            at as u8,
            (at >> 8) as u8,
            0x02,
            color as u8,
            (color >> 8) as u8,
        ]);
    }
    for row in 0..8u16 {
        let at = 0xA010 + 2 * row;
        p.extend_from_slice(&[0xF1, at as u8, (at >> 8) as u8, 0x02, 0xE4, 0x1B]);
    }
    p.push(0x40);
    p.extend_from_slice(&handler.to_le_bytes());
    p.extend_from_slice(&[0xF1, 0xCC, 0x6F, 0x60]);
    p.extend_from_slice(&[0xC7, 0x31, 0xAA]);
    p.extend_from_slice(&[0xE7, 0x3C, 0x03, 0x00, 0x41, 0x00, 0x00]);
    p.push(0xF9);
    p.extend_from_slice(&[0x06, 0x00]);
    p.extend_from_slice(&[0x68, 0xFE]);
    p
}

const HANDLER: &[u8] = &[0xC1, 0x00, 0x42, 0x61, 0x08, 0x6F, 0x4E, 0x07];

fn cartridge() -> Vec<u8> {
    let handler = (START + program(0).len()) as u32;
    let mut rom = vec![0xFFu8; 0x8_0000];
    let h = header(START);
    rom[..h.len()].copy_from_slice(&h);
    let p = program(handler);
    let at = START - CART;
    rom[at..at + p.len()].copy_from_slice(&p);
    let hat = handler as usize - CART;
    rom[hat..hat + HANDLER.len()].copy_from_slice(HANDLER);
    rom
}

/// `LD XHL, 0x6000; JP (XHL)`: a jump into work RAM that holds nothing the
/// build found.
fn stray() -> Vec<u8> {
    let mut rom = vec![0xFFu8; 0x8_0000];
    let h = header(START);
    rom[..h.len()].copy_from_slice(&h);
    let code = [0x43, 0x00, 0x60, 0x00, 0x00, 0xB3, 0xD8];
    rom[START - CART..START - CART + code.len()].copy_from_slice(&code);
    rom
}

/// The hash `ngp_emit.rs` pins for the same cartridge after four frames.
const HASH: &str = "e1388af8bfef5213";

fn build(name: &str, rom: &[u8]) -> Option<(std::path::PathBuf, std::path::PathBuf)> {
    let root = tiny::scratch(name);
    let project = root.join("sample");
    std::fs::create_dir_all(&project).expect("the project dir is creatable");
    let image = root.join("cart.ngc");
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
    assert!(toml.contains("guest = \"ngp\""), "{toml}");
    assert!(toml.contains("console = \"ngpc\""), "{toml}");
    let out = tiny::relift(&project, &["--cache-dir", &cache, "-j", "4", "build"]);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{stderr}");
    assert!(stderr.contains("0 not lifted"), "{stderr}");
    Some((root.clone(), root.join("cache/projects/sample/build/host")))
}

#[test]
fn the_synthetic_cartridge_builds_through_the_cli_and_runs_headless() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let Some((root, host)) = build("e2e-ngp", &cartridge()) else {
        return;
    };
    let stderr = std::fs::read_to_string(host.join("unresolved.txt")).expect("unresolved.txt");
    assert!(stderr.is_empty(), "{stderr}");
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
fn a_jump_to_code_no_one_found_stops_with_the_stop_report() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let Some((root, host)) = build("e2e-ngp-stray", &stray()) else {
        return;
    };
    let unresolved = std::fs::read_to_string(host.join("unresolved.txt")).expect("unresolved.txt");
    assert!(unresolved.contains("RamUnknown"), "{unresolved}");
    let out = relift_proc::command(host.join("sample"))
        .args(["--headless", "--frames", "4", "--no-audio"])
        .env("RELIFT_REPORT_DIR", &root)
        .output()
        .expect("the program runs");
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert_eq!(out.status.code(), Some(70), "{stderr}");
    assert!(stderr.contains("missed code"), "{stderr}");
    assert!(stderr.contains("guest 0x006000 (work RAM"), "{stderr}");
    let _ = std::fs::remove_dir_all(&root);
}
