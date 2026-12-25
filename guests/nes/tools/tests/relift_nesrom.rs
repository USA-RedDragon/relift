//! `relift-nesrom` as a subprocess over synthetic images.

use std::path::{Path, PathBuf};
use std::process::{Output, Stdio};

use relift_nes_formats::synth::{DiskFile, fds_headerless, ines, side};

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
    relift_proc::command(env!("CARGO_BIN_EXE_relift-nesrom"))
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

fn disk() -> Vec<u8> {
    let files = [DiskFile {
        id: 0,
        name: "BOOT",
        addr: 0x6000,
        kind: 0,
        data: vec![1, 2, 3, 4],
    }];
    fds_headerless(&[side(b"SYN", 0, 0, &files, 1, false)])
}

fn ok_json(d: &Path, args: &[&str]) -> serde_json::Value {
    let out = tool(d, args);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    serde_json::from_slice(&out.stdout).expect("JSON output")
}

#[test]
fn json_reports_ines() {
    let d = dir("nes-json");
    let f = put(&d, "g.nes", &ines(2, 1, 4, 0x01, false));
    let v = ok_json(&d, &["info", path(&f), "--json"]);
    assert_eq!(v["format"], "ines");
    assert_eq!(v["image"]["mapper"], 4);
    assert_eq!(v["image"]["mapper_name"], "MMC3");
    assert_eq!(v["image"]["prg_rom"], 32768);
    assert_eq!(v["image"]["mirroring"], "vertical");
}

#[test]
fn json_reports_a_disk_by_content() {
    let d = dir("nes-disk");
    let f = put(&d, "g.bin", &disk());
    let v = ok_json(&d, &["info", path(&f), "--json"]);
    assert_eq!(v["format"], "fds");
    assert_eq!(v["image"]["sides"][0]["files"][0]["name"], "BOOT");
    assert_eq!(v["image"]["sides"][0]["files"][0]["load_addr"], 0x6000);
    let t = String::from_utf8_lossy(&tool(&d, &["info", path(&f)]).stdout).into_owned();
    assert!(t.contains("\"BOOT\" prg load $6000"), "{t}");
}

#[test]
fn mappers_lists_the_table() {
    let d = dir("nes-mappers");
    let t = String::from_utf8_lossy(&tool(&d, &["mappers"]).stdout).into_owned();
    assert!(t.contains("MMC3"), "{t}");
    assert!(t.contains("[planned]"), "{t}");
    let v = ok_json(&d, &["mappers", "--json"]);
    assert_eq!(v[0]["number"], 0);
    assert_eq!(v[0]["support"], "planned");
}

#[test]
fn bad_input_is_one_line_on_stderr() {
    let d = dir("nes-bad");
    let f = put(&d, "e.bin", &[]);
    let out = tool(&d, &["info", path(&f)]);
    assert_eq!(out.status.code(), Some(1));
    assert!(String::from_utf8_lossy(&out.stderr).contains("malformed"));
    let f = put(&d, "g.bin", &[1, 2, 3]);
    let out = tool(&d, &["info", path(&f)]);
    assert_eq!(out.status.code(), Some(1));
    assert!(String::from_utf8_lossy(&out.stderr).contains("unsupported"));
    let mut short = ines(2, 1, 0, 0, false);
    short.truncate(100);
    let f = put(&d, "t.nes", &short);
    let out = tool(&d, &["info", path(&f)]);
    assert_eq!(out.status.code(), Some(1));
    assert!(String::from_utf8_lossy(&out.stderr).contains("declares"));
}
