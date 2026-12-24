//! `relift-lynxrom` as a subprocess over synthetic images.

use std::path::{Path, PathBuf};
use std::process::{Output, Stdio};

use relift_lynx_formats::synth;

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
    relift_proc::command(env!("CARGO_BIN_EXE_relift-lynxrom"))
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
fn json_reports_a_lnx() {
    let d = dir("lynxrom-json");
    let f = put(&d, "g.lnx", &synth::lnx(0x20000, 0, "Demo", 2, 1));
    let out = tool(&d, &["info", path(&f), "--json"]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let v: serde_json::Value = serde_json::from_slice(&out.stdout).expect("json");
    assert_eq!(v["kind"], "lnx");
    assert_eq!(v["header"]["name"], "Demo");
    assert_eq!(v["header"]["rotation"], "right");
    assert_eq!(v["header"]["eeprom"], "93C46");
    assert_eq!(v["banks"][0]["len"], 0x20000);
    assert_eq!(v["encrypted_loader"]["len"], 256);
}

#[test]
fn text_reports_a_bll() {
    let d = dir("lynxrom-bll");
    let f = put(&d, "p.o", &synth::bll(0x0200, 32, false));
    let out = tool(&d, &["info", path(&f)]);
    assert!(out.status.success());
    let t = String::from_utf8_lossy(&out.stdout);
    assert!(t.contains("kind: bll"), "{t}");
    assert!(t.contains("load $0200"), "{t}");
}

#[test]
fn text_says_the_loader_is_never_decrypted() {
    let d = dir("lynxrom-text");
    let f = put(&d, "g.lyx", &synth::headerless(0x20000));
    let out = tool(&d, &["info", path(&f)]);
    let t = String::from_utf8_lossy(&out.stdout);
    assert!(t.contains("never decrypted"), "{t}");
}

#[test]
fn a_bad_image_fails_with_one_line() {
    let d = dir("lynxrom-bad");
    let f = put(&d, "x.lnx", &[1, 2, 3]);
    let out = tool(&d, &["info", path(&f)]);
    assert!(!out.status.success());
    assert!(String::from_utf8_lossy(&out.stderr).contains("unsupported"));
}
