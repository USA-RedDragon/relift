//! `relift-3dodisc` as a subprocess over synthetic images.

use std::path::{Path, PathBuf};
use std::process::{Output, Stdio};

use relift_3do_formats::synth::{self, Node, Spec};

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
    relift_proc::command(env!("CARGO_BIN_EXE_relift-3dodisc"))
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

fn spec(raw: bool) -> Spec {
    Spec {
        root: vec![
            Node::File("top".to_owned(), b"abc".to_vec()),
            Node::Dir(
                "d".to_owned(),
                vec![Node::File("inner".to_owned(), vec![9u8; 3000])],
            ),
        ],
        raw,
        ..Spec::default()
    }
}

fn json(out: &Output) -> serde_json::Value {
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    serde_json::from_slice(&out.stdout).expect("JSON output")
}

#[test]
fn text_lists_label_and_tree() {
    let d = dir("3dodisc-text");
    let img = put(&d, "a.iso", &synth::image(&spec(false)));
    let out = tool(&d, &[path(&img)]);
    assert!(out.status.success());
    let text = String::from_utf8_lossy(&out.stdout);
    assert!(text.contains("label: VOL"), "{text}");
    assert!(text.contains("sectors: 2048"), "{text}");
    assert!(text.contains("/top  3 bytes  data"), "{text}");
    assert!(text.contains("/d/\n"), "{text}");
    assert!(text.contains("/d/inner  3000 bytes"), "{text}");
}

#[test]
fn json_reports_entries_for_raw_images() {
    let d = dir("3dodisc-json");
    let img = put(&d, "a.bin", &synth::image(&spec(true)));
    let v = json(&tool(&d, &["--json", path(&img)]));
    assert_eq!(v["sectors"], "2352");
    assert_eq!(v["name"], "VOL");
    let entries = v["entries"].as_array().expect("entries");
    assert_eq!(entries.len(), 3);
    assert_eq!(entries[2]["path"], "/d/inner");
    assert_eq!(entries[2]["bytes"], 3000);
    assert_eq!(entries[1]["dir"], true);
}

#[test]
fn extract_writes_the_file() {
    let d = dir("3dodisc-extract");
    let img = put(&d, "a.iso", &synth::image(&spec(false)));
    let out_path = d.join("out.bin");
    let out = tool(&d, &["extract", path(&img), "d/inner", path(&out_path)]);
    assert!(out.status.success());
    assert_eq!(std::fs::read(&out_path).expect("written"), vec![9u8; 3000]);
}

#[test]
fn extract_missing_path_fails() {
    let d = dir("3dodisc-missing");
    let img = put(&d, "a.iso", &synth::image(&spec(false)));
    let out_path = d.join("out.bin");
    let out = tool(&d, &["extract", path(&img), "nope", path(&out_path)]);
    assert_eq!(out.status.code(), Some(1));
    assert!(String::from_utf8_lossy(&out.stderr).contains("not found"));
    assert!(!out_path.exists());
}

#[test]
fn bad_image_fails_with_one_line() {
    let d = dir("3dodisc-bad");
    let img = put(&d, "bad.iso", &[0u8; 2048]);
    let out = tool(&d, &[path(&img)]);
    assert_eq!(out.status.code(), Some(1));
    let err = String::from_utf8_lossy(&out.stderr);
    assert!(
        err.starts_with("relift-3dodisc: not an Opera volume"),
        "{err}"
    );
    assert_eq!(err.lines().count(), 1);
}

#[test]
fn aif_prints_text_and_json() {
    let d = dir("3dodisc-aif");
    let f = put(&d, "prog", &synth::aif(0x8000, 5, &[0; 8], true));
    let out = tool(&d, &["aif", path(&f)]);
    assert!(out.status.success());
    let text = String::from_utf8_lossy(&out.stdout);
    assert!(text.contains("entry: 0x00008028"), "{text}");
    assert!(text.contains("image base: 0x00008000"), "{text}");
    let v = json(&tool(&d, &["aif", "--json", path(&f)]));
    assert_eq!(v["entry_address"], 0x8028);
    assert_eq!(v["compressed"], false);
    assert_eq!(v["address_bits"], 32);
}

#[test]
fn aif_error_exits_one() {
    let d = dir("3dodisc-aif-bad");
    let f = put(&d, "short", &[0u8; 20]);
    let out = tool(&d, &["aif", path(&f)]);
    assert_eq!(out.status.code(), Some(1));
    assert!(String::from_utf8_lossy(&out.stderr).contains("shorter than an AIF header"));
}
