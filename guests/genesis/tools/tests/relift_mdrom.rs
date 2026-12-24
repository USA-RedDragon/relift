//! `relift-mdrom` as a subprocess over synthetic ROMs.

use std::path::{Path, PathBuf};
use std::process::{Output, Stdio};

use relift_genesis_formats::synth::{self, Spec, ram_field};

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

fn mdrom(dir: &Path, args: &[&str]) -> Output {
    relift_proc::command(env!("CARGO_BIN_EXE_relift-mdrom"))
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
fn json_reports_everything() {
    let d = dir("mdrom-json");
    let rom = synth::rom(&Spec {
        len: 0x30_0000,
        extra: Some(ram_field(0xF8, 0x20, 0x20_0001, 0x20_FFFF)),
        region: *b"JUE",
        ..Spec::default()
    });
    let f = put(&d, "game.md", &rom);
    let out = mdrom(&d, &["info", path(&f), "--json"]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let v: serde_json::Value = serde_json::from_slice(&out.stdout).expect("JSON output");
    assert_eq!(v["container"], "raw");
    assert_eq!(v["system"], "genesis");
    assert_eq!(v["header"]["system_string"], "mega-drive");
    assert_eq!(v["header"]["checksum"]["ok"], true);
    assert_eq!(v["header"]["extra_memory"]["kind"], "sram");
    assert_eq!(v["header"]["extra_memory"]["size_bytes"], 0x8000);
    assert_eq!(v["header"]["region"]["preferred"], "americas");
    assert_eq!(v["mapper"]["kind"], "sram");
    assert_eq!(v["mapper"]["toggle_needed"], true);
}

#[test]
fn text_reports_the_main_lines_for_smd() {
    let d = dir("mdrom-text");
    let rom = synth::rom(&Spec {
        smd: true,
        system: "SEGA 32X".into(),
        ..Spec::default()
    });
    let f = put(&d, "game.smd", &rom);
    let out = mdrom(&d, &["info", path(&f)]);
    assert!(out.status.success());
    let t = String::from_utf8_lossy(&out.stdout);
    assert!(t.contains("container: smd"), "{t}");
    assert!(t.contains("system: 32x"), "{t}");
    assert!(t.contains("checksum: "), "{t}");
    assert!(t.contains(" ok"), "{t}");
    assert!(t.contains("mapper: plain"), "{t}");
}

#[test]
fn stdin_and_errors() {
    let d = dir("mdrom-err");
    let f = put(&d, "short.bin", &[0u8; 100]);
    let out = mdrom(&d, &["info", path(&f)]);
    assert!(!out.status.success());
    let e = String::from_utf8_lossy(&out.stderr);
    assert!(e.starts_with("relift-mdrom: "), "{e}");
    assert!(e.contains("shorter than"), "{e}");
    let out = mdrom(&d, &["info", "missing.bin"]);
    assert!(!out.status.success());
}
