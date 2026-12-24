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
//! The same cartridge also runs with no `game.bios`, on the ColecoJam BIOS
//! relift ships, lifted by discovery alone: with its `55 AA` header the
//! BIOS starts it at once, with `AA 55` after the BIOS's title screen,
//! which the fire button held at frame 150 ends. The frame CRCs and RAM
//! hashes are again those of ares with the same BIOS image and input. A
//! further cartridge reads the keypad and controller 2; its input script
//! names the buttons as the oracle's does and ares gives the same numbers.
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

/// The NMI handler of the keypad cartridge: as the main cartridge's, and
/// controller 2's stick read as well, into 0x7006.
const KEYPAD: &[(usize, &str)] = &[(
    0x0040,
    "F5 DBBF 320070 3A0170 3C 320170 D3C0 DBFC 320270 DBFF 320670 D380 DBFC 320470 DBFE 320570 F1 ED45",
)];

/// The input script of the keypad cartridge, in the oracle's own form
/// (`frame button hold`, keys as `k0` to `k9`, `kstar` and `kpound`): every
/// key alone, two keys together, both fire buttons, controller 2's stick and
/// a held key across several frames.
const KEYPAD_INPUT: &str = "\
60 k1 6\n70 k2 6\n80 k3 6\n90 k4 6\n100 k5 6\n110 k6 6\n120 k7 6\n130 k8 6\n\
140 k9 6\n150 kstar 6\n160 k0 6\n170 kpound 6\n180 k3 8\n180 k9 8\n\
200 fire2 6\n210 fire 6\n220 p2.up 6\n220 p2.fire 6\n230 p2.left 6\n\
230 p2.down 6\n240 left 6\n240 up 6\n250 k5 20\n";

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

fn keypad_cart() -> Vec<u8> {
    let mut rom = cart();
    for (at, h) in KEYPAD {
        let b = hex(h);
        rom[*at..*at + b.len()].copy_from_slice(&b);
    }
    rom
}

fn mega() -> Vec<u8> {
    image(0x10000, 0, &[MEGA])
}

/// The BIOS a test build uses.
enum Bios {
    /// The test BIOS, named by `game.bios`.
    Test,
    /// No `game.bios`: the build's default.
    Default,
}

/// Imports and builds `rom` as `name.col` with `bios`, checks that every
/// discovered instruction lifted and that the build names its BIOS, and
/// runs it headless for `frames`; returns the frame log, the RAM log and
/// the program's `--relift-info` document.
fn run(
    name: &str,
    rom: &[u8],
    frames: u32,
    input: Option<&str>,
    bios: &Bios,
) -> (String, String, serde_json::Value) {
    let root = tiny::scratch(&format!("e2e-cv-{name}"));
    let project = root.join("sample");
    std::fs::create_dir_all(&project).expect("the project dir is creatable");
    let image = root.join(format!("{name}.col"));
    relift_cache::write_if_changed(&image, rom).expect("the ROM is writable");
    if matches!(bios, Bios::Test) {
        relift_cache::write_if_changed(&project.join("bios.bin"), &self::bios()).expect("the BIOS");
    }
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
    let toml = match bios {
        Bios::Test => toml.replace("[game]\n", "[game]\nbios = \"bios.bin\"\n"),
        Bios::Default => toml,
    };
    relift_cache::write_if_changed(&manifest, toml.as_bytes()).expect("relift.toml is writable");
    let out = tiny::relift_env(
        &project,
        &["--cache-dir", &cache, "-j", "4", "build"],
        &[("RELIFT_SMS_TRACE", "")],
    );
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{stderr}");
    assert!(stderr.contains("0 instructions not lifted"), "{stderr}");
    let named = match bios {
        Bios::Test => "bios: bios.bin (game.bios)".to_string(),
        Bios::Default => format!(
            "bios: {} ({}, default)",
            relift_sms_formats::bios::COLECOJAM.name,
            relift_sms_formats::bios::COLECOJAM.license
        ),
    };
    assert!(stderr.contains(&named), "{stderr}");
    if matches!(bios, Bios::Test) {
        let toml = std::fs::read_to_string(&manifest).expect("relift.toml");
        let want = relift_nds_formats::checksum::hex(&relift_switch_formats::sha256(&self::bios()));
        assert!(
            toml.contains(&format!("bios = \"bios.bin\"\nbios_sha256 = \"{want}\"")),
            "{toml}"
        );
        let copy = root.join("cache/projects/sample/import/bios.bin");
        assert_eq!(
            std::fs::read(&copy).expect("the imported BIOS"),
            self::bios()
        );
        std::fs::remove_file(project.join("bios.bin")).expect("the original goes");
        let out = tiny::relift(&project, &["--cache-dir", &cache, "-j", "4", "build"]);
        assert!(
            out.status.success(),
            "{}",
            String::from_utf8_lossy(&out.stderr)
        );
    }
    let exe = root.join("cache/projects/sample/build/host/sample");
    let out = relift_proc::command(&exe)
        .arg("--relift-info")
        .output()
        .expect("the program prints its document");
    assert!(out.status.success());
    let info: serde_json::Value = serde_json::from_slice(&out.stdout).expect("a JSON document");
    let log = root.join("frames.tsv");
    let ram_log = root.join("ram.tsv");
    let mut cmd = relift_proc::command(&exe);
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
        info,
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
    let (log, ram_log, info) = run("modes", &rom, 300, Some(INPUT), &Bios::Test);
    assert_eq!(info["bios"]["origin"], "game.bios");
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
    let (log, ram_log, _) = run("mega", &mega(), 120, None, &Bios::Test);
    assert_eq!(field(&log, "119").as_deref(), Some("9b32eafb"));
    for (frame, want) in [("30", "45861509"), ("100", "83176ea3"), ("118", "047b20d3")] {
        assert_eq!(
            field(&ram_log, frame).as_deref(),
            Some(want),
            "RAM at frame {frame}"
        );
    }
}

