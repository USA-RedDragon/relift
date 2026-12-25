//! `relift-channelfrom` as a subprocess over synthetic images.

use std::path::{Path, PathBuf};
use std::process::{Output, Stdio};

use relift_channelf_formats::synth::image;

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
    relift_proc::command(env!("CARGO_BIN_EXE_relift-channelfrom"))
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
fn json_reports_the_decision() {
    let d = dir("channelf-json");
    let f = put(&d, "g.bin", &image(0x800));
    let out = tool(&d, &["info", path(&f), "--json"]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let v: serde_json::Value = serde_json::from_slice(&out.stdout).expect("json");
    assert_eq!(v["len"], 0x800);
    assert_eq!(v["source"], "detected");
}

#[test]
fn text_and_override() {
    let d = dir("channelf-text");
    let f = put(&d, "g.bin", &image(0x800));
    let name = relift_channelf_formats::Board::ALL[0].name();
    let out = tool(&d, &["info", path(&f), "--board", name]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let s = String::from_utf8_lossy(&out.stdout);
    assert!(s.contains(&format!("board: {name} (override)")), "{s}");
}

#[test]
fn errors_are_one_line() {
    let d = dir("channelf-err");
    let f = put(&d, "g.bin", &[]);
    let out = tool(&d, &["info", path(&f)]);
    assert!(!out.status.success());
    let e = String::from_utf8_lossy(&out.stderr);
    assert_eq!(e.lines().count(), 1, "{e}");
    assert!(e.starts_with("relift-channelfrom: "), "{e}");
}

#[test]
fn bios_size_check() {
    let d = dir("channelf-bios");
    let ok = put(&d, "ok.bin", &image(0x400));
    let bad = put(&d, "bad.bin", &image(0x401));
    assert!(tool(&d, &["bios", path(&ok)]).status.success());
    assert!(!tool(&d, &["bios", path(&bad)]).status.success());
}

#[test]
fn boards_lists_every_name() {
    let d = dir("channelf-boards");
    let out = tool(&d, &["boards"]);
    let s = String::from_utf8_lossy(&out.stdout);
    assert_eq!(s.lines().count(), relift_channelf_formats::Board::ALL.len());
}
