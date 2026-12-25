//! `relift-atarist` as a subprocess over synthetic inputs.

use std::path::{Path, PathBuf};
use std::process::{Output, Stdio};

use relift_atarist_formats::Geometry;
use relift_atarist_formats::synth::{floppy, make_bootable, program};

const DSDD: Geometry = Geometry {
    tracks: 80,
    sides: 2,
    sectors: 9,
};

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
    relift_proc::command(env!("CARGO_BIN_EXE_relift-atarist"))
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

fn ok(out: &Output) -> &Output {
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    out
}

fn disk() -> Vec<u8> {
    let prg = program(&[0x4E, 0x75], &[], 0, &[]);
    let mut raw = floppy(DSDD, &[("NOTE.TXT", b"hi"), ("AUTO/START.PRG", &prg)]);
    make_bootable(&mut raw, &[0x4E, 0x75]);
    raw
}

#[test]
fn info_json_for_a_floppy_and_a_program() {
    let d = dir("atarist-info");
    let f = put(&d, "d.st", &disk());
    let v: serde_json::Value =
        serde_json::from_slice(&ok(&tool(&d, &["info", path(&f), "--json"])).stdout)
            .expect("JSON output");
    assert_eq!(v["kind"], "volume");
    assert_eq!(v["tracks"], 80);
    assert_eq!(v["sides"], 2);
    assert_eq!(v["boot_executable"], true);
    assert_eq!(v["files"], 3);
    let p = put(&d, "p.prg", &program(&[0; 8], &[1, 2], 16, &[2, 4]));
    let v: serde_json::Value =
        serde_json::from_slice(&ok(&tool(&d, &["info", path(&p), "--json"])).stdout)
            .expect("JSON output");
    assert_eq!(v["kind"], "prg");
    assert_eq!(v["relocations"], 2);
    assert_eq!(v["bss"], 16);
}

#[test]
fn files_and_extract() {
    let d = dir("atarist-files");
    let f = put(&d, "d.st", &disk());
    let t = String::from_utf8_lossy(&ok(&tool(&d, &["files", path(&f)])).stdout).into_owned();
    assert!(t.contains("AUTO/START.PRG"), "{t}");
    assert!(t.contains("AUTO/"), "{t}");
    let out = ok(&tool(&d, &["extract", path(&f), "note.txt"]))
        .stdout
        .clone();
    assert_eq!(out, b"hi");
}

#[test]
fn bad_input_is_one_line_on_stderr() {
    let d = dir("atarist-bad");
    let f = put(&d, "e.st", &[]);
    let out = tool(&d, &["info", path(&f)]);
    assert_eq!(out.status.code(), Some(1));
    assert!(String::from_utf8_lossy(&out.stderr).contains("malformed"));
    let f = put(&d, "d.st", &disk());
    let out = tool(&d, &["extract", path(&f), "MISSING.TXT"]);
    assert_eq!(out.status.code(), Some(1));
    assert!(String::from_utf8_lossy(&out.stderr).contains("missing"));
    let out = tool(&d, &["info", path(&f), "--kind", "prg"]);
    assert_eq!(out.status.code(), Some(1));
}

#[test]
fn functions_reports_a_program_and_a_volume() {
    let d = dir("atarist-functions");
    let text: Vec<u8> = [0x7001u16, 0x6104, 0x6004, 0x4E71, 0x4E75, 0x4E75]
        .iter()
        .flat_map(|w| w.to_be_bytes())
        .collect();
    let p = put(&d, "p.prg", &program(&text, &[], 0, &[]));
    let v: serde_json::Value =
        serde_json::from_slice(&ok(&tool(&d, &["functions", path(&p), "--json"])).stdout)
            .expect("JSON output");
    let u = &v["units"][0];
    assert_eq!(u["functions"].as_array().map(Vec::len), Some(2));
    assert_eq!(u["covered_bytes"], 10);
    assert_eq!(u["text_bytes"], 12);
    let t = String::from_utf8_lossy(&ok(&tool(&d, &["functions", path(&p)])).stdout).into_owned();
    assert!(t.contains("2 functions"), "{t}");
    let f = put(&d, "d.st", &disk());
    let v: serde_json::Value =
        serde_json::from_slice(&ok(&tool(&d, &["functions", path(&f), "--json"])).stdout)
            .expect("JSON output");
    assert_eq!(v["units"].as_array().map(Vec::len), Some(2));
    assert_eq!(v["units"][0]["kind"], "boot sector");
    let out = tool(&d, &["functions", path(&put(&d, "e.st", &[]))]);
    assert_eq!(out.status.code(), Some(1));
}
