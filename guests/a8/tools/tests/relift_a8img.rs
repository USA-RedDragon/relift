//! `relift-a8img` as a subprocess over synthetic images.

use std::path::{Path, PathBuf};
use std::process::{Output, Stdio};

use relift_a8_formats::Car;
use relift_a8_formats::synth::{atx, boot_tape, dos2_disk, pattern, xex};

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
    relift_proc::command(env!("CARGO_BIN_EXE_relift-a8img"))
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

fn info_json(d: &Path, f: &Path, extra: &[&str]) -> serde_json::Value {
    let mut args = vec!["info", path(f), "--json"];
    args.extend_from_slice(extra);
    let out = tool(d, &args);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    serde_json::from_slice(&out.stdout).expect("JSON output")
}

#[test]
fn disk_json_and_text() {
    let d = dir("a8-disk");
    let disk = dos2_disk(128, 720, &[("HELLO.TXT", b"hello world")]);
    let f = put(&d, "d.atr", &disk.encode_atr());
    let v = info_json(&d, &f, &[]);
    assert_eq!(v["kind"], "atr");
    assert_eq!(v["sectors"], 720);
    assert_eq!(v["density"], "single (SD)");
    assert_eq!(v["dos2"]["files"][0]["name"], "HELLO.TXT");
    assert_eq!(v["dos2"]["files"][0]["bytes"], 11);
    let x = put(&d, "d.xfd", &disk.encode_xfd());
    let t = String::from_utf8_lossy(&tool(&d, &["info", path(&x)]).stdout).into_owned();
    assert!(t.contains("kind: xfd") && t.contains("HELLO.TXT"), "{t}");
}

#[test]
fn program_tape_and_atx() {
    let d = dir("a8-prog");
    let f = put(
        &d,
        "p.xex",
        &xex(&[(0x2000, &[0xEA; 4], true), (0x02E0, &[0x00, 0x20], false)]),
    );
    let v = info_json(&d, &f, &[]);
    assert_eq!(v["run"], "$2000");
    assert_eq!(v["segments"].as_array().map(Vec::len), Some(2));
    let f = put(
        &d,
        "t.cas",
        &boot_tape("x", 0x0700, 0x0710, &[1; 50]).encode(),
    );
    let v = info_json(&d, &f, &[]);
    assert_eq!(v["boot"]["header"]["load"], "$0700");
    assert_eq!(v["records"], 2);
    let f = put(&d, "a.atx", &atx(2, &[(0, 3)]).encode());
    let v = info_json(&d, &f, &[]);
    assert_eq!(v["tracks"], 2);
    assert_eq!(v["duplicates"][0]["sector"], 3);
}

#[test]
fn cartridges_and_errors() {
    let d = dir("a8-cart");
    let f = put(&d, "c.car", &Car::new(1, &pattern(8192, 4)).encode());
    let v = info_json(&d, &f, &[]);
    assert_eq!(v["type"], 1);
    assert_eq!(v["checksum_ok"], true);
    assert_eq!(v["verify"], "ok");
    let f = put(&d, "r.rom", &pattern(16384, 1));
    let v = info_json(&d, &f, &[]);
    assert_eq!(v["type"], 2);
    assert_eq!(v["source"], "size");
    let v = info_json(&d, &f, &["--cart-type", "15"]);
    assert_eq!(
        (v["type"].clone(), v["source"].clone()),
        (15.into(), "override".into())
    );
    let out = tool(&d, &["info", path(&f), "--cart-type", "1"]);
    assert_eq!(out.status.code(), Some(1));
    let f = put(&d, "junk.dat", &[1, 2, 3]);
    let out = tool(&d, &["info", path(&f)]);
    assert_eq!(out.status.code(), Some(1));
    assert!(String::from_utf8_lossy(&out.stderr).contains("unsupported"));
    let out = tool(&d, &["kinds"]);
    assert!(String::from_utf8_lossy(&out.stdout).contains("atx"));
}