/// Checks a run on the default BIOS against the ares numbers.
fn check_default(
    log: &str,
    ram_log: &str,
    info: &serde_json::Value,
    frames: &[(&str, &str, &str)],
) {
    let image = &relift_sms_formats::bios::COLECOJAM;
    assert_eq!(info["bios"]["origin"], "default");
    assert_eq!(info["bios"]["name"], image.name);
    assert_eq!(info["bios"]["license"], image.license);
    assert_eq!(info["bios"]["sha256"], image.sha256);
    for (frame, crc, ram) in frames {
        assert_eq!(field(log, frame).as_deref(), Some(*crc), "frame {frame}");
        assert_eq!(
            field(ram_log, frame).as_deref(),
            Some(*ram),
            "RAM at frame {frame}"
        );
    }
}

#[test]
fn with_no_bios_named_the_shipped_colecojam_bios_starts_a_55aa_cartridge() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let (log, ram_log, info) = run("default", &cart(), 300, Some(INPUT), &Bios::Default);
    check_default(
        &log,
        &ram_log,
        &info,
        &[
            ("59", "00b5bdc0", "eec715b2"),
            ("119", "7d7915e6", "71ee0dc1"),
            ("179", "a31e0196", "3b0da51c"),
            ("239", "b21cc470", "26eea36b"),
            ("299", "0c58f970", "6b5990a2"),
        ],
    );
}

#[test]
fn the_shipped_colecojam_bios_shows_its_title_before_an_aa55_cartridge() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let mut rom = cart();
    rom[..2].copy_from_slice(&[0xAA, 0x55]);
    let (log, ram_log, info) = run("title", &rom, 610, Some(INPUT), &Bios::Default);
    check_default(
        &log,
        &ram_log,
        &info,
        &[
            ("59", "044eaabe", "51463aae"),
            ("155", "044eaabe", "5348d7cb"),
            ("179", "09993aa0", "af965bdc"),
            ("239", "1bbf920e", "82d4284f"),
            ("599", "a31e0196", "adb00083"),
        ],
    );
}

#[test]
fn a_named_button_script_of_keypad_presses_matches_ares_on_the_default_bios() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let (log, ram_log, info) = run(
        "keypad",
        &keypad_cart(),
        300,
        Some(KEYPAD_INPUT),
        &Bios::Default,
    );
    check_default(
        &log,
        &ram_log,
        &info,
        &[
            ("65", "5bb0dfa4", "c1513141"),
            ("75", "d9d2f4f3", "74d766aa"),
            ("85", "111ab9b7", "fe438d0f"),
            ("95", "2f390ccf", "b93ea023"),
            ("105", "90085c3c", "13aaec34"),
            ("115", "5fd313ce", "1e5bb5bf"),
            ("125", "409d14b0", "f3b3327a"),
            ("135", "a31e0196", "1a79b5dd"),
            ("145", "a31e0196", "35c921dd"),
            ("155", "a31e0196", "33f6f0f5"),
            ("165", "a31e0196", "5ba134f4"),
            ("175", "a31e0196", "6a66914e"),
            ("185", "a31e0196", "ca8bb01b"),
            ("205", "b21cc470", "f5e4b39e"),
            ("215", "b21cc470", "c7d638fc"),
            ("225", "b21cc470", "7053e13b"),
            ("235", "b21cc470", "c7dbbc20"),
            ("245", "b21cc470", "ce089183"),
            ("255", "6667123b", "1079d8e4"),
            ("268", "3ea92ad4", "edfa2396"),
        ],
    );
}
