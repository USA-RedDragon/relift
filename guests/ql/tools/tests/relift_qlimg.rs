//! `relift-qlimg` as a subprocess over synthetic images.

use std::path::{Path, PathBuf};
use std::process::{Output, Stdio};

use relift_ql_formats::FileType;
use relift_ql_formats::header::with_xtcc;
use relift_ql_formats::synth::{self, Density, File};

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
    relift_proc::command(env!("CARGO_BIN_EXE_relift-qlimg"))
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

fn code() -> Vec<u8> {
    (0..2000u32).map(|i| (i * 13) as u8).collect()
}

fn medium() -> Vec<u8> {
    let c = code();
    synth::mdv(
        "TOOLS",
        42,
        &[
            File {
                name: "boot",
                kind: FileType::Data,
                data_space: 0,
                data: b"10 EXEC mdv1_game\n",
            },
            File {
                name: "game",
                kind: FileType::Exec,
                data_space: 0x3000,
                data: &c,
            },
        ],
    )
}

#[test]
fn info_describes_a_microdrive() {
    let d = dir("info_mdv");
    let p = put(&d, "t.mdv", &medium());
    let text = ok(&tool(&d, &["info", path(&p)]));
    assert!(text.contains("microdrive \"TOOLS\""), "{text}");
    assert!(text.contains("game"), "{text}");
    let v: serde_json::Value =
        serde_json::from_str(&ok(&tool(&d, &["info", "--json", path(&p)]))).expect("json");
    assert_eq!(v["kind"], "mdv");
    assert_eq!(v["files"][1]["name"], "game");
    assert_eq!(v["files"][1]["type"], "exec");
    assert_eq!(v["files"][1]["data_space"], 0x3000);
    assert_eq!(v["files"][1]["length"], 2000);
}

#[test]
fn extract_adds_the_xtcc_trailer_to_a_job() {
    let d = dir("extract");
    let p = put(&d, "t.mdv", &medium());
    let out = d.join("game");
    ok(&tool(&d, &["extract", path(&p), "GAME", path(&out)]));
    let got = std::fs::read(&out).expect("written");
    assert_eq!(got, with_xtcc(&code(), 0x3000));
    let raw = d.join("game.raw");
    ok(&tool(
        &d,
        &["extract", "--raw", path(&p), "game", path(&raw)],
    ));
    assert_eq!(std::fs::read(&raw).expect("written"), code());
    let bad = tool(&d, &["extract", path(&p), "none", path(&raw)]);
    assert!(!bad.status.success());
    assert!(String::from_utf8_lossy(&bad.stderr).contains("not found"));
}

#[test]
fn build_then_files_round_trips_on_every_medium() {
    let d = dir("build");
    let job = put(&d, "prog", &with_xtcc(&code(), 0x800));
    let data = put(&d, "notes", b"plain data");
    for (medium, file) in [("mdv", "o.mdv"), ("dd", "o.img"), ("hd", "o2.img")] {
        let out = d.join(file);
        ok(&tool(
            &d,
            &[
                "build",
                "--medium",
                medium,
                "--name",
                "BUILT",
                path(&out),
                path(&job),
                path(&data),
            ],
        ));
        let list = ok(&tool(&d, &["files", path(&out)]));
        let lines: Vec<&str> = list.lines().collect();
        assert_eq!(lines.len(), 2, "{list}");
        assert!(lines[0].starts_with("prog"), "{list}");
        assert!(lines[0].contains("exec"), "{list}");
        assert!(lines[0].ends_with("00000800"), "{list}");
        assert!(lines[1].starts_with("notes"), "{list}");
        let back = d.join(format!("{medium}.prog"));
        ok(&tool(&d, &["extract", path(&out), "prog", path(&back)]));
        assert_eq!(
            std::fs::read(&back).expect("written"),
            with_xtcc(&code(), 0x800)
        );
    }
}

#[test]
fn info_reads_floppies_roms_and_jobs() {
    let d = dir("kinds");
    let f = put(
        &d,
        "f.img",
        &synth::floppy(Density::Double, "FLOPPY", 1, &[]),
    );
    let v: serde_json::Value =
        serde_json::from_str(&ok(&tool(&d, &["info", "--json", path(&f)]))).expect("json");
    assert_eq!(v["kind"], "QL5A");
    assert_eq!(v["cylinders"], 80);
    let r = put(
        &d,
        "ext.rom",
        &synth::rom("EXT", 0x4000, &[("DOIT", 0x100)], &[]),
    );
    let text = ok(&tool(&d, &["info", path(&r)]));
    assert!(text.contains("PROC DOIT 0x0100"), "{text}");
    let j = put(&d, "job.bin", &synth::job("Worker", &[0x4e, 0x75]));
    let text = ok(&tool(&d, &["info", path(&j)]));
    assert!(text.contains("job \"Worker\""), "{text}");
}

#[test]
fn malformed_input_fails_with_one_line() {
    let d = dir("bad");
    let p = put(&d, "bad.mdv", &[0u8; 100]);
    let out = tool(&d, &["info", path(&p)]);
    assert!(!out.status.success());
    let err = String::from_utf8_lossy(&out.stderr);
    assert_eq!(err.lines().count(), 1, "{err}");
    assert!(err.contains("malformed"), "{err}");
}
