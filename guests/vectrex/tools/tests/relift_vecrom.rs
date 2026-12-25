//! `relift-vecrom` as a subprocess over synthetic images.

use std::path::{Path, PathBuf};
use std::process::{Output, Stdio};

use relift_vectrex_formats::synth;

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
    relift_proc::command(env!("CARGO_BIN_EXE_relift-vecrom"))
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
fn json_reports_a_cart() {
    let d = dir("vecrom-json");
    let f = put(&d, "g.vec", &synth::cart(0x1000, "DEMO"));
    let out = tool(&d, &["info", path(&f), "--json"]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let v: serde_json::Value = serde_json::from_slice(&out.stdout).expect("json");
    assert_eq!(v["image_bytes"], 0x1000);
    assert_eq!(v["banking"], "plain");
    assert_eq!(v["banks"][0]["copyright"], "g GCE 2026");
    assert_eq!(v["banks"][0]["year"], 2026);
    assert_eq!(v["banks"][0]["music"], 0xFD0D);
    assert_eq!(v["banks"][0]["lines"][0]["text"], "DEMO");
}

#[test]
fn text_reports_both_banks() {
    let d = dir("vecrom-text");
    let f = put(&d, "b.bin", &synth::banked("ONE", "TWO"));
    let out = tool(&d, &["info", path(&f)]);
    assert!(out.status.success());
    let t = String::from_utf8_lossy(&out.stdout);
    assert!(t.contains("banking pb6"), "{t}");
    assert!(t.contains("title: \"ONE\""), "{t}");
    assert!(t.contains("title: \"TWO\""), "{t}");
}

#[test]
fn rom_reports_vectors() {
    let d = dir("vecrom-rom");
    let f = put(&d, "sys.bin", &synth::system_rom(0xF000));
    let out = tool(&d, &["rom", path(&f), "--json"]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let v: serde_json::Value = serde_json::from_slice(&out.stdout).expect("json");
    assert_eq!(v["vectors"]["reset"], 0xF000);
}

#[test]
fn a_bad_image_fails_with_one_line() {
    let d = dir("vecrom-bad");
    let f = put(&d, "x.vec", &[1, 2, 3]);
    let out = tool(&d, &["info", path(&f)]);
    assert!(!out.status.success());
    let e = String::from_utf8_lossy(&out.stderr);
    assert!(e.contains("unsupported"), "{e}");
    assert_eq!(e.lines().count(), 1, "{e}");
}
