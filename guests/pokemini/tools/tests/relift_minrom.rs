//! `relift-minrom` as a subprocess over synthetic ROMs.

use std::path::{Path, PathBuf};
use std::process::{Output, Stdio};

use relift_pokemini_formats::synth::{self, Spec};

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
    relift_proc::command(env!("CARGO_BIN_EXE_relift-minrom"))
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
fn json_reports_the_header() {
    let d = dir("minrom-json");
    let rom = synth::rom(&Spec {
        len: 512 * 1024,
        ..Spec::default()
    });
    let f = put(&d, "game.min", &rom);
    let out = tool(&d, &["info", path(&f), "--json"]);
    assert!(out.status.success());
    let v: serde_json::Value = serde_json::from_slice(&out.stdout).expect("JSON output");
    assert_eq!(v["marker"], "MN");
    assert_eq!(v["title"], "SYNTH TEST");
    assert_eq!(v["bytes"], 512 * 1024);
    assert_eq!(v["vectors"][0]["key"], "reset");
    assert_eq!(v["vectors"][0]["addr"], 0x2102);
    assert_eq!(v["vectors"].as_array().map(Vec::len), Some(27));
}

#[test]
fn text_and_errors() {
    let d = dir("minrom-text");
    let f = put(&d, "a.min", &synth::rom(&Spec::default()));
    let out = tool(&d, &["info", path(&f)]);
    assert!(out.status.success());
    let t = String::from_utf8_lossy(&out.stdout);
    assert!(t.contains("vectors: 27 of 27 set"), "{t}");
    let bad = put(&d, "bad.min", &[0u8; 0x3000]);
    let out = tool(&d, &["info", path(&bad)]);
    assert!(!out.status.success());
    assert!(String::from_utf8_lossy(&out.stderr).contains("relift-minrom:"));
}
