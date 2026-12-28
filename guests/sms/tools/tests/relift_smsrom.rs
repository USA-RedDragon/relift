//! `relift-smsrom` as a subprocess over synthetic ROMs.

use std::path::{Path, PathBuf};
use std::process::{Output, Stdio};

use relift_sms_formats::synth::{self, ColecoSpec, MsxSpec, Spec};

fn dir(name: &str) -> PathBuf {
    let d = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join(name);
    let _ = std::fs::remove_dir_all(&d);
    std::fs::create_dir_all(&d).expect("the scratch dir is creatable");
    d
}

fn put(dir: &Path, name: &str, bytes: &[u8]) -> PathBuf {
    let p = dir.join(name);
    relift_cache::write_if_changed(&p, bytes).expect("the fixture is writable");
    p
}

fn smsrom(dir: &Path, args: &[&str]) -> Output {
    relift_proc::command(env!("CARGO_BIN_EXE_relift-smsrom"))
        .args(args)
        .current_dir(dir)
        .stdin(Stdio::null())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .output()
        .expect("the tool runs")
}

fn path(p: &Path) -> &str {
    p.to_str().expect("utf-8 path")
}

#[test]
fn json_reports_everything() {
    let d = dir("smsrom-json");
    let rom = synth::rom(&Spec {
        len: 8 * 0x4000,
        size_code: 0xF,
        stores: vec![0xFFFF],
        ..Spec::default()
    });
    let f = put(&d, "game.GG", &rom);
    let out = smsrom(&d, &["info", path(&f), "--json"]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let v: serde_json::Value = serde_json::from_slice(&out.stdout).expect("JSON output");
    assert_eq!(v["banks"], 8);
    assert_eq!(v["system"], "sms");
    assert_eq!(v["system_source"], "header");
    assert_eq!(v["header"]["offset"], 0x7FF0);
    assert_eq!(v["header"]["region"], "SMS Export");
    assert_eq!(v["header"]["checksum"]["ok"], true);
    assert_eq!(v["mapper"]["kind"], "sega");
    assert_eq!(v["mapper"]["sega_stores"], 1);
}

fn header_size_fixture(code: u8) -> Vec<u8> {
    let mut rom = vec![0xc9; 0x8000];
    rom[..3].copy_from_slice(&[0xc3, 0x10, 0x00]);
    rom[0x10..0x12].copy_from_slice(&[0x18, 0xfe]);
    rom[0x7ff0..0x7ff8].copy_from_slice(b"TMR SEGA");
    rom[0x7ffe] = 0x5a;
    rom[0x7fff] = 0x40 | code;
    rom
}

#[test]
fn info_reports_all_nominal_header_size_nibbles() {
    let d = dir("smsrom-header-size-info");
    let nominal = [
        Some(262_144),
        Some(524_288),
        Some(1_048_576),
        None,
        None,
        None,
        None,
        None,
        None,
        None,
        Some(8_192),
        Some(16_384),
        Some(32_768),
        Some(49_152),
        Some(65_536),
        Some(131_072),
    ];
    for (code, bytes) in (0u8..16).zip(nominal) {
        let rom = header_size_fixture(code);
        let f = put(&d, "header.sms", &rom);
        let out = smsrom(&d, &["info", path(&f), "--json"]);
        assert!(out.status.success(), "code ${code:X}: {:?}", out.stderr);
        let report: serde_json::Value = serde_json::from_slice(&out.stdout).expect("JSON output");
        let h = &report["header"];
        assert_eq!(h["region_code"], 4, "code ${code:X}");
        assert_eq!(h["size_code"], code, "code ${code:X}");
        let expected = serde_json::json!(bytes);
        assert_eq!(
            h.get("size_bytes"),
            Some(&expected),
            "nominal size for code ${code:X}"
        );
        let out = smsrom(&d, &["info", path(&f)]);
        assert!(out.status.success(), "code ${code:X}: {:?}", out.stderr);
        let text = String::from_utf8_lossy(&out.stdout);
        let size = bytes.map_or_else(|| "unused".to_owned(), |n| format!("{n} bytes"));
        let line = format!("  size code: ${code:X} ({size})");
        assert!(text.lines().any(|l| l == line), "{text}");
    }
}

#[test]
fn lift_keeps_bytes_when_nominal_size_disagrees_with_the_file() {
    for (code, case) in [(0x0a, "smaller"), (0x0f, "larger")] {
        let d = dir(&format!("smsrom-header-size-{case}"));
        let rom = header_size_fixture(code);
        let f = put(&d, "header.sms", &rom);
        let out = smsrom(&d, &["lift", path(&f), "--out", "."]);
        assert!(out.status.success(), "{case}: {:?}", out.stderr);
        let artifact = std::fs::read(d.join("c/rom.bin")).expect("lifted cart image");
        assert_eq!(artifact.len(), rom.len(), "{case}: emitted image length");
        assert!(artifact == rom, "{case}: emitted image contents changed");
    }
}

#[test]
fn text_reports_the_main_lines() {
    let d = dir("smsrom-text");
    let rom = synth::rom(&Spec {
        len: 3 * 0x4000,
        copier_header: true,
        header_at: None,
        ..Spec::default()
    });
    let f = put(&d, "game.sg", &rom);
    let out = smsrom(&d, &["info", path(&f)]);
    assert!(out.status.success());
    let t = String::from_utf8_lossy(&out.stdout);
    assert!(t.contains("system: sg1000 (from extension)"), "{t}");
    assert!(t.contains("copier header skipped"), "{t}");
    assert!(t.contains("not a power of two"), "{t}");
    assert!(t.contains("header: none"), "{t}");
    assert!(t.contains("mapper: none"), "{t}");
}

#[test]
fn an_empty_file_is_one_line_on_stderr() {
    let d = dir("smsrom-empty");
    let f = put(&d, "e.sms", &[]);
    let out = smsrom(&d, &["info", path(&f)]);
    assert_eq!(out.status.code(), Some(1));
    let e = String::from_utf8_lossy(&out.stderr);
    assert!(e.contains("malformed"), "{e}");
}

#[test]
fn lift_emits_a_short_game_gear_rom_without_a_trace() {
    let d = dir("smsrom-static");
    let mut rom = vec![0xc9; 0x2000];
    rom[..3].copy_from_slice(&[0xc3, 0x10, 0x20]);
    rom[0x10..0x12].copy_from_slice(&[0x18, 0xfe]);
    let f = put(&d, "fixture.gg", &rom);
    let out = smsrom(&d, &["lift", path(&f), "--out", "."]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    assert!(d.join("c/b000_0").is_dir());
    assert_eq!(std::fs::read(d.join("c/rom.bin")).unwrap(), rom);
}

#[test]
fn functions_follows_a_call() {
    let d = dir("smsrom-functions");
    let mut rom = vec![0xFFu8; 0x8000];
    let code = [0x31, 0xF0, 0xDF, 0xCD, 0x00, 0x10, 0x76, 0x18, 0xFD];
    rom[..code.len()].copy_from_slice(&code);
    rom[0x38..0x3A].copy_from_slice(&[0xFB, 0xC9]);
    rom[0x66..0x68].copy_from_slice(&[0xED, 0x45]);
    rom[0x1000..0x1002].copy_from_slice(&[0x00, 0xC9]);
    let f = put(&d, "fixture.sms", &rom);
    let out = smsrom(&d, &["functions", path(&f), "--json"]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let report: serde_json::Value = serde_json::from_slice(&out.stdout).expect("JSON output");
    let addrs: Vec<u64> = report["instructions"]
        .as_array()
        .expect("instructions")
        .iter()
        .filter_map(|i| i["addr"].as_u64())
        .collect();
    for addr in [0, 3, 6, 7, 0x1000, 0x1001] {
        assert!(addrs.contains(&addr), "{addr:#x} in {addrs:?}");
    }
    assert_eq!(report["unresolved"].as_array().map(Vec::len), Some(0));
    let text = smsrom(&d, &["functions", path(&f)]);
    assert!(String::from_utf8_lossy(&text.stdout).contains("unresolved: 0"));
}

#[test]
fn info_reports_coleco_text_and_json() {
    let d = dir("smsrom-cv");
    let rom = synth::coleco_rom(&ColecoSpec::default());
    let f = put(&d, "game.col", &rom);
    let out = smsrom(&d, &["info", path(&f)]);
    assert!(out.status.success());
    let t = String::from_utf8_lossy(&out.stdout);
    assert!(t.contains("system: cv (from extension)"), "{t}");
    assert!(t.contains("boot: title-screen"), "{t}");
    assert!(t.contains("start: $8040"), "{t}");
    assert!(t.contains("title: LINE2/LINE1/1983"), "{t}");
    let out = smsrom(&d, &["info", path(&f), "--json"]);
    let v: serde_json::Value = serde_json::from_slice(&out.stdout).expect("JSON output");
    assert_eq!(v["system"], "cv");
    assert_eq!(v["coleco"]["start"], 0x8040);
    assert_eq!(v["coleco"]["boot"], "title-screen");
    assert_eq!(v["mapper"]["kind"], "none");
}

#[test]
fn info_reports_msx_text_and_json() {
    let d = dir("smsrom-msx");
    let rom = synth::msx_rom(&MsxSpec {
        len: 0x20000,
        stores: vec![0x6000, 0x6800, 0x7000, 0x7800],
        ..MsxSpec::default()
    });
    let f = put(&d, "game.rom", &rom);
    let out = smsrom(&d, &["info", path(&f)]);
    assert!(out.status.success());
    let t = String::from_utf8_lossy(&out.stdout);
    assert!(t.contains("system: msx1"), "{t}");
    assert!(t.contains("init: $4010"), "{t}");
    assert!(t.contains("mapper: ascii8"), "{t}");
    let out = smsrom(&d, &["info", path(&f), "--json"]);
    let v: serde_json::Value = serde_json::from_slice(&out.stdout).expect("JSON output");
    assert_eq!(v["system"], "msx1");
    assert_eq!(v["msx"]["load_address"], 0x4000);
    assert_eq!(v["mapper"]["kind"], "ascii8");
    assert_eq!(v["msx_stores"]["ascii8"], 2);
}

#[test]
fn sms_json_has_no_new_keys() {
    let d = dir("smsrom-sms-keys");
    let f = put(&d, "g.sms", &synth::rom(&Spec::default()));
    let out = smsrom(&d, &["info", path(&f), "--json"]);
    let v: serde_json::Value = serde_json::from_slice(&out.stdout).expect("JSON output");
    assert!(v.get("coleco").is_none() && v.get("msx").is_none());
}
