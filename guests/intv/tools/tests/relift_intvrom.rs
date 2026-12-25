//! `relift-intvrom` as a subprocess over synthetic images.

use std::path::{Path, PathBuf};
use std::process::{Output, Stdio};

use relift_intv_formats::synth;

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
    relift_proc::command(env!("CARGO_BIN_EXE_relift-intvrom"))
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
fn bin_picks_up_the_cfg_beside_it() {
    let d = dir("intv-cfg");
    let f = put(&d, "g.bin", &synth::bin(&synth::decles(0x1000, 1)));
    put(
        &d,
        "g.cfg",
        b"[mapping]\n$0000 - $0FFF = $6000\n[memattr]\n$D000 - $D7FF = RAM 8\n[vars]\nvoice = 1\n",
    );
    let out = tool(&d, &["info", path(&f), "--json"]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let v: serde_json::Value = serde_json::from_slice(&out.stdout).expect("JSON output");
    assert_eq!(v["format"], "bin+cfg");
    assert_eq!(v["readable"][0], "$6000-$6FFF");
    assert_eq!(v["writable"][0]["width"], 8);
    assert_eq!(v["features"]["voice"], "enhanced");
    let t = String::from_utf8_lossy(&tool(&d, &["info", path(&f), "--no-cfg"]).stdout).into_owned();
    assert!(t.contains("format: bin (8192 bytes)"), "{t}");
    assert!(t.contains("rom: $5000-$5FFF"), "{t}");
}

#[test]
fn rom_text_lists_ram_and_bankswitching() {
    let d = dir("intv-rom");
    let mut access = [0u8; 16];
    access[5] = 0x11;
    access[0xD] = 0x33;
    access[0xE] = 0x88;
    let w = synth::decles(0x1000, 2);
    let f = put(
        &d,
        "g.rom",
        &synth::rom(
            0xA8,
            &[(0x50, &w)],
            &access,
            &synth::fine_open(),
            &[(1, b"Synthetic")],
        ),
    );
    let t = String::from_utf8_lossy(&tool(&d, &["info", path(&f)]).stdout).into_owned();
    assert!(t.contains("format: rom"), "{t}");
    assert!(t.contains("title: Synthetic"), "{t}");
    assert!(t.contains("ram: $D000-$DFFF (16-bit)"), "{t}");
    assert!(t.contains("bankswitched: $E000-$EFFF"), "{t}");
}

#[test]
fn bad_input_is_one_line_on_stderr() {
    let d = dir("intv-bad");
    let f = put(&d, "e.bin", &[]);
    let out = tool(&d, &["info", path(&f)]);
    assert_eq!(out.status.code(), Some(1));
    assert!(String::from_utf8_lossy(&out.stderr).contains("malformed"));
}
