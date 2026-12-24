//! `relift-saturn` as a subprocess over synthetic discs.

use std::path::Path;

use relift_saturn_formats::synth::{self, IpSpec};

fn disc(dir: &Path) -> std::path::PathBuf {
    let ip = synth::ip_bin(&IpSpec::default());
    let iso = synth::iso(&ip, &[("BOOT.BIN", b"hello first read")]);
    let p = dir.join("t.iso");
    relift_cache::write_if_changed(&p, &iso).unwrap();
    p
}

fn run(args: &[&str]) -> std::process::Output {
    relift_proc::command(env!("CARGO_BIN_EXE_relift-saturn"))
        .args(args)
        .output()
        .unwrap()
}

#[test]
fn header_text_and_json() {
    let d = tempfile::tempdir().unwrap();
    let p = disc(d.path());
    let out = run(&[p.to_str().unwrap()]);
    assert!(out.status.success());
    let text = String::from_utf8(out.stdout).unwrap();
    assert!(text.contains("SYNTHETIC TEST DISC"), "{text}");
    assert!(text.contains("T-0000H"), "{text}");
    let out = run(&["--json", p.to_str().unwrap()]);
    let v: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
    assert_eq!(v["header"]["product_number"], "T-0000H");
    assert_eq!(v["header"]["first_read_address"], 0x0600_4000);
    assert_eq!(v["tracks"].as_array().unwrap().len(), 1);
}

#[test]
fn files_and_extract() {
    let d = tempfile::tempdir().unwrap();
    let p = disc(d.path());
    let out = run(&["files", "--json", p.to_str().unwrap()]);
    let v: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
    assert!(
        v.as_array()
            .unwrap()
            .iter()
            .any(|e| e["path"].as_str().unwrap().ends_with("BOOT.BIN"))
    );
    let out = run(&["extract", p.to_str().unwrap(), "BOOT.BIN"]);
    assert_eq!(out.stdout, b"hello first read");
}

#[test]
fn bad_input_fails_with_one_line() {
    let d = tempfile::tempdir().unwrap();
    let p = d.path().join("junk.iso");
    relift_cache::write_if_changed(&p, &[0u8; 4096]).unwrap();
    let out = run(&[p.to_str().unwrap()]);
    assert!(!out.status.success());
    assert!(String::from_utf8_lossy(&out.stderr).starts_with("relift-saturn:"));
}
