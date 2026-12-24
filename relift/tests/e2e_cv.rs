//! End to end for the ColecoVision: a generated test cartridge and a tiny
//! test BIOS of our own go through `relift import` and `relift build`, with
//! the code found by discovery (no trace), and the program runs headless.
//!
//! The BIOS sets the stack, turns on the TMS9918A's frame interrupt and
//! jumps to the start address of the cartridge header; its NMI vector jumps
//! to the header's NMI hook. The cartridge loads the VDP's registers, fills
//! VRAM with 16 KiB of pseudo-random bytes, and on every NMI counts frames
//! and reads both controllers in joystick and keypad mode; after each NMI it
//! moves a sprite and changes a PSG tone, and every 64 frames it switches
//! between graphics 1, graphics 2, text and multicolor. The CRCs of five
//! frames and the RAM hashes at the start of line 192 of four of them are
//! those the ares ColecoVision core gives for the same images (the lane's
//! `sega-oracle --system cv`). A second cartridge, a 64 KiB MegaCart,
//! selects banks by reads of 0xFFC0 to 0xFFFF and runs code in two of them.
//! Skipped with a note when clang is not on `PATH`.

mod tiny;

use std::path::Path;

/// The test BIOS: reset and the NMI vector.
const BIOS: &[(usize, &str)] = &[
    (0x0000, "F3 310074 3EE0D3BF 3E81D3BF 2A0A80 E9"),
    (0x0066, "C32180"),
];

/// The cartridge: the header, the NMI handler, the setup and the main
/// loop, each as (cartridge offset, bytes).
const CART: &[(usize, &str)] = &[
    (
        0x0000,
        "55AA 0000 0000 0000 0000 0081 \
         C90000 C90000 C90000 C90000 C90000 C90000 C90000 C34080",
    ),
    (
        0x0040,
        "F5 DBBF 320070 3A0170 3C 320170 D3C0 DBFC 320270 D380 DBFC 320470 DBFE 320570 F1 ED45",
    ),
    (
        0x0100,
        "210082 01BF10 EDB3 3E00D3BF 3E40D3BF 210090 0EBE 1640 0600EDB3 15 20F9 \
         3EE0D3BF 3E81D3BF",
    ),
    (
        0x0126,
        "76 3A0170 E63F 2018 3A0370 3C E603 320370 6F 2600 292929 111082 19 01BF08 EDB3 \
         3E00D3BF 3E5BD3BF 3A0170 D3BE 87 D3BE 3A0170 E60F F680 D3FF 3E05D3FF 3E90D3FF 18BD",
    ),
];

/// The register writes: the setup at 0x200 (the frame interrupt off while
/// VRAM fills), then one per mode at 0x210.
const TABLES: &[(usize, &str)] = &[
    (0x0200, "0080C0810E8280830084368503 86F487"),
    (0x0210, "0080E08180830084"),
    (0x0218, "0280E081FF830384"),
    (0x0220, "0080F08180830084"),
    (0x0228, "0080E88180830084"),
];

/// The MegaCart: the header and start code in the last bank (shown at
/// 0x8000), and code in banks 1 and 2 that the start code calls at 0xC000
/// after reading 0xFFC1 and 0xFFC2; every 32 frames it starts over.
const MEGA: &[(usize, &str)] = &[
    (
        0xC000,
        "55AA 0000 0000 0000 0000 0081 \
         C90000 C90000 C90000 C90000 C90000 C90000 C90000 C34080",
    ),
    (0xC040, "F5 DBBF 3A0170 3C 320170 F1 ED45"),
    (
        0xC100,
        "3AC1FF 320070 CD00C0 3AC2FF 320270 CD00C0 3EE0D3BF 3E81D3BF 76 3A0170 E61F 20F8 C30081",
    ),
    (0x4000, "3A1070 3C 321070 C9"),
    (0x8000, "3A1170 3C 321170 C9"),
];

/// The joystick and fire buttons held at some frames, as the oracle's
/// `input.tsv` (frame and mask): right, then fire and up, then left and the
/// right fire button.
const INPUT: &str = "0\t0\n90\t8\n100\t0\n150\t11\n160\t0\n210\t24\n230\t0\n";

fn hex(s: &str) -> Vec<u8> {
    let s: String = s.chars().filter(char::is_ascii_hexdigit).collect();
    (0..s.len() / 2)
        .map(|k| u8::from_str_radix(&s[2 * k..2 * k + 2], 16).expect("hex"))
        .collect()
}

fn image(size: usize, fill: u8, parts: &[&[(usize, &str)]]) -> Vec<u8> {
    let mut out = vec![fill; size];
    for (at, h) in parts.iter().flat_map(|p| p.iter()) {
        let b = hex(h);
        out[*at..*at + b.len()].copy_from_slice(&b);
    }
    out
}

