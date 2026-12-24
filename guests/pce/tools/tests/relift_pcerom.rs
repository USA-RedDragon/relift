//! `relift-pcerom` as a subprocess over synthetic images.

use std::path::{Path, PathBuf};
use std::process::{Output, Stdio};

use relift_pce_formats::synth;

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
    relift_proc::command(env!("CARGO_BIN_EXE_relift-pcerom"))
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
fn json_reports_a_reversed_copier_card() {
    let d = dir("pcerom-json");
    let img = synth::with_copier(&synth::reversed(&synth::card(32)));
    let f = put(&d, "g.pce", &img);
    let out = tool(&d, &["info", path(&f), "--json"]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let v: serde_json::Value = serde_json::from_slice(&out.stdout).expect("JSON output");
    assert_eq!(v["reversed"], true);
    assert_eq!(v["copier_header"], true);
    assert_eq!(v["banks"], 32);
    assert_eq!(v["mapper"], "plain");
}

#[test]
fn text_reports_sgx_and_sf2() {
    let d = dir("pcerom-text");
    let f = put(&d, "g.sgx", &synth::card(16));
    let t = String::from_utf8_lossy(&tool(&d, &["info", path(&f)]).stdout).into_owned();
    assert!(t.contains("system: supergrafx"), "{t}");
    let f = put(&d, "s.pce", &synth::card(320));
    let t = String::from_utf8_lossy(&tool(&d, &["info", path(&f)]).stdout).into_owned();
    assert!(t.contains("mapper: sf2"), "{t}");
}

#[test]
fn syscard_check_and_bad_input() {
    let d = dir("pcerom-bad");
    let f = put(&d, "s.bin", &vec![0u8; 262_144]);
    assert!(tool(&d, &["syscard", path(&f)]).status.success());
    let f = put(&d, "e.bin", &[]);
    let out = tool(&d, &["info", path(&f)]);
    assert_eq!(out.status.code(), Some(1));
    assert!(String::from_utf8_lossy(&out.stderr).contains("malformed"));
    let out = tool(&d, &["syscard", path(&f)]);
    assert_eq!(out.status.code(), Some(1));
}
