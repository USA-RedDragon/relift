//! `relift-svrom` as a subprocess over synthetic images.

use std::path::{Path, PathBuf};
use std::process::{Output, Stdio};

use relift_supervision_formats::BANK;
use relift_supervision_formats::synth::image;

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
    relift_proc::command(env!("CARGO_BIN_EXE_relift-svrom"))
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
fn json_reports_banks_and_vectors() {
    let d = dir("sv-json");
    let f = put(&d, "g.bin", &image(4 * BANK, 0xC010, 0xC000, 0xC020));
    let out = tool(&d, &["info", path(&f), "--json"]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let v: serde_json::Value = serde_json::from_slice(&out.stdout).expect("json");
    assert_eq!(v["banks"], 4);
    assert_eq!(v["fixed_bank"], 3);
    assert_eq!(v["reset"], 0xC000);
}

#[test]
fn text_output() {
    let d = dir("sv-text");
    let f = put(&d, "g.bin", &image(2 * BANK, 0, 0xC000, 0));
    let out = tool(&d, &["info", path(&f)]);
    let s = String::from_utf8_lossy(&out.stdout);
    assert!(s.contains("reset 0xc000"), "{s}");
}

#[test]
fn errors_are_one_line() {
    let d = dir("sv-err");
    let f = put(&d, "g.bin", &[0; 0x5000]);
    let out = tool(&d, &["info", path(&f)]);
    assert!(!out.status.success());
    let e = String::from_utf8_lossy(&out.stderr);
    assert_eq!(e.lines().count(), 1, "{e}");
}
