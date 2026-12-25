//! `relift-amiga` as a subprocess over synthetic images.

use std::path::{Path, PathBuf};
use std::process::{Output, Stdio};

use relift_amiga_formats::bootblock::DosType;
use relift_amiga_formats::synth::{self, SynthHunk, Volume};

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
    relift_proc::command(env!("CARGO_BIN_EXE_relift-amiga"))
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

fn ok(o: &Output) {
    assert!(o.status.success(), "{}", String::from_utf8_lossy(&o.stderr));
}

fn disk() -> Vec<u8> {
    let prog = synth::hunk_file(&[
        SynthHunk::code(&[0x70, 0x00, 0x4E, 0x75]),
        SynthHunk::bss(16),
    ]);
    let mut v = Volume::floppy(DosType::FFS, "Tool")
        .dir("c")
        .file("c/prog", &prog)
        .file("readme", b"synthetic\n");
    v.boot_code = Some(vec![0x70, 0x00, 0x4E, 0x75]);
    v.build()
}

#[test]
fn info_json_for_a_floppy() {
    let d = dir("amiga-info");
    let f = put(&d, "disk.adf", &disk());
    let o = tool(&d, &["info", path(&f), "--json"]);
    ok(&o);
    let v: serde_json::Value = serde_json::from_slice(&o.stdout).expect("JSON");
    assert_eq!(v["kind"], "adf");
    assert_eq!(v["density"], "dd");
    assert_eq!(v["bootblock"]["bootable"], true);
    assert_eq!(v["bootblock"]["dos_type"], "DOS1");
    assert_eq!(v["volume"]["name"], "Tool");
}

#[test]
fn files_cat_and_hunks() {
    let d = dir("amiga-files");
    let f = put(&d, "disk.adf", &disk());
    let o = tool(&d, &["files", path(&f), "--json"]);
    ok(&o);
    let v: serde_json::Value = serde_json::from_slice(&o.stdout).expect("JSON");
    let paths: Vec<&str> = v
        .as_array()
        .unwrap()
        .iter()
        .map(|e| e["path"].as_str().unwrap())
        .collect();
    assert_eq!(paths, ["c", "c/prog", "readme"]);
    let o = tool(&d, &["cat", path(&f), "README"]);
    ok(&o);
    assert_eq!(o.stdout, b"synthetic\n");
    let spec = format!("{}:c/prog", path(&f));
    let o = tool(&d, &["hunks", &spec, "--json"]);
    ok(&o);
    let v: serde_json::Value = serde_json::from_slice(&o.stdout).expect("JSON");
    assert_eq!(v["hunks"][0]["type"], "code");
    assert_eq!(v["hunks"][1]["type"], "bss");
    assert_eq!(v["hunks"][1]["alloc"], 16);
}

#[test]
fn rom_and_errors() {
    let d = dir("amiga-rom");
    let r = put(
        &d,
        "k.rom",
        &synth::rom(0x8_0000, 0xF8_0000, (40, 63), b"x"),
    );
    let o = tool(&d, &["info", path(&r), "--json"]);
    ok(&o);
    let v: serde_json::Value = serde_json::from_slice(&o.stdout).expect("JSON");
    assert_eq!(v["kind"], "rom");
    assert_eq!(v["version"], "40.63");
    assert_eq!(v["checksum_ok"], true);
    let mut enc = b"AMIROMTYPE1".to_vec();
    enc.resize(1000, 0);
    let e = put(&d, "e.rom", &enc);
    let o = tool(&d, &["info", path(&e)]);
    assert!(!o.status.success());
    assert!(String::from_utf8_lossy(&o.stderr).contains("encrypted ROM"));
    let o = tool(&d, &["info", path(&d.join("missing.adf"))]);
    assert!(!o.status.success());
}
