//! `relift-bbcimg` as a subprocess over synthetic images.

use std::path::{Path, PathBuf};
use std::process::{Output, Stdio};

use relift_bbc_formats::Boot;
use relift_bbc_formats::synth::{DiscFile, cfs_file, gzip, rom, side, uef};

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
    relift_proc::command(env!("CARGO_BIN_EXE_relift-bbcimg"))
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

fn ok(out: &Output) -> String {
    assert!(
        out.status.success(),
        "stderr: {}",
        String::from_utf8_lossy(&out.stderr)
    );
    String::from_utf8(out.stdout.clone()).expect("utf-8")
}

fn disc() -> Vec<u8> {
    side(
        "SYNTH",
        Boot::Exec,
        200,
        &[DiscFile {
            dir: '$',
            name: "!BOOT",
            load: 0,
            exec: 0,
            locked: true,
            data: b"CHAIN \"X\"\r",
        }],
    )
}

#[test]
fn disc_info_json_and_cat() {
    let d = dir("bbc-disc");
    let f = put(&d, "g.ssd", &disc());
    let v: serde_json::Value =
        serde_json::from_str(&ok(&tool(&d, &["info", path(&f), "--json"]))).expect("json");
    assert_eq!(v["kind"], "ssd");
    assert_eq!(v["sides"][0]["title"], "SYNTH");
    assert_eq!(v["sides"][0]["boot"], "exec");
    assert_eq!(v["sides"][0]["files"][0]["name"], "$.!BOOT");
    assert_eq!(v["sides"][0]["files"][0]["locked"], true);
    let text = ok(&tool(&d, &["info", path(&f)]));
    assert!(text.contains("boot exec"), "{text}");
    let cat = ok(&tool(&d, &["cat", path(&f)]));
    assert!(cat.starts_with("0 $.!BOOT"), "{cat}");
    assert!(cat.trim_end().ends_with(" L"), "{cat}");
    let out = d.join("boot.txt");
    ok(&tool(&d, &["extract", path(&f), "!boot", path(&out)]));
    assert_eq!(std::fs::read(&out).expect("written"), b"CHAIN \"X\"\r");
    let miss = tool(&d, &["extract", path(&f), "NONE", path(&out)]);
    assert!(!miss.status.success());
    assert!(String::from_utf8_lossy(&miss.stderr).contains("no file NONE"));
}

#[test]
fn tape_info_and_extract() {
    let d = dir("bbc-tape");
    let data: Vec<u8> = (0..400u32).map(|i| i as u8).collect();
    let tape = cfs_file("GAME", 0xFFFF_0E00, 0xFFFF_8023, &data, 256);
    let f = put(
        &d,
        "t.uef",
        &gzip(&uef(&[(0x0005, &[0x03]), (0x0100, &tape)])),
    );
    let v: serde_json::Value =
        serde_json::from_str(&ok(&tool(&d, &["info", path(&f), "--json"]))).expect("json");
    assert_eq!(v["kind"], "uef");
    assert_eq!(v["gzip"], true);
    assert_eq!(v["machine"], "master");
    assert_eq!(v["files"][0]["name"], "GAME");
    assert_eq!(v["files"][0]["blocks"], 2);
    assert_eq!(v["files"][0]["complete"], true);
    let out = d.join("game.bin");
    ok(&tool(&d, &["extract", path(&f), "game", path(&out)]));
    assert_eq!(std::fs::read(&out).expect("written"), data);
}

#[test]
fn rom_info_and_errors() {
    let d = dir("bbc-rom");
    let f = put(&d, "s.rom", &rom(0x82, 2, "UTIL", None, "(C)relift"));
    let v: serde_json::Value =
        serde_json::from_str(&ok(&tool(&d, &["info", path(&f), "--json"]))).expect("json");
    assert_eq!(v["kind"], "rom");
    assert_eq!(v["title"], "UTIL");
    assert_eq!(v["service"], 0x8200);
    assert_eq!(v["language"], serde_json::Value::Null);
    let cat = tool(&d, &["cat", path(&f)]);
    assert!(!cat.status.success());
    let bad = put(&d, "bad.uef", b"nope");
    let out = tool(&d, &["info", path(&bad)]);
    assert!(!out.status.success());
    assert!(String::from_utf8_lossy(&out.stderr).starts_with("relift-bbcimg: "));
}
