//! `relift-palmdb` as a subprocess over synthetic databases.

use std::path::{Path, PathBuf};
use std::process::{Output, Stdio};

use relift_palm_formats::PqaHeader;
use relift_palm_formats::synth;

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
    relift_proc::command(env!("CARGO_BIN_EXE_relift-palmdb"))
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
    serde_json::from_slice(&out.stdout).expect("JSON output")
}

fn text(out: &Output) -> String {
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    String::from_utf8_lossy(&out.stdout).into_owned()
}

#[test]
fn info_of_an_app() {
    let d = dir("palmdb-info");
    let f = put(
        &d,
        "app.prc",
        &synth::database(&synth::app("Synth App", b"SyAp")),
    );
    let v = json(&tool(&d, &["info", path(&f), "--json"]));
    assert_eq!(v["name"], "Synth App");
    assert_eq!(v["kind"], "application");
    assert_eq!(v["type"], "appl");
    assert_eq!(v["creator"], "SyAp");
    assert_eq!(v["flags"], serde_json::json!(["resource", "backup"]));
    assert_eq!(v["entries"], 11);
    assert_eq!(v["gap"], 2);
    assert_eq!(v["created"]["epoch"], "1904");
    assert_eq!(v["created"]["utc"], "2002-04-15 03:56:48");
    let t = text(&tool(&d, &["info", path(&f)]));
    assert!(
        t.contains("kind: application (type 'appl', creator 'SyAp')"),
        "{t}"
    );
    assert!(t.contains("attributes: 0x0009 resource,backup"), "{t}");
}

#[test]
fn records_and_pqa() {
    let d = dir("palmdb-records");
    let db = synth::with_categories(
        synth::records("Synth", b"DATA", b"SyNt", &[(b"one", 2), (b"three", 0)]),
        &["Unfiled", "Two"],
        &[],
    );
    let f = put(&d, "data.pdb", &synth::database(&db));
    let v = json(&tool(&d, &["records", path(&f), "--json"]));
    assert_eq!(v[0]["category"], 2);
    assert_eq!(v[1]["size"], 5);
    let t = text(&tool(&d, &["records", path(&f)]));
    assert_eq!(t.lines().count(), 2);
    let v = json(&tool(&d, &["info", path(&f), "--json"]));
    assert_eq!(v["app_info_bytes"], 276);
    let clip = synth::pqa(
        "Clip",
        &PqaHeader::new("2.1", "Synth Clip", &[], &[]),
        &[b"page"],
    );
    let f = put(&d, "clip.pqa", &synth::database(&clip));
    let v = json(&tool(&d, &["info", path(&f), "--json"]));
    assert_eq!(v["kind"], "pqa");
    assert_eq!(v["pqa"]["title"], "Synth Clip");
    assert_eq!(v["pqa"]["version"], "2.1");
    let t = text(&tool(&d, &["info", path(&f)]));
    assert!(t.contains("pqa: title Synth Clip, version 2.1"), "{t}");
}

#[test]
fn resources_and_code() {
    let d = dir("palmdb-code");
    let f = put(
        &d,
        "app.prc",
        &synth::database(&synth::app("Synth App", b"SyAp")),
    );
    let v = json(&tool(&d, &["resources", path(&f), "--json"]));
    assert_eq!(v[0]["type"], "code");
    assert_eq!(v[0]["id"], 0);
    assert_eq!(v[10]["type"], "ARMC");
    let t = text(&tool(&d, &["resources", path(&f)]));
    assert!(t.contains("tAIN  1000"), "{t}");
    let v = json(&tool(&d, &["code", path(&f), "--json"]));
    assert_eq!(v["code0"]["below_a5"], 64);
    assert_eq!(v["code0"]["jump_table"]["entries"][1]["segment"], 2);
    assert_eq!(v["code0"]["jump_table"]["entries"][1]["offset"], 16);
    assert_eq!(v["segments"][1]["size"], 32);
    assert_eq!(v["pref"]["stack_size"], 4096);
    assert_eq!(v["data0"]["blocks"][0]["a5_offset"], -64);
    assert_eq!(v["data0"]["image_bytes"], 112);
    assert_eq!(v["name"], "Synth App");
    let t = text(&tool(&d, &["code", path(&f)]));
    assert!(t.contains("jump table: 2 entries at A5+32"), "{t}");
    assert!(t.contains("  1: segment 2 offset 0x10"), "{t}");
    assert!(t.contains("data 0 block: A5-64 12 bytes"), "{t}");
    assert!(t.contains("pref 0: priority 30, stack 4096 bytes"), "{t}");
}

#[test]
fn errors_exit_1() {
    let d = dir("palmdb-errors");
    let f = put(&d, "short.pdb", &[0; 10]);
    let out = tool(&d, &["info", path(&f)]);
    assert_eq!(out.status.code(), Some(1));
    let e = String::from_utf8_lossy(&out.stderr);
    assert!(e.contains("shorter than the 78-byte header"), "{e}");
    let f = put(
        &d,
        "app.prc",
        &synth::database(&synth::app("Synth App", b"SyAp")),
    );
    let out = tool(&d, &["records", path(&f)]);
    assert_eq!(out.status.code(), Some(1));
    let out = tool(&d, &["info", path(&d.join("missing.pdb"))]);
    assert_eq!(out.status.code(), Some(1));
}
