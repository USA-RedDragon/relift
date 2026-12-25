//! `relift-zxfile` as a subprocess over synthetic files.

use std::path::{Path, PathBuf};
use std::process::{Output, Stdio};

use relift_zx_formats::synth::{self, CpcSpec, SpectrumSpec};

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

fn tool(dir: &Path, args: &[&str]) -> Output {
    relift_proc::command(env!("CARGO_BIN_EXE_relift-zxfile"))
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

fn json(d: &Path, name: &str, bytes: &[u8]) -> serde_json::Value {
    let f = put(d, name, bytes);
    let out = tool(d, &["info", "--json", path(&f)]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    serde_json::from_slice(&out.stdout).expect("JSON output")
}

#[test]
fn tap_json_lists_blocks_and_totals() {
    let d = dir("zxfile-tap");
    let v = json(
        &d,
        "game.tap",
        &synth::tap_code("HELLO", &[1, 2, 3, 4], 0x8000),
    );
    assert_eq!(v["kind"], "tap");
    assert_eq!(v["details"]["block_count"], 2);
    assert_eq!(v["details"]["blocks"][0]["name"], "header");
    assert!(
        v["details"]["blocks"][0]["detail"]
            .as_str()
            .expect("text")
            .contains("HELLO")
    );
    assert_eq!(v["details"]["blocks"][0]["pulses"], 8063 + 2 + 19 * 16);
    assert_eq!(v["details"]["clock_hz"], 3_500_000);
    assert!(v["details"]["tstates"].as_u64().expect("number") > 0);
}

#[test]
fn tzx_text_names_blocks() {
    let d = dir("zxfile-tzx");
    let file = synth::tzx_file(&[
        synth::pure_tone(2168, 10),
        synth::pause(100),
        synth::text("a note"),
    ]);
    let f = put(&d, "t.cdt", &file);
    let out = tool(&d, &["info", path(&f)]);
    assert!(out.status.success());
    let t = String::from_utf8_lossy(&out.stdout);
    assert!(t.contains("kind: tzx"), "{t}");
    assert!(t.contains("family: cpc"), "{t}");
    assert!(t.contains("pure tone"), "{t}");
    assert!(t.contains("a note"), "{t}");
    assert!(t.contains("version: 1.20"), "{t}");
}

#[test]
fn snapshots_report_registers_and_paging() {
    let d = dir("zxfile-snap");
    let spec = SpectrumSpec::default();
    let v = json(&d, "a.z80", &synth::z80_v3_128k(&spec));
    assert_eq!(v["kind"], "z80");
    assert_eq!(v["machine"], "zx128");
    assert_eq!(v["details"]["registers"]["pc"], 0x8000);
    assert_eq!(v["details"]["port_7ffd"], 0x10);
    assert_eq!(v["details"]["ay"]["selected"], 7);
    assert_eq!(v["details"]["banks"].as_array().expect("array").len(), 8);
    let v = json(&d, "b.sna", &synth::sna_48k(&spec));
    assert_eq!(v["machine"], "zx48");
    assert_eq!(v["details"]["registers"]["sp"], 0xFF00);
    let v = json(&d, "c.sna", &synth::cpc_sna(&CpcSpec::default()));
    assert_eq!(v["kind"], "sna-cpc");
    assert_eq!(v["machine"], "cpc6128");
    assert_eq!(v["details"]["cpc"]["upper_rom"], 7);
    assert_eq!(v["details"]["cpc"]["ppi"][3], 0x82);
}

#[test]
fn disks_report_geometry_and_directory() {
    let d = dir("zxfile-dsk");
    let v = json(&d, "d.dsk", &synth::cpc_data_disk());
    assert_eq!(v["kind"], "edsk");
    assert_eq!(v["details"]["layout"], "cpc-data");
    assert_eq!(v["details"]["cylinders"], 40);
    assert_eq!(v["details"]["directory"][0]["name"], "GAME.BIN");
    assert!(
        v["details"]["directory"][0]["header"]
            .as_str()
            .expect("text")
            .contains("Amsdos")
    );
    let v = json(&d, "w.dsk", &synth::edsk_protected());
    assert_eq!(v["kind"], "edsk");
    assert_eq!(v["details"]["weak_sectors"], 1);
    assert_eq!(v["details"]["tracks"][1]["sectors"][3]["copies"], 3);
    assert_eq!(v["details"]["tracks"][3]["present"], false);
}

#[test]
fn roms_are_hashed() {
    let d = dir("zxfile-rom");
    let v = json(&d, "x.rom", &synth::unknown_rom(16384));
    assert_eq!(v["kind"], "rom");
    assert_eq!(v["details"]["sha256"].as_str().expect("text").len(), 64);
    assert!(v["details"]["name"].is_null());
}

#[test]
fn errors_are_one_line() {
    let d = dir("zxfile-err");
    let f = put(&d, "junk.bin", &[1, 2, 3]);
    let out = tool(&d, &["info", path(&f)]);
    assert!(!out.status.success());
    let e = String::from_utf8_lossy(&out.stderr);
    assert!(e.starts_with("relift-zxfile:"), "{e}");
    assert_eq!(e.trim_end().lines().count(), 1);
    let f = put(&d, "bad.tzx", b"ZXTape!\x1a\x01\x14\x10\x00");
    let out = tool(&d, &["info", path(&f)]);
    assert!(!out.status.success());
    assert!(String::from_utf8_lossy(&out.stderr).contains("malformed"));
}
