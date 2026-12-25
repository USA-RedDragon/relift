//! `relift-snesrom` as a subprocess over synthetic images.

use std::path::{Path, PathBuf};
use std::process::{Output, Stdio};

use relift_snes_formats::Layout;
use relift_snes_formats::synth::{Spec, cart, with_copier};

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
    relift_proc::command(env!("CARGO_BIN_EXE_relift-snesrom"))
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
fn json_reports_a_hirom_copier_cart() {
    let d = dir("snesrom-json");
    let mut s = Spec::new(Layout::HiRom, 0x10_0000);
    s.chipset = 0x02;
    s.ram_size = 3;
    let f = put(&d, "g.sfc", &with_copier(&cart(s)));
    let out = tool(&d, &["info", path(&f), "--json"]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let v: serde_json::Value = serde_json::from_slice(&out.stdout).expect("JSON output");
    assert_eq!(v["layout"], "hirom");
    assert_eq!(v["copier_header"], true);
    assert_eq!(v["sram_len"], 8192);
    assert_eq!(v["battery"], true);
    assert_eq!(v["reset"], 0x8000);
    assert_eq!(v["checksum"], v["computed_checksum"]);
}

#[test]
fn text_and_layout_override() {
    let d = dir("snesrom-text");
    let f = put(&d, "g.sfc", &cart(Spec::new(Layout::LoRom, 0x8_0000)));
    let out = tool(&d, &["info", path(&f)]);
    assert!(out.status.success());
    let text = String::from_utf8_lossy(&out.stdout);
    assert!(text.contains("layout: lorom, map: lorom"), "{text}");
    let out = tool(&d, &["info", path(&f), "--layout", "hirom", "--json"]);
    assert!(out.status.success());
    let v: serde_json::Value = serde_json::from_slice(&out.stdout).expect("JSON output");
    assert_eq!(v["layout"], "hirom");
}

#[test]
fn a_short_file_fails_with_one_line() {
    let d = dir("snesrom-bad");
    let f = put(&d, "g.sfc", &[0u8; 100]);
    let out = tool(&d, &["info", path(&f)]);
    assert!(!out.status.success());
    let err = String::from_utf8_lossy(&out.stderr);
    assert_eq!(err.lines().count(), 1, "{err}");
    assert!(err.starts_with("relift-snesrom: "), "{err}");
}
