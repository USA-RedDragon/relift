//! `relift-a5200rom` as a subprocess over synthetic images.

use std::path::{Path, PathBuf};
use std::process::{Output, Stdio};

use relift_a5200_formats::synth::blank;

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
    relift_proc::command(env!("CARGO_BIN_EXE_relift-a5200rom"))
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
fn json_and_text_report_the_layout() {
    let d = dir("a5200-info");
    let f = put(&d, "g.bin", &blank(40960, &[]));
    let out = tool(&d, &["info", path(&f), "--json"]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let v: serde_json::Value = serde_json::from_slice(&out.stdout).expect("JSON output");
    assert_eq!(v["kind"], "Bank40k");
    assert_eq!(v["banks"], 4);
    let f = put(&d, "h.bin", &blank(16384, &[]));
    let t = String::from_utf8_lossy(&tool(&d, &["info", path(&f)]).stdout).into_owned();
    assert!(t.contains("ambiguous: yes"), "{t}");
    let t = String::from_utf8_lossy(&tool(&d, &["info", path(&f), "--layout", "two-chip"]).stdout)
        .into_owned();
    assert!(t.contains("ambiguous: no") && t.contains("override"), "{t}");
}

#[test]
fn bios_size_check_and_bad_input() {
    let d = dir("a5200-bios");
    let f = put(&d, "b.bin", &blank(2048, &[]));
    let out = tool(&d, &["bios", path(&f)]);
    assert!(out.status.success());
    let f = put(&d, "c.bin", &blank(100, &[]));
    let out = tool(&d, &["bios", path(&f)]);
    assert_eq!(out.status.code(), Some(1));
    assert!(String::from_utf8_lossy(&out.stderr).contains("2048"));
    let out = tool(&d, &["info", path(&f)]);
    assert_eq!(out.status.code(), Some(1));
}
