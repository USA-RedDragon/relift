//! `relift-mac68k` as a subprocess over synthetic images.

use std::path::{Path, PathBuf};
use std::process::{Output, Stdio};

use relift_mac68k_formats::synth::{self, File, Res};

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
    relift_proc::command(env!("CARGO_BIN_EXE_relift-mac68k"))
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

fn app_fork() -> Vec<u8> {
    let c0 = synth::code0(0x100, 0x40, &[(4, 1), (12, 1)]);
    let c1 = synth::code_near(0, 2, &[0x4E, 0x75]);
    synth::resource_fork(&[
        Res::new(b"CODE", 0, &c0),
        Res::new(b"CODE", 1, &c1).named("Main"),
        Res::new(
            b"vers",
            1,
            &synth::vers(0x01, 0x20, 0x80, 0, 0, "1.2", "Test 1.2"),
        ),
        Res::new(b"STR ", -5, b"\x01a").with_attrs(0x20),
    ])
}

fn volume() -> Vec<u8> {
    let f = File {
        name: "App".into(),
        file_type: *b"APPL",
        creator: *b"tst1",
        data: b"d".to_vec(),
        rsrc: app_fork(),
    };
    synth::hfs_800k("Test", &[f])
}

#[test]
fn info_describes_a_disk_copy_image_with_a_volume() {
    let d = dir("mac68k-info");
    let f = put(&d, "t.dc42", &synth::dc42("Disk", &volume()));
    let v = json(&tool(&d, &["info", path(&f), "--json"]));
    assert_eq!(v["container"], "dc42");
    assert_eq!(v["dc42"]["data_checksum_ok"], true);
    assert_eq!(v["volume"]["fs"], "HFS");
    assert_eq!(v["volume"]["name"], "Test");
    let text = tool(&d, &["info", path(&f)]);
    assert!(String::from_utf8_lossy(&text.stdout).contains("volume: HFS \"Test\""));
}

#[test]
fn info_lists_partitions_and_identifies_a_rom() {
    let d = dir("mac68k-apm");
    let f = put(&d, "t.img", &synth::apm_disk(&volume()));
    let v = json(&tool(&d, &["info", path(&f), "--json"]));
    let entries = v["partitions"]["entries"].as_array().expect("entries");
    assert!(entries.iter().any(|e| e["type"] == "Apple_HFS"));
    let r = put(&d, "x.rom", &synth::rom(256 * 1024, 0xB2E3_62A8));
    let v = json(&tool(&d, &["info", path(&r), "--json"]));
    assert_eq!(
        (v["kind"].as_str(), v["model"].as_str()),
        (Some("rom"), Some("Macintosh SE"))
    );
}

#[test]
fn files_lists_type_creator_and_fork_sizes() {
    let d = dir("mac68k-files");
    let f = put(&d, "t.img", &volume());
    let v = json(&tool(&d, &["files", path(&f), "--json"]));
    let item = &v["items"][0];
    assert_eq!(
        (
            item["path"].as_str(),
            item["type"].as_str(),
            item["creator"].as_str()
        ),
        (Some("/App"), Some("APPL"), Some("tst1"))
    );
    assert_eq!(item["data"], 1);
    assert_eq!(item["rsrc"], app_fork().len());
    let text = tool(&d, &["files", path(&f)]);
    assert!(String::from_utf8_lossy(&text.stdout).contains("APPL tst1"));
}

#[test]
fn rsrc_and_code_read_a_file_inside_an_image_and_a_macbinary() {
    let d = dir("mac68k-rsrc");
    let img = put(&d, "t.img", &volume());
    let target = format!("{}:/App", path(&img));
    let v = json(&tool(&d, &["rsrc", &target, "--json"]));
    let rows = v["resources"].as_array().expect("rows");
    assert_eq!(rows.len(), 4);
    let s = rows.iter().find(|r| r["type"] == "STR ").expect("STR");
    assert_eq!(
        (s["id"].as_i64(), s["attrs"][0].as_str()),
        (Some(-5), Some("purgeable"))
    );
    let vers = rows.iter().find(|r| r["type"] == "vers").expect("vers");
    assert_eq!(vers["vers"]["version"], "1.2.0");
    let c = json(&tool(&d, &["code", &target, "--json"]));
    assert_eq!(
        (c["above_a5"].as_u64(), c["below_a5"].as_u64()),
        (Some(0x100), Some(0x40))
    );
    assert_eq!(c["entries"].as_array().expect("entries").len(), 2);
    assert_eq!(c["segments"][0]["header"]["model"], "near");
    let app = File {
        name: "App".into(),
        file_type: *b"APPL",
        creator: *b"tst1",
        data: vec![],
        rsrc: app_fork(),
    };
    let mb = put(&d, "app.bin", &synth::macbinary(2, &app));
    let c = json(&tool(&d, &["code", path(&mb), "--json"]));
    assert_eq!(c["table_size"], 16);
    let bare = put(&d, "bare.rsrc", &app_fork());
    let text = tool(&d, &["rsrc", path(&bare)]);
    assert!(String::from_utf8_lossy(&text.stdout).contains("CODE"));
}

#[test]
fn errors_are_one_line_with_exit_one() {
    let d = dir("mac68k-err");
    let f = put(&d, "junk", b"abc");
    let out = tool(&d, &["info", path(&f)]);
    assert_eq!(out.status.code(), Some(1));
    let err = String::from_utf8_lossy(&out.stderr).into_owned();
    assert!(
        err.starts_with("relift-mac68k:") && err.lines().count() == 1,
        "{err}"
    );
    let out = tool(&d, &["rsrc", "nonexistent"]);
    assert_eq!(out.status.code(), Some(1));
}