/// The test BIOS, 8 KiB with 0xFF past its code.
fn bios() -> Vec<u8> {
    image(0x2000, 0xFF, &[BIOS])
}

fn cart() -> Vec<u8> {
    let mut rom = image(0x8000, 0, &[CART, TABLES]);
    let mut x: u32 = 0x1234_5678;
    for b in &mut rom[0x1000..0x5000] {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        *b = x as u8;
    }
    rom
}

fn mega() -> Vec<u8> {
    image(0x10000, 0, &[MEGA])
}

/// Imports and builds `rom` as `name.col` with the test BIOS, checks that
/// every discovered instruction lifted, and runs it headless for `frames`;
/// returns the frame log and the RAM log.
fn run(name: &str, rom: &[u8], frames: u32, input: Option<&str>) -> (String, String) {
    let root = tiny::scratch(&format!("e2e-cv-{name}"));
    let project = root.join("sample");
    std::fs::create_dir_all(&project).expect("the project dir is creatable");
    let image = root.join(format!("{name}.col"));
    relift_cache::write_if_changed(&image, rom).expect("the ROM is writable");
    relift_cache::write_if_changed(&project.join("bios.bin"), &bios()).expect("the BIOS");
    let cache = root.join("cache").display().to_string();
    let out = tiny::relift(
        &project,
        &[
            "--cache-dir",
            &cache,
            "import",
            &image.display().to_string(),
        ],
    );
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let manifest = project.join("relift.toml");
    let toml = std::fs::read_to_string(&manifest).expect("relift.toml");
    assert!(toml.contains("console = \"cv\""), "{toml}");
    let toml = toml.replace("[game]\n", "[game]\nbios = \"bios.bin\"\n");
    relift_cache::write_if_changed(&manifest, toml.as_bytes()).expect("relift.toml is writable");
    let out = tiny::relift_env(
        &project,
        &["--cache-dir", &cache, "-j", "4", "build"],
        &[("RELIFT_SMS_TRACE", "")],
    );
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{stderr}");
    assert!(stderr.contains("0 instructions not lifted"), "{stderr}");
    let log = root.join("frames.tsv");
    let ram_log = root.join("ram.tsv");
    let mut cmd = relift_proc::command(root.join("cache/projects/sample/build/host/sample"));
    cmd.args(["--headless", "--no-audio", "--frames"])
        .arg(frames.to_string())
        .arg("--frame-log")
        .arg(&log)
        .arg("--ram-log")
        .arg(&ram_log)
        .env("RELIFT_REPORT_DIR", &root);
    if let Some(text) = input {
        let path = root.join("input.tsv");
        relift_cache::write_if_changed(&path, text.as_bytes()).expect("the input is writable");
        cmd.arg("--input").arg(&path);
    }
    let out = cmd.output().expect("the program runs");
    assert!(
        out.status.success(),
        "{}\n{}",
        String::from_utf8_lossy(&out.stdout),
        String::from_utf8_lossy(&out.stderr)
    );
    let logs = (
        std::fs::read_to_string(&log).expect("the frame log"),
        std::fs::read_to_string(&ram_log).expect("the RAM log"),
    );
    remove(&root);
    logs
}

fn remove(root: &Path) {
    let _ = std::fs::remove_dir_all(root);
}

fn field(text: &str, frame: &str) -> Option<String> {
    text.lines()
        .find(|l| l.split('\t').next() == Some(frame))
        .and_then(|l| l.split('\t').nth(1))
        .map(str::to_string)
}

#[test]
fn the_colecovision_test_cartridge_matches_ares_in_every_mode() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let rom = cart();
    assert_eq!(rom[0x0168], 0xBD);
    let (log, ram_log) = run("modes", &rom, 300, Some(INPUT));
    for (frame, want) in [
        ("59", "00b5bdc0"),
        ("119", "7d7915e6"),
        ("179", "a31e0196"),
        ("239", "b21cc470"),
        ("299", "0c58f970"),
    ] {
        assert_eq!(field(&log, frame).as_deref(), Some(want), "frame {frame}");
    }
    for (frame, want) in [
        ("59", "7ccb4e4d"),
        ("119", "d065126a"),
        ("179", "9857daa3"),
        ("239", "73069a80"),
    ] {
        assert_eq!(
            field(&ram_log, frame).as_deref(),
            Some(want),
            "RAM at frame {frame}"
        );
    }
}

#[test]
fn a_megacart_runs_code_in_the_banks_its_reads_select() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let (log, ram_log) = run("mega", &mega(), 120, None);
    assert_eq!(field(&log, "119").as_deref(), Some("9b32eafb"));
    for (frame, want) in [("30", "45861509"), ("100", "83176ea3"), ("118", "047b20d3")] {
        assert_eq!(
            field(&ram_log, frame).as_deref(),
            Some(want),
            "RAM at frame {frame}"
        );
    }
}
