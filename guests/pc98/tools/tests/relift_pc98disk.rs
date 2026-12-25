//! `relift-pc98disk` as a subprocess over synthetic images.

use std::path::{Path, PathBuf};
use std::process::{Output, Stdio};

use relift_pc98_formats::synth::{self, Item};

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
    relift_proc::command(env!("CARGO_BIN_EXE_relift-pc98disk"))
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

fn json(out: &Output) -> serde_json::Value {
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    serde_json::from_slice(&out.stdout).expect("JSON output")
}

fn text(out: &Output) -> String {
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    String::from_utf8_lossy(&out.stdout).into_owned()
}

fn items() -> Vec<Item<'static>> {
    vec![
        Item::Label("SYNTHVOL"),
        Item::File("/HELLO.TXT", b"hello, synthetic world"),
        Item::Dir("/SUB"),
        Item::File("/SUB/DEEP.BIN", &[0xAB; 3000]),
    ]
}

#[test]
fn info_of_a_hard_disk() {
    let d = dir("pc98disk-hdi");
    let f = put(&d, "disk.hdi", &synth::hdd_hdi(&items()));
    let v = json(&tool(&d, &["info", path(&f), "--json"]));
    assert_eq!(v["format"], "HDI");
    assert_eq!(v["kind"], "hard disk");
    assert_eq!(v["geometry"]["cylinders"], 16);
    assert_eq!(v["boot"]["signature_55aa"], true);
    let p = &v["partitions"][0];
    assert_eq!(p["name"], "SYNTH");
    assert_eq!(p["bootable"], true);
    assert_eq!(p["span"]["first_lba"], 32);
    assert_eq!(p["volume"]["kind"], "FAT12");
    assert_eq!(p["volume"]["label"], "SYNTHVOL");
    assert_eq!(p["volume"]["bpb"]["bytes_per_sector"], 1024);
    let t = text(&tool(&d, &["info", path(&f)]));
    assert!(t.contains("format: HDI (hard disk)"), "{t}");
    assert!(t.contains("partition 0: 'SYNTH'"), "{t}");
    assert!(t.contains("bpb: 1024 bytes/sector"), "{t}");
}

#[test]
fn info_of_floppies() {
    let d = dir("pc98disk-fd");
    let f = put(&d, "boot.hdm", &synth::floppy_2hd_hdm(&items()));
    let v = json(&tool(&d, &["info", path(&f), "--json"]));
    assert_eq!(v["kind"], "floppy");
    assert_eq!(v["geometry"]["class"], "2HD 1.2M (1024-byte sectors)");
    assert_eq!(v["boot"]["ipl1"], true);
    assert_eq!(v["boot"]["has_bpb"], false);
    assert_eq!(v["volume"]["bpb_from_geometry"], true);
    assert_eq!(v["volume"]["bpb"]["media"], "0xFE");
    let t = text(&tool(&d, &["info", path(&f)]));
    assert!(t.contains("BPB from the geometry"), "{t}");
    let f = put(&d, "dd.img", &synth::floppy_2dd_raw(&items()));
    let v = json(&tool(&d, &["info", path(&f), "--json"]));
    assert_eq!(v["geometry"]["class"], "2DD 640K (512-byte sectors)");
}

