//! `relift-cdidisc` as a subprocess over synthetic images.

use std::path::{Path, PathBuf};
use std::process::{Output, Stdio};

use relift_cdi_formats::SectorLayout;
use relift_cdi_formats::synth::{self, ModuleSpec, Node, Spec};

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
    relift_proc::command(env!("CARGO_BIN_EXE_relift-cdidisc"))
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

fn spec(layout: SectorLayout) -> Spec {
    Spec {
        root: vec![
            Node::File("top".to_owned(), b"abc".to_vec()),
            Node::Dir(
                "d".to_owned(),
                vec![Node::File("inner".to_owned(), vec![9u8; 3000])],
            ),
        ],
        layout,
        ..Spec::default()
    }
}

fn json(out: &Output) -> serde_json::Value {
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    serde_json::from_slice(&out.stdout).expect("JSON output")
}

#[test]
fn text_lists_label_path_table_and_tree() {
    let d = dir("cdidisc-text");
    let img = put(&d, "a.iso", &synth::image(&spec(SectorLayout::Cooked2048)));
    let out = tool(&d, &[path(&img)]);
    assert!(out.status.success());
    let text = String::from_utf8_lossy(&out.stdout);
    assert!(text.contains("volume: SYNTH"), "{text}");
    assert!(text.contains("system: CD-RTOS"), "{text}");
    assert!(text.contains("application: /cdi/boot"), "{text}");
    assert!(text.contains("sectors: 2048"), "{text}");
    assert!(text.contains("top  3 bytes  file 1"), "{text}");
    assert!(text.contains("d/\n"), "{text}");
    assert!(text.contains("d/inner  3000 bytes"), "{text}");
    assert!(text.contains("dir 2: parent 1"), "{text}");
}

#[test]
fn json_reports_entries_and_verification_for_raw_images() {
    let d = dir("cdidisc-json");
    let img = put(&d, "a.bin", &synth::image(&spec(SectorLayout::Raw2352)));
    let v = json(&tool(&d, &["--json", "--verify", path(&img)]));
    assert_eq!(v["sectors"], "2352");
    assert_eq!(v["volume_id"], "SYNTH");
    assert_eq!(v["system_id"], "CD-RTOS");
    let entries = v["entries"].as_array().expect("entries");
    assert_eq!(entries.len(), 3);
    assert_eq!(entries[2]["path"], "d/inner");
    assert_eq!(entries[2]["size"], 3000);
    assert_eq!(entries[1]["dir"], true);
    assert_eq!(v["path_table"].as_array().expect("table").len(), 2);
    assert_eq!(v["verify"]["bad_edc"], 0);
    assert_eq!(v["verify"]["bad_headers"], 0);
}

#[test]
fn verify_counts_a_damaged_sector() {
    let d = dir("cdidisc-damage");
    let mut bytes = synth::image(&spec(SectorLayout::Raw2352));
    bytes[21 * 2352 + 200] ^= 0xFF;
    let img = put(&d, "a.bin", &bytes);
    let v = json(&tool(&d, &["--json", "--verify", path(&img)]));
    assert_eq!(v["verify"]["bad_edc"], 1);
    assert_eq!(v["verify"]["first_bad"], 21);
}

#[test]
fn extract_writes_the_file() {
    let d = dir("cdidisc-extract");
    let img = put(
        &d,
        "a.iso",
        &synth::image(&spec(SectorLayout::Stripped2336)),
    );
    let out_path = d.join("out.bin");
    let out = tool(&d, &["extract", path(&img), "d/inner", path(&out_path)]);
    assert!(out.status.success());
    assert_eq!(std::fs::read(&out_path).expect("written"), vec![9u8; 3000]);
}

#[test]
fn extract_missing_path_fails() {
    let d = dir("cdidisc-missing");
    let img = put(&d, "a.iso", &synth::image(&spec(SectorLayout::Cooked2048)));
    let out_path = d.join("out.bin");
    let out = tool(&d, &["extract", path(&img), "nope", path(&out_path)]);
    assert_eq!(out.status.code(), Some(1));
    assert!(String::from_utf8_lossy(&out.stderr).contains("not found"));
    assert!(!out_path.exists());
}

#[test]
fn bad_image_fails_with_one_line() {
    let d = dir("cdidisc-bad");
    let img = put(&d, "bad.iso", &[0u8; 2048 * 20]);
    let out = tool(&d, &[path(&img)]);
    assert_eq!(out.status.code(), Some(1));
    let err = String::from_utf8_lossy(&out.stderr);
    assert!(err.starts_with("relift-cdidisc: not a CD-i disc"), "{err}");
    assert_eq!(err.lines().count(), 1);
}

#[test]
fn modules_print_text_and_json() {
    let d = dir("cdidisc-modules");
    let mut bytes = synth::module(&ModuleSpec::default());
    let mut bad = synth::module(&ModuleSpec {
        name: "broken".to_owned(),
        ..ModuleSpec::default()
    });
    let n = bad.len();
    bad[n - 4] ^= 1;
    bytes.extend_from_slice(&bad);
    let f = put(&d, "mods", &bytes);
    let out = tool(&d, &["modules", path(&f)]);
    assert!(out.status.success());
    let text = String::from_utf8_lossy(&out.stdout);
    assert!(text.contains("prog  program"), "{text}");
    assert!(text.contains("parity ok  crc ok"), "{text}");
    assert!(text.contains("broken  program"), "{text}");
    assert!(text.contains("parity ok  crc BAD"), "{text}");
    let v = json(&tool(&d, &["modules", "--json", path(&f)]));
    let list = v["modules"].as_array().expect("modules");
    assert_eq!(list.len(), 2);
    assert_eq!(list[0]["crc_ok"], true);
    assert_eq!(list[1]["crc_ok"], false);
    assert_eq!(list[1]["name"], "broken");
    assert_eq!(list[0]["stack"], 256);
}

#[test]
fn modules_error_exits_one() {
    let d = dir("cdidisc-modules-bad");
    let f = put(&d, "short", &[1u8; 20]);
    let out = tool(&d, &["modules", path(&f)]);
    assert_eq!(out.status.code(), Some(1));
    assert!(String::from_utf8_lossy(&out.stderr).contains("not an OS-9 module"));
}
