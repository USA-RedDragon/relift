//! `relift-neorom` as a subprocess over synthetic sets and discs.

use std::path::{Path, PathBuf};
use std::process::{Output, Stdio};

use relift_neogeo_formats::synth::{self, Spec};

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
    relift_proc::command(env!("CARGO_BIN_EXE_relift-neorom"))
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

#[test]
fn neo_json_and_text() {
    let d = dir("neorom-neo");
    let f = put(&d, "game.neo", &synth::neo(&Spec::default()));
    let v = json(&tool(&d, &["info", path(&f), "--json"]));
    assert_eq!(v["kind"], "cartridge");
    assert_eq!(v["source"], "neo");
    assert_eq!(v["neo"]["name"], "Synth Test");
    assert_eq!(v["sizes"]["p"], 0x400);
    assert_eq!(v["program"]["entry"], 0x00C0_0402);
    let out = tool(&d, &["info", path(&f)]);
    assert!(out.status.success());
    let t = String::from_utf8_lossy(&out.stdout);
    assert!(t.contains("name: Synth Test"), "{t}");
    assert!(t.contains("entry $00C00402"), "{t}");
}

#[test]
fn loose_folder_with_swapped_p() {
    let d = dir("neorom-loose");
    let set = d.join("set");
    std::fs::create_dir_all(&set).expect("dir");
    for (n, b) in synth::loose(&Spec {
        swapped: true,
        ..Spec::default()
    }) {
        put(&set, &n, &b);
    }
    put(&set, "notes.txt", b"not a rom");
    let v = json(&tool(&d, &["info", path(&set), "--json"]));
    assert_eq!(v["source"], "loose");
    assert_eq!(v["p_order"], "word-swapped");
    assert_eq!(v["sizes"]["c"], 0x200);
}

#[test]
fn disc_lists_the_ipl() {
    let d = dir("neorom-disc");
    let ipl = synth::ipl_txt(&["FIX_CD.FIX,0,00", "PROG_CD.PRG,0,58000"]);
    let (cue, bin) = synth::disc(&[("IPL.TXT", &ipl)]);
    put(&d, "disc.bin", &bin);
    let f = put(&d, "disc.cue", cue.as_bytes());
    let v = json(&tool(&d, &["info", path(&f), "--json"]));
    assert_eq!(v["kind"], "disc");
    assert_eq!(v["ipl"][1]["file"], "PROG_CD.PRG");
    assert_eq!(v["ipl"][1]["offset"], 0x58000);
    let out = tool(&d, &["info", path(&f)]);
    assert!(String::from_utf8_lossy(&out.stdout).contains("ipl: PROG_CD.PRG bank 0 offset $58000"));
}

#[test]
fn refusals_exit_with_one_line() {
    let d = dir("neorom-refuse");
    let f = put(
        &d,
        "enc.neo",
        &synth::neo(&Spec {
            no_signature: true,
            ..Spec::default()
        }),
    );
    let out = tool(&d, &["info", path(&f)]);
    assert!(!out.status.success());
    let e = String::from_utf8_lossy(&out.stderr);
    assert!(e.starts_with("relift-neorom:"), "{e}");
    assert!(e.contains("decrypted"), "{e}");
    let junk = put(&d, "junk.neo", &[0u8; 64]);
    let out = tool(&d, &["info", path(&junk)]);
    assert!(!out.status.success());
}
