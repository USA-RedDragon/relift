//! `relift-ticalc` as a subprocess over synthetic files.

use std::path::{Path, PathBuf};
use std::process::{Output, Stdio};

use relift_ticalc_formats::synth::{
    MItem, ZVar, hex_text, m_file, m68k_asm_data, program_data, rom, tifl, z_file, z80_asm_body,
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
    relift_proc::command(env!("CARGO_BIN_EXE_relift-ticalc"))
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

fn json_of(d: &Path, f: &Path) -> serde_json::Value {
    let out = tool(d, &["info", path(f), "--json"]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    serde_json::from_slice(&out.stdout).expect("JSON output")
}

#[test]
fn program_file_json_and_text() {
    let d = dir("ticalc-prog");
    let body = program_data(&z80_asm_body(&[0xC9]));
    let f = put(
        &d,
        "p.8xp",
        &z_file(
            true,
            "c",
            &[ZVar {
                type_id: 5,
                name: "HI",
                archived: true,
                data: &body,
            }],
        ),
    );
    let v = json_of(&d, &f);
    assert_eq!(v["kind"], "z80-var");
    assert_eq!(v["checksum_ok"], true);
    assert_eq!(v["body"]["vars"][0]["program"]["kind"], "z80-asm");
    assert_eq!(v["body"]["vars"][0]["program"]["load_addr"], 0x9D95);
    let t = String::from_utf8_lossy(&tool(&d, &["info", path(&f)]).stdout).into_owned();
    assert!(t.contains("program: z80-asm at 0x9d95"), "{t}");
    assert!(t.contains("archived"), "{t}");
}

#[test]
fn m68k_and_flash_files() {
    let d = dir("ticalc-68k");
    let asm = m68k_asm_data(&[0x4E, 0x75]);
    let f = put(
        &d,
        "a.89z",
        &m_file(b"**TI89**", "main", "", &[MItem::Var("a", 0x21, 0, &asm)]),
    );
    let v = json_of(&d, &f);
    assert_eq!(v["kind"], "m68k-var");
    assert_eq!(v["vars"][0]["asm"]["tag_ok"], true);
    let h = hex_text(&[(0x1D, 0x4000, &[1, 2, 3])]);
    let f = put(&d, "a.8xk", &tifl("App", 0x73, 0x24, 0, &h));
    let v = json_of(&d, &f);
    assert_eq!(v["headers"][0]["pages"][0]["page"], 0x1D);
    assert_eq!(v["headers"][0]["data_type"], "app");
}

#[test]
fn rom_detection_and_override() {
    let d = dir("ticalc-rom");
    let f = put(&d, "r.rom", &rom(4096 * 1024, &[]));
    let v = json_of(&d, &f);
    assert_eq!(v["model"], "ti84pce");
    assert_eq!(v["ambiguous"], true);
    let t = String::from_utf8_lossy(&tool(&d, &["info", path(&f), "--model", "v200"]).stdout)
        .into_owned();
    assert!(t.contains("model: v200 (m68k, override)"), "{t}");
}

#[test]
fn checksum_strict_and_bad_input() {
    let d = dir("ticalc-bad");
    let mut b = z_file(
        true,
        "",
        &[ZVar {
            type_id: 0,
            name: "A",
            archived: false,
            data: &[1],
        }],
    );
    let n = b.len();
    b[n - 2] ^= 1;
    let f = put(&d, "bad.8xn", &b);
    let t = String::from_utf8_lossy(&tool(&d, &["info", path(&f)]).stdout).into_owned();
    assert!(t.contains("checksum: mismatch"), "{t}");
    let out = tool(&d, &["info", path(&f), "--strict"]);
    assert_eq!(out.status.code(), Some(1));
    assert!(String::from_utf8_lossy(&out.stderr).contains("checksum"));
    let f = put(&d, "e.bin", &[]);
    assert_eq!(tool(&d, &["info", path(&f)]).status.code(), Some(1));
    let f = put(&d, "t82.82p", b"**TI82**\x1a\x0a\0");
    let out = tool(&d, &["info", path(&f)]);
    assert!(String::from_utf8_lossy(&out.stderr).contains("TI-82"));
}

#[test]
fn kinds_lists_models() {
    let d = dir("ticalc-kinds");
    let t = String::from_utf8_lossy(&tool(&d, &["kinds"]).stdout).into_owned();
    assert!(
        t.contains("**TIFL**") && t.contains("models\tti83 ti83p"),
        "{t}"
    );
}
