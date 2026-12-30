//! `relift-fmtowns` as a subprocess over synthetic discs.

use std::path::{Path, PathBuf};

use relift_fmtowns_formats::synth::{self, P3Spec};

fn disc(dir: &Path) -> PathBuf {
    let p3 = synth::p3(&[0x90; 64], &P3Spec::default());
    let mz = synth::mz(&[0xC3; 16], &[], (0, 0), (0, 0x100));
    let iso = synth::iso(
        &synth::ipl_sector(),
        &[
            ("GAME.EXP", &p3),
            ("DOS/STUB.EXE", &mz),
            ("NOTE.TXT", b"hello"),
        ],
    );
    let p = dir.join("t.iso");
    relift_cache::write_if_changed(&p, &iso).unwrap();
    p
}

fn run(args: &[&str]) -> std::process::Output {
    relift_proc::command(env!("CARGO_BIN_EXE_relift-fmtowns"))
        .args(args)
        .output()
        .unwrap()
}

fn json(args: &[&str]) -> serde_json::Value {
    let out = run(args);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    serde_json::from_slice(&out.stdout).unwrap()
}

#[test]
fn info_text_and_json() {
    let d = tempfile::tempdir().unwrap();
    let p = disc(d.path());
    let out = run(&["info", p.to_str().unwrap()]);
    let text = String::from_utf8(out.stdout).unwrap();
    assert!(text.contains("IPL4, entry B000:0004"), "{text}");
    assert!(text.contains("SYNTH_TOWNS"), "{text}");
    let v = json(&["info", "--json", p.to_str().unwrap()]);
    assert_eq!(v["format"], "iso");
    assert_eq!(v["ipl"]["signature"], true);
    assert_eq!(v["ipl"]["entry_address"], 0xB0004);
    assert_eq!(v["volume"]["id"], "SYNTH_TOWNS");
    assert_eq!(v["tracks"].as_array().unwrap().len(), 1);
}

#[test]
fn tracks_ls_extract() {
    let d = tempfile::tempdir().unwrap();
    let p = disc(d.path());
    let v = json(&["tracks", "--json", p.to_str().unwrap()]);
    assert_eq!(v[0]["start_msf"], "00:02:00");
    let v = json(&["ls", "--json", p.to_str().unwrap()]);
    assert!(
        v.as_array()
            .unwrap()
            .iter()
            .any(|e| e["path"] == "/NOTE.TXT")
    );
    let out = run(&["extract", p.to_str().unwrap(), "NOTE.TXT", "-"]);
    assert_eq!(out.stdout, b"hello");
    let to = d.path().join("o.bin");
    assert!(
        run(&[
            "extract",
            p.to_str().unwrap(),
            "NOTE.TXT",
            to.to_str().unwrap()
        ])
        .status
        .success()
    );
    assert_eq!(std::fs::read(to).unwrap(), b"hello");
}

#[test]
fn exe_and_inventory() {
    let d = tempfile::tempdir().unwrap();
    let p = disc(d.path());
    let v = json(&["exe", "--json", p.to_str().unwrap(), "GAME.EXP"]);
    assert_eq!(v["kind"], "p3");
    assert_eq!(v["eip"], 0x40);
    assert_eq!(v["esp"], 0x8000);
    let v = json(&["exe", "--json", p.to_str().unwrap(), "DOS/STUB.EXE"]);
    assert_eq!(v["kind"], "mz");
    let text = run(&["exe", p.to_str().unwrap(), "GAME.EXP"]);
    assert!(
        String::from_utf8(text.stdout)
            .unwrap()
            .contains("Phar Lap P3")
    );
    assert!(
        !run(&["exe", p.to_str().unwrap(), "NOTE.TXT"])
            .status
            .success()
    );
    let v = json(&["inventory", "--json", p.to_str().unwrap()]);
    let class = |n: &str| {
        v.as_array()
            .unwrap()
            .iter()
            .find(|e| e["path"] == n)
            .unwrap()["class"]
            .clone()
    };
    assert_eq!(class("/GAME.EXP"), "p3");
    assert_eq!(class("/DOS/STUB.EXE"), "mz");
    assert_eq!(class("/NOTE.TXT"), "other");
}

#[test]
fn bad_input_fails_with_one_line() {
    let d = tempfile::tempdir().unwrap();
    let p = d.path().join("junk.iso");
    relift_cache::write_if_changed(&p, &[0u8; 4096]).unwrap();
    let out = run(&["ls", p.to_str().unwrap()]);
    assert!(!out.status.success());
    assert!(String::from_utf8_lossy(&out.stderr).starts_with("relift-fmtowns:"));
}
