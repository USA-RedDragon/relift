//! `relift-apple2disk` as a subprocess over synthetic images.

use std::path::{Path, PathBuf};
use std::process::{Output, Stdio};

use relift_apple2_formats::sector::{Layout, nibblize};
use relift_apple2_formats::synth::{self, DosFile, ProFile, WozSpec};
use relift_apple2_formats::{Order, SectorImage};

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
    relift_proc::command(env!("CARGO_BIN_EXE_relift-apple2disk"))
        .args(args)
        .current_dir(dir)
        .stdin(Stdio::null())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .output()
        .expect("the tool runs")
}

fn json_of(dir: &Path, args: &[&str]) -> serde_json::Value {
    let out = tool(dir, args);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    serde_json::from_slice(&out.stdout).expect("JSON output")
}

fn path(p: &Path) -> &str {
    p.to_str().expect("utf-8 path")
}

fn dos_bytes() -> Vec<u8> {
    synth::dos33_disk(
        254,
        &[
            DosFile {
                name: "HELLO",
                kind: 4,
                locked: true,
                sectors: 12,
            },
            DosFile {
                name: "NOTES",
                kind: 0,
                locked: false,
                sectors: 3,
            },
        ],
    )
}

fn pro_bytes() -> Vec<u8> {
    synth::prodos_disk(
        "RELIFT",
        &[ProFile {
            name: "README",
            file_type: 4,
            blocks: 2,
            eof: 700,
        }],
        None,
    )
}

#[test]
fn info_reports_the_order_and_its_reasons() {
    let d = dir("apple2-info");
    let f = put(&d, "a.dsk", &dos_bytes());
    let v = json_of(&d, &["info", "--json", path(&f)]);
    assert_eq!(v["container"], "dsk");
    assert_eq!(v["order"]["order"], "dos");
    assert_eq!(v["order"]["ambiguous"], false);
    assert_eq!(v["order"]["source"], "probe");
    assert!(
        v["order"]["reasons"]
            .as_array()
            .expect("reasons")
            .iter()
            .any(|r| r.as_str().expect("text").contains("DOS 3.3 volume"))
    );
    let f = put(&d, "b.dsk", &pro_bytes());
    let v = json_of(&d, &["info", "--json", path(&f)]);
    assert_eq!(v["order"]["order"], "prodos");
    let f = put(&d, "c.dsk", &vec![0u8; 143_360]);
    let v = json_of(&d, &["info", "--json", path(&f)]);
    assert_eq!(v["order"]["ambiguous"], true);
    let t = String::from_utf8_lossy(&tool(&d, &["info", path(&f)]).stdout).into_owned();
    assert!(t.contains("ambiguous: yes"), "{t}");
}

#[test]
fn info_order_override() {
    let d = dir("apple2-order");
    let f = put(&d, "a.dsk", &dos_bytes());
    let v = json_of(&d, &["info", "--json", "--order", "prodos", path(&f)]);
    assert_eq!(v["order"]["order"], "prodos");
    assert_eq!(v["order"]["source"], "override");
    assert!(!v["warnings"].as_array().expect("warnings").is_empty());
    let out = tool(&d, &["info", "--order", "sideways", path(&f)]);
    assert_eq!(out.status.code(), Some(1));
}

#[test]
fn info_describes_woz_and_2mg() {
    let d = dir("apple2-woz");
    let img = SectorImage::new(dos_bytes(), Order::Dos).expect("image");
    let disk = nibblize(&img, Layout::default());
    let spec = WozSpec {
        meta: &[("title", "Synthetic")],
        write_protected: true,
        ..WozSpec::default()
    };
    let f = put(&d, "a.woz", &synth::woz2(&disk, &spec));
    let v = json_of(&d, &["info", "--json", path(&f)]);
    assert_eq!(v["container"], "woz2");
    assert_eq!(v["woz"]["crc"], "ok");
    assert_eq!(v["woz"]["write_protected"], true);
    assert_eq!(v["woz"]["compatible_hardware"][0], "Apple ][");
    assert_eq!(v["woz"]["meta"][0]["key"], "title");
    assert_eq!(v["woz"]["tracks"], 35);
    let bad = put(
        &d,
        "bad.woz",
        &synth::corrupt_crc(synth::woz2(&disk, &spec)),
    );
    let v = json_of(&d, &["info", "--json", path(&bad)]);
    assert!(
        v["woz"]["crc"]
            .as_str()
            .expect("crc")
            .starts_with("mismatch")
    );
    let f = put(
        &d,
        "a.2mg",
        &synth::twoimg(&dos_bytes(), 0, 0, Some(7), Some("hi")),
    );
    let v = json_of(&d, &["info", "--json", path(&f)]);
    assert_eq!(v["container"], "2mg");
    assert_eq!(v["twoimg"]["dos_volume"], 7);
    assert_eq!(v["twoimg"]["comment"], "hi");
    assert_eq!(v["order"]["source"], "header");
}

