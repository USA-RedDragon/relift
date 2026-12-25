//! `relift-c64img` as a subprocess over synthetic images.

use std::path::{Path, PathBuf};
use std::process::{Output, Stdio};

use relift_c64_formats::d64::Geometry;
use relift_c64_formats::{D64, FileType, synth};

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
    relift_proc::command(env!("CARGO_BIN_EXE_relift-c64img"))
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
fn d64_directory_as_json_and_text() {
    let d = dir("c64-d64");
    let mut disk = D64::format(Geometry::STANDARD, b"SYNTH", *b"01");
    disk.save(b"HELLO", FileType::Prg, &synth::basic_sys(2064))
        .expect("saved");
    let f = put(&d, "s.d64", disk.bytes());
    let v = json(&tool(&d, &["info", "--json", path(&f)]));
    assert_eq!(v["kind"], "d64");
    assert_eq!(v["name"], "SYNTH");
    assert_eq!(v["files"][0]["name"], "HELLO");
    assert_eq!(v["files"][0]["type"], "PRG");
    assert_eq!(v["blocks_free"], 663);
    let t = String::from_utf8_lossy(&tool(&d, &["info", path(&f)]).stdout).into_owned();
    assert!(t.contains("kind: d64"), "{t}");
    assert!(t.contains("name=HELLO"), "{t}");
}

#[test]
fn prg_crt_and_tap() {
    let d = dir("c64-misc");
    let f = put(&d, "p.prg", &synth::basic_sys(4096));
    let v = json(&tool(&d, &["info", "--json", path(&f)]));
    assert_eq!(
        (v["kind"].as_str(), v["sys"].as_u64()),
        (Some("prg"), Some(4096))
    );
    let f = put(&d, "c.crt", &synth::crt(32, 1, 0, &[(0, 0x8000, &[0; 32])]));
    let v = json(&tool(&d, &["info", "--json", path(&f)]));
    assert_eq!(v["hardware_name"], "EasyFlash");
    assert_eq!(v["mode"], "ultimax");
    let f = put(&d, "t.tap", &synth::tap(1, &[800, 800, 5000]));
    let v = json(&tool(&d, &["info", "--json", path(&f)]));
    assert_eq!(v["pulses"], 3);
    let f = put(&d, "forced.bin", &synth::prg(0x1000, 4));
    let v = json(&tool(&d, &["info", "--json", "--kind", "prg", path(&f)]));
    assert_eq!(v["load"], 4096);
}

#[test]
fn bad_input_is_one_line_on_stderr() {
    let d = dir("c64-bad");
    let f = put(&d, "e.bin", &[1]);
    let out = tool(&d, &["info", path(&f)]);
    assert_eq!(out.status.code(), Some(1));
    assert!(String::from_utf8_lossy(&out.stderr).contains("unsupported"));
    let out = tool(&d, &["info", "--kind", "d81", path(&f)]);
    assert_eq!(out.status.code(), Some(1));
    assert!(String::from_utf8_lossy(&out.stderr).contains("unknown kind"));
    let out = tool(&d, &["kinds"]);
    assert!(String::from_utf8_lossy(&out.stdout).contains("g64"));
}