#[test]
fn ls_and_cat() {
    let d = dir("pc98disk-ls");
    let f = put(&d, "disk.hdi", &synth::hdd_hdi(&items()));
    let t = text(&tool(&d, &["ls", path(&f)]));
    assert!(t.contains("HELLO.TXT"), "{t}");
    assert!(t.contains("<DIR>"), "{t}");
    assert!(t.contains("2026-06-15 10:30"), "{t}");
    let v = json(&tool(&d, &["ls", path(&f), "/SUB", "--json"]));
    let names: Vec<&str> = v
        .as_array()
        .unwrap()
        .iter()
        .map(|e| e["name"].as_str().unwrap())
        .collect();
    assert_eq!(names, [".", "..", "DEEP.BIN"]);
    let v = json(&tool(&d, &["ls", path(&f), "-r", "--json"]));
    assert_eq!(v.as_array().unwrap().len(), 3);
    assert_eq!(v[2]["path"], "/SUB/DEEP.BIN");
    assert_eq!(v[2]["size"], 3000);
    let t = text(&tool(&d, &["ls", path(&f), "/SUB", "-r"]));
    assert_eq!(t.lines().count(), 1, "{t}");
    let out = tool(&d, &["cat", path(&f), "/hello.txt"]);
    assert!(out.status.success());
    assert_eq!(out.stdout, b"hello, synthetic world");
    let out = tool(&d, &["cat", path(&f), "/SUB/DEEP.BIN", "--partition", "0"]);
    assert_eq!(out.stdout, vec![0xAB; 3000]);
    let f2 = put(&d, "boot.hdm", &synth::floppy_2hd_hdm(&items()));
    let out = tool(&d, &["cat", path(&f2), "/SUB/DEEP.BIN"]);
    assert_eq!(out.stdout.len(), 3000);
}

#[test]
fn exe_and_com() {
    let d = dir("pc98disk-exe");
    let mz = synth::mz(&[0x90; 512], 0x10, 4, 0x20, 0x100, &[(2, 0)]);
    let f = put(&d, "prog.exe", &mz);
    let v = json(&tool(&d, &["exe", path(&f), "--json"]));
    assert_eq!(v["type"], "MZ");
    assert_eq!(v["entry"]["cs"], 16);
    assert_eq!(v["entry"]["module_offset"], 0x104);
    assert_eq!(v["stack"]["sp"], 256);
    assert_eq!(v["relocations"][0]["offset"], 2);
    let t = text(&tool(&d, &["exe", path(&f)]));
    assert!(t.contains("entry: 0010:0004"), "{t}");
    let c = put(&d, "prog.com", &[0xC3]);
    let v = json(&tool(&d, &["exe", path(&c), "--json"]));
    assert_eq!(v["type"], "COM");
    assert_eq!(v["entry"], "0100");
    let t = text(&tool(&d, &["exe", path(&c)]));
    assert!(t.contains("COM: 1 bytes"), "{t}");
}

#[test]
fn font_files() {
    let d = dir("pc98disk-font");
    let f = put(&d, "font.rom", &synth::v98_font(7));
    let v = json(&tool(&d, &["font", path(&f), "--json"]));
    assert_eq!(v["layout"], "V98 FONT.ROM");
    assert_eq!(v["size"], 288_768);
    assert_eq!(v["regions"][1]["kind"], "ANK 8x16");
    assert_eq!(v["regions"][2]["offset"], 0x1800);
    let t = text(&tool(&d, &["font", path(&f)]));
    assert!(t.contains("kanji 16x16: offset 0x1800"), "{t}");
    let b = put(&d, "font.bmp", &synth::bmp_font(true, false));
    let v = json(&tool(&d, &["font", path(&b), "--json"]));
    assert_eq!(v["bitmap"]["bottom_up"], true);
    assert_eq!(v["regions"][1]["populated"], false);
    let t = text(&tool(&d, &["font", path(&b)]));
    assert!(t.contains("rows bottom up"), "{t}");
}

#[test]
fn errors_exit_1() {
    let d = dir("pc98disk-errors");
    let f = put(&d, "short.exe", b"MZ");
    let out = tool(&d, &["exe", path(&f)]);
    assert_eq!(out.status.code(), Some(1));
    let f = put(&d, "short.rom", &[0; 10]);
    assert_eq!(tool(&d, &["font", path(&f)]).status.code(), Some(1));
    let img = put(&d, "disk.hdi", &synth::hdd_hdi(&items()));
    let out = tool(&d, &["cat", path(&img), "/NOPE.TXT"]);
    assert_eq!(out.status.code(), Some(1));
    assert!(String::from_utf8_lossy(&out.stderr).contains("not found"));
    let out = tool(&d, &["ls", path(&d.join("missing.hdi"))]);
    assert_eq!(out.status.code(), Some(1));
    let junk = put(&d, "junk.bin", &[1, 2, 3]);
    assert_eq!(tool(&d, &["info", path(&junk)]).status.code(), Some(1));
}