#[test]
fn catalog_lists_dos_and_prodos_files() {
    let d = dir("apple2-catalog");
    let f = put(&d, "a.do", &dos_bytes());
    let v = json_of(&d, &["catalog", "--json", path(&f)]);
    assert_eq!(v["kind"], "dos33");
    assert_eq!(v["entries"][0]["name"], "HELLO");
    assert_eq!(v["entries"][0]["type"], "B");
    assert_eq!(v["entries"][0]["locked"], true);
    assert_eq!(v["entries"][1]["sectors"], 3);
    let t = String::from_utf8_lossy(&tool(&d, &["catalog", path(&f)]).stdout).into_owned();
    assert!(t.contains("HELLO") && t.contains("NOTES"), "{t}");
    let f = put(&d, "b.po", &pro_bytes());
    let v = json_of(&d, &["catalog", "--json", path(&f)]);
    assert_eq!(v["kind"], "prodos");
    assert_eq!(v["name"], "RELIFT");
    assert_eq!(v["entries"][0]["path"], "README");
    assert_eq!(v["entries"][0]["eof"], 700);
    let f = put(&d, "blank.dsk", &vec![0u8; 143_360]);
    let out = tool(&d, &["catalog", path(&f)]);
    assert_eq!(out.status.code(), Some(1));
    assert!(String::from_utf8_lossy(&out.stderr).contains("no DOS 3.3 or ProDOS volume"));
}

#[test]
fn tracks_reports_bits_and_sectors() {
    let d = dir("apple2-tracks");
    let f = put(&d, "a.dsk", &dos_bytes());
    let v = json_of(&d, &["tracks", "--json", path(&f)]);
    let tracks = v["tracks"].as_array().expect("tracks");
    assert_eq!(tracks.len(), 104);
    assert_eq!(tracks[0]["quarter_track"], 0);
    assert_eq!(tracks[0]["sectors"], 16);
    assert_eq!(tracks[0]["checksum_errors"], 0);
    let bits = tracks[0]["bits"].as_u64().expect("bits");
    assert!((51_000..=51_200).contains(&bits), "{bits}");
    let f = put(&d, "d.d13", &synth::d13_image().data);
    let v = json_of(&d, &["tracks", "--json", path(&f)]);
    assert_eq!(v["tracks"][0]["sectors"], 13);
    assert_eq!(v["tracks"][0]["five_and_three"], true);
    let t = String::from_utf8_lossy(&tool(&d, &["tracks", path(&f)]).stdout).into_owned();
    assert!(t.contains("quarter"), "{t}");
}

#[test]
fn rom_classifies_by_size_and_reset_vector() {
    let d = dir("apple2-rom");
    let f = put(&d, "a.rom", &synth::rom_12k(0xFA62));
    let v = json_of(&d, &["rom", "--json", path(&f)]);
    assert_eq!(v["kind"], "main-12k");
    assert_eq!(v["reset"], 0xFA62);
    assert_eq!(v["models"][0], "ii");
    assert_eq!(v["models"][1], "iiplus");
    let f = put(&d, "b.rom", &synth::rom_16k(0xC25B));
    let v = json_of(&d, &["rom", "--json", path(&f)]);
    assert_eq!(v["models"], serde_json::json!(["iie", "iie-enh", "iic"]));
    let f = put(&d, "c.rom", &[0u8; 100]);
    let out = tool(&d, &["rom", path(&f)]);
    assert_eq!(out.status.code(), Some(1));
    let f = put(&d, "e.rom", &[0u8; 256]);
    let t = String::from_utf8_lossy(&tool(&d, &["rom", path(&f)]).stdout).into_owned();
    assert!(t.contains("diskii-prom"), "{t}");
}

#[test]
fn missing_and_unknown_files_exit_one() {
    let d = dir("apple2-bad");
    let out = tool(&d, &["info", "nothere.dsk"]);
    assert_eq!(out.status.code(), Some(1));
    let f = put(&d, "x.bin", &[1, 2, 3]);
    let out = tool(&d, &["info", path(&f)]);
    assert_eq!(out.status.code(), Some(1));
    assert!(String::from_utf8_lossy(&out.stderr).contains("unsupported"));
}
