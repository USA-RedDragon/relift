//! `relift-trsfile` as a subprocess over synthetic files.

use std::path::{Path, PathBuf};
use std::process::{Output, Stdio};

use relift_trs80_formats::synth::{self, DmkShape};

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
    relift_proc::command(env!("CARGO_BIN_EXE_relift-trsfile"))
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

fn json(out: &Output) -> serde_json::Value {
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    serde_json::from_slice(&out.stdout).expect("json")
}

#[test]
fn json_reports_a_cmd() {
    let d = dir("trsfile-cmd");
    let f = put(
        &d,
        "p.cmd",
        &synth::cmd(Some("DEMO"), &[(0x5200, vec![1; 16])], Some(0x5200)),
    );
    let v = json(&tool(&d, &["info", path(&f), "--json"]));
    assert_eq!(v["kind"], "cmd");
    assert_eq!(v["cmd"]["name"], "DEMO");
    assert_eq!(v["cmd"]["transfer"], 0x5200);
    assert_eq!(v["cmd"]["blocks"][0]["len"], 16);
}

#[test]
fn json_reports_a_cas() {
    let d = dir("trsfile-cas");
    let body = synth::system_body("TAPE", &[(0x7000, vec![2; 8])], 0x7000, None);
    let f = put(&d, "t.cas", &synth::tape(true, &body, 0));
    let v = json(&tool(&d, &["info", path(&f), "--json"]));
    assert_eq!(v["kind"], "cas");
    assert_eq!(v["machine"], "model3");
    assert_eq!(v["cas"]["speed"], "1500 baud");
    assert_eq!(v["cas"]["entry"], 0x7000);
    assert_eq!(v["cas"]["checksums_ok"], true);
}

#[test]
fn json_reports_a_dmk() {
    let d = dir("trsfile-dmk");
    let shape = DmkShape {
        tracks: 2,
        sides: 1,
        sectors: 18,
        first_sector: 1,
        size_code: 1,
        double_density: true,
        single_bytes: false,
        bad_crc: true,
    };
    let f = put(&d, "d.dsk", &synth::dmk(&shape));
    let v = json(&tool(&d, &["info", path(&f), "--json"]));
    assert_eq!(v["kind"], "dmk");
    assert_eq!(v["dmk"]["sector_count"], 36);
    assert_eq!(v["dmk"]["crc_errors"], 1);
    assert_eq!(v["dmk"]["double_density"], 36);
}

#[test]
fn text_reports_a_jv1() {
    let d = dir("trsfile-jv1");
    let f = put(&d, "d.jv1", &synth::jv1(35));
    let out = tool(&d, &["info", path(&f)]);
    assert!(out.status.success());
    let t = String::from_utf8_lossy(&out.stdout);
    assert!(t.contains("kind: jv1"), "{t}");
    assert!(t.contains("35 tracks"), "{t}");
    assert!(t.contains("machine: model1"), "{t}");
}

#[test]
fn a_bad_file_fails_with_one_line() {
    let d = dir("trsfile-bad");
    let f = put(&d, "x.bin", &[0x99; 10]);
    let out = tool(&d, &["info", path(&f)]);
    assert!(!out.status.success());
    let e = String::from_utf8_lossy(&out.stderr);
    assert!(e.contains("unsupported"), "{e}");
    assert_eq!(e.lines().count(), 1);
}
