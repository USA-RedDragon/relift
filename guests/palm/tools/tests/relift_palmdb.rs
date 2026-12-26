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

#[test]
fn bitmaps_and_fonts_of_an_art_database() {
    let d = dir("palmdb-art");
    let f = put(&d, "art.prc", &synth::database(&synth::art("Art", b"ArtT")));
    let v = json(&tool(&d, &["bitmaps", path(&f), "--json"]));
    let fams = v.as_array().expect("families");
    assert_eq!(fams.len(), 3);
    assert_eq!(fams[0]["type"], "tAIB");
    let m = fams[1]["members"].as_array().expect("members");
    assert_eq!(m.len(), 7);
    assert_eq!(m[4]["dummy"], true);
    assert_eq!(m[5]["density"], 144);
    assert_eq!(m[6]["depth"], 16);
    assert_eq!(m[6]["compression"], "packbits");
    assert_eq!(fams[2]["members"][0]["color_table"], 4);
    let t = text(&tool(&d, &["bitmaps", path(&f)]));
    assert!(t.contains("Tbmp 1000"), "{t}");
    assert!(t.contains("v3 32x32 16 bpp density 144 packbits"), "{t}");

    let png = d.join("out.png");
    text(&tool(
        &d,
        &[
            "bitmap",
            path(&f),
            "Tbmp",
            "1000",
            "--depth",
            "8",
            "--density",
            "144",
            "--out",
            path(&png),
        ],
    ));
    let b = std::fs::read(&png).expect("the PNG is written");
    assert_eq!(&b[..8], b"\x89PNG\r\n\x1a\n");
    assert_eq!(&b[16..24], &[0, 0, 0, 32, 0, 0, 0, 32]);
    text(&tool(
        &d,
        &[
            "bitmap",
            path(&f),
            "tAIB",
            "1000",
            "--member",
            "0",
            "--out",
            path(&png),
        ],
    ));
    let b = std::fs::read(&png).expect("the PNG is written");
    assert_eq!(&b[16..24], &[0, 0, 0, 22, 0, 0, 0, 22]);
    let bad = tool(&d, &["bitmap", path(&f), "Tbmp", "7", "--out", path(&png)]);
    assert!(!bad.status.success());
    assert!(String::from_utf8_lossy(&bad.stderr).contains("no resource Tbmp 7"));

    let v = json(&tool(&d, &["fonts", path(&f), "--json"]));
    let fonts = v.as_array().expect("fonts");
    assert_eq!(fonts.len(), 2);
    assert_eq!(fonts[0]["type"], "NFNT");
    assert_eq!(fonts[0]["glyphs"], 20);
    assert_eq!(fonts[0]["missing"], 4);
    assert_eq!(fonts[1]["densities"], serde_json::json!([72, 144]));
    let t = text(&tool(&d, &["fonts", path(&f)]));
    assert!(t.contains("nfnt 129: chars 32..51, height 11"), "{t}");
}

#[test]
fn pqa_info_decodes_the_icons() {
    use relift_palm_formats::Family;
    use relift_palm_formats::bitmap::Compression;
    let d = dir("palmdb-pqa-icons");
    let icon = Family::new(vec![synth::bitmap(1, 1, Compression::None, 32, 32)]).to_bytes();
    let small = Family::new(vec![synth::bitmap(1, 1, Compression::ScanLine, 15, 9)]).to_bytes();
    let launch = PqaHeader::new("1.0", "Clip", &icon, &small);
    let f = put(
        &d,
        "c.pqa",
        &synth::database(&synth::pqa("Clip", &launch, &[b"x"])),
    );
    let v = json(&tool(&d, &["info", path(&f), "--json"]));
    assert_eq!(v["pqa"]["icons"]["icon"][0]["width"], 32);
    assert_eq!(v["pqa"]["icons"]["small_icon"][0]["height"], 9);
}

#[test]
fn functions_of_synthetic_apps() {
    let d = dir("palmdb-functions");
    let f = put(
        &d,
        "patterns.prc",
        &synth::database(&relift_palm_analyze::synth::patterns()),
    );
    let v = json(&tool(&d, &["functions", path(&f), "--json"]));
    assert_eq!(v["functions"].as_array().unwrap().len(), 6);
    assert_eq!(v["unresolved"][0]["bank"], "code 1");
    assert!(v["summary"].as_str().unwrap().starts_with("functions 6 "));
    let t = text(&tool(&d, &["functions", path(&f)]));
    assert!(t.contains("trap A19F FrmSetEventHandler sites 1"), "{t}");
    assert!(t.lines().last().unwrap().starts_with("functions 6 "), "{t}");
    let a = put(
        &d,
        "native.prc",
        &synth::database(&relift_palm_analyze::synth::arm_app()),
    );
    let v = json(&tool(&d, &["functions", path(&a), "--json"]));
    let arm = |v: &serde_json::Value| {
        v["functions"]
            .as_array()
            .unwrap()
            .iter()
            .filter(|f| f["bank"] == "ARMC 1")
            .count()
    };
    assert_eq!(arm(&v), 3);
    let v = json(&tool(&d, &["functions", path(&a), "--v4t", "--json"]));
    assert_eq!(arm(&v), 2);
}
