//! `relift-jagrom` as a subprocess over synthetic images.

use std::path::{Path, PathBuf};
use std::process::{Output, Stdio};

use relift_jaguar_formats::synth;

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
    relift_proc::command(env!("CARGO_BIN_EXE_relift-jagrom"))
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
fn json_reports_a_rom() {
    let d = dir("jagrom-rom");
    let f = put(&d, "g.j64", &synth::rom(0x10_0000, true));
    let out = tool(&d, &["info", path(&f), "--json"]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let v: serde_json::Value = serde_json::from_slice(&out.stdout).expect("JSON output");
    assert_eq!(v["kind"], "rom");
    assert_eq!(v["entry"], 0x80_2000);
    assert_eq!(v["rom"]["header_marker"], true);
}

#[test]
fn text_reports_abs_coff_and_raw() {
    let d = dir("jagrom-exe");
    let f = put(&d, "a.abs", &synth::abs(true, 64, 16, 0x4000));
    let t = String::from_utf8_lossy(&tool(&d, &["info", path(&f)]).stdout).into_owned();
    assert!(
        t.contains("kind: abs") && t.contains("entry: $004000"),
        "{t}"
    );
    let f = put(&d, "c.cof", &synth::coff(0x5000, 32, 0x5000));
    let t = String::from_utf8_lossy(&tool(&d, &["info", path(&f)]).stdout).into_owned();
    assert!(
        t.contains("kind: coff") && t.contains("section .text"),
        "{t}"
    );
    let f = put(&d, "r.bin", &[1, 2, 3, 4]);
    let t = String::from_utf8_lossy(&tool(&d, &["info", path(&f), "--load", "0x4000"]).stdout)
        .into_owned();
    assert!(t.contains("raw: load $004000"), "{t}");
}

#[test]
fn bad_input_is_one_line_on_stderr() {
    let d = dir("jagrom-bad");
    let f = put(&d, "e.bin", &[]);
    let out = tool(&d, &["info", path(&f)]);
    assert_eq!(out.status.code(), Some(1));
    assert!(String::from_utf8_lossy(&out.stderr).contains("malformed"));
    let f = put(&d, "r.bin", &[1, 2, 3]);
    let out = tool(&d, &["info", path(&f)]);
    assert_eq!(out.status.code(), Some(1));
    assert!(String::from_utf8_lossy(&out.stderr).contains("load address"));
}
