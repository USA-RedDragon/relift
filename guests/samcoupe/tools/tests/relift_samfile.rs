//! `relift-samfile` as a subprocess over synthetic images.

use std::path::{Path, PathBuf};
use std::process::{Output, Stdio};

use relift_samcoupe_formats::image::Layout;
use relift_samcoupe_formats::synth::{self, File};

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
    relift_proc::command(env!("CARGO_BIN_EXE_relift-samfile"))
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
    let body = vec![7u8; 1200];
    synth::disk(
        Layout::Mgt,
        &[File {
            type_byte: 19,
            name: "autoDemo",
            body: &body,
            start: 0x8000,
            execute: Some(0x8000),
        }],
        true,
    )
}

#[test]
fn json_reports_a_disk() {
    let d = dir("samfile-json");
    let f = put(&d, "d.mgt", &disk());
    let out = tool(&d, &["info", path(&f), "--json"]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let v: serde_json::Value = serde_json::from_slice(&out.stdout).expect("json");
    assert_eq!(v["kind"], "mgt");
    assert_eq!(v["dos"], "SAMDOS");
    assert_eq!(v["bootable"], true);
    assert_eq!(v["files"][0]["name"], "autoDemo");
    assert_eq!(v["files"][0]["type"], "code");
    assert_eq!(v["files"][0]["length"], 1200);
    assert_eq!(v["files"][0]["execute"], 0x8000);
}

#[test]
fn text_lists_files() {
    let d = dir("samfile-text");
    let f = put(&d, "d.mgt", &disk());
    let out = tool(&d, &["info", path(&f)]);
    let s = String::from_utf8(out.stdout).expect("utf-8");
    assert!(s.contains("kind: mgt"), "{s}");
    assert!(s.contains("autoDemo"), "{s}");
    assert!(s.contains("bootable: yes"), "{s}");
}

#[test]
fn sbt_is_reported() {
    let d = dir("samfile-sbt");
    let f = put(&d, "g.sbt", &synth::sbt(1000, true));
    let out = tool(&d, &["info", path(&f), "--json"]);
    assert!(out.status.success());
    let v: serde_json::Value = serde_json::from_slice(&out.stdout).expect("json");
    assert_eq!(v["kind"], "sbt");
    assert_eq!(v["boot_signature"], true);
}

#[test]
fn a_bad_image_fails_with_one_line() {
    let d = dir("samfile-bad");
    let f = put(&d, "x.mgt", &[1, 2, 3]);
    let out = tool(&d, &["info", path(&f)]);
    assert!(!out.status.success());
    let e = String::from_utf8(out.stderr).expect("utf-8");
    assert!(e.starts_with("relift-samfile: "), "{e}");
    assert_eq!(e.lines().count(), 1);
}
