//! `relift-epfile` as a subprocess over synthetic images.

use std::path::{Path, PathBuf};
use std::process::{Output, Stdio};

use relift_enterprise_formats::synth;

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
    relift_proc::command(env!("CARGO_BIN_EXE_relift-epfile"))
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
fn json_reports_an_application() {
    let d = dir("epfile-app");
    let f = put(&d, "g.com", &synth::app(64));
    let out = tool(&d, &["info", path(&f), "--json"]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let v: serde_json::Value = serde_json::from_slice(&out.stdout).expect("json");
    assert_eq!(v["kind"], "exos");
    assert_eq!(v["modules"][0]["type"], "app");
    assert_eq!(v["modules"][0]["load"], 0x100);
    assert_eq!(v["modules"][0]["body_len"], 64);
}

#[test]
fn disk_lists_files_and_their_modules() {
    let d = dir("epfile-disk");
    let app = synth::app(1500);
    let f = put(
        &d,
        "d.img",
        &synth::fat_720k(true, Some("DISK"), &[("GAME.COM", &app)]),
    );
    let out = tool(&d, &["info", path(&f), "--json"]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let v: serde_json::Value = serde_json::from_slice(&out.stdout).expect("json");
    assert_eq!(v["kind"], "fat12");
    assert_eq!(v["label"], "DISK");
    assert_eq!(v["files"][0]["name"], "GAME.COM");
    assert_eq!(v["files"][0]["modules"][0]["type"], "app");
    let out = tool(&d, &["info", path(&f)]);
    let s = String::from_utf8(out.stdout).expect("utf-8");
    assert!(s.contains("GAME.COM"), "{s}");
    assert!(s.contains("load and start 0x0100"), "{s}");
}

#[test]
fn a_bad_file_fails_with_one_line() {
    let d = dir("epfile-bad");
    let f = put(&d, "x.bin", b"not a disk");
    let out = tool(&d, &["info", path(&f)]);
    assert!(!out.status.success());
    let e = String::from_utf8(out.stderr).expect("utf-8");
    assert!(e.starts_with("relift-epfile: "), "{e}");
    assert_eq!(e.lines().count(), 1);
}
