//! `relift-pcfxdisc` as a subprocess over synthetic ROMs.

use std::path::{Path, PathBuf};
use std::process::{Output, Stdio};

use relift_pcfx_formats::synth::{self, Spec};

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
    relift_proc::command(env!("CARGO_BIN_EXE_relift-pcfxdisc"))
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
fn json_reports_the_boot_record() {
    let d = dir("pcfxdisc-json");
    let f = put(&d, "game.iso", &synth::track(&Spec::default()));
    let out = tool(&d, &["info", path(&f), "--json"]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let v: serde_json::Value = serde_json::from_slice(&out.stdout).expect("JSON output");
    assert_eq!(v["boot"]["title"], "SYNTH TEST");
    assert_eq!(v["boot"]["entry"], 0x8000);
    assert_eq!(v["tracks"][0]["kind"], "mode1");
}

#[test]
fn program_and_errors() {
    let d = dir("pcfxdisc-program");
    let spec = Spec::default();
    let f = put(&d, "game.iso", &synth::track(&spec));
    let out = tool(&d, &["program", path(&f), "prog.bin"]);
    assert!(out.status.success());
    let p = std::fs::read(d.join("prog.bin")).expect("written");
    assert_eq!(&p[..spec.program.len()], &spec.program[..]);
    let out = tool(&d, &["info", path(&f)]);
    assert!(String::from_utf8_lossy(&out.stdout).contains("load $00008000"));
    let bad = put(&d, "bad.iso", &[0u8; 4096]);
    let out = tool(&d, &["info", path(&bad)]);
    assert!(!out.status.success());
    assert!(String::from_utf8_lossy(&out.stderr).contains("not a PC-FX disc"));
}
