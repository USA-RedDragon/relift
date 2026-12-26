//! `relift-x68k` as a subprocess over synthetic images.

use std::path::{Path, PathBuf};
use std::process::{Output, Stdio};

use relift_x68k_formats::synth::{self, FsSpec, dir, file, human_part};

fn scratch(name: &str) -> PathBuf {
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
    relift_proc::command(env!("CARGO_BIN_EXE_relift-x68k"))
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

fn tree() -> Vec<synth::Node> {
    vec![
        file("HUMAN.SYS", &[1u8; 3000]),
        file("A_LONG_FILE_NAME.TXT", b"long name data"),
        file(
            "RUN.X",
            &synth::hu(&[0x4E, 0x71, 0, 0, 0, 0, 0, 0], &[], 8, &[4], 0, &[]),
        ),
        dir("SUB", vec![file("INNER.TXT", b"inside")]),
    ]
}

fn text(o: &Output) -> String {
    String::from_utf8_lossy(&o.stdout).into_owned()
}

#[test]
fn info_floppy_text_and_json() {
    let d = scratch("x68k-info");
    let f = put(&d, "a.xdf", &synth::xdf(&tree()));
    let out = tool(&d, &["info", path(&f)]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let t = text(&out);
    assert!(t.contains("container: raw"), "{t}");
    assert!(t.contains("media: 2HD"), "{t}");
    assert!(t.contains("geometry.cylinders: 77"), "{t}");
    assert!(t.contains("volume.fat: FAT12"), "{t}");
    assert!(t.contains("boot.load_address: 8192"), "{t}");
    let out = tool(&d, &["info", path(&f), "--json"]);
    let v: serde_json::Value = serde_json::from_slice(&out.stdout).expect("JSON output");
    assert_eq!(v["format"], "floppy");
    assert_eq!(v["volume"]["bytes_per_sector"], 1024);
    assert_eq!(v["volume"]["dialect"], "human68k");
}

#[test]
fn info_dim_d88_hds_rom_and_x() {
    let d = scratch("x68k-info-all");
    let raw = synth::xdf(&tree());
    let dim = put(&d, "a.dim", &synth::dim_from_xdf(&raw, &[]));
    let t = text(&tool(&d, &["info", path(&dim)]));
    assert!(t.contains("container: dim"), "{t}");
    let d88 = put(&d, "a.d88", &synth::d88_from_xdf(&raw, "LBL"));
    let t = text(&tool(&d, &["info", path(&d88)]));
    assert!(
        t.contains("container: d88") && t.contains("label: LBL"),
        "{t}"
    );
    let fs = synth::human68k(&FsSpec::hard(), &tree());
    let hds = put(&d, "a.hds", &synth::hds(&[human_part(fs)]));
    let t = text(&tool(&d, &["info", path(&hds)]));
    assert!(t.contains("partitions[0].name: Human68k"), "{t}");
    assert!(t.contains("volume.fat: FAT16"), "{t}");
    let rom = put(&d, "ipl.rom", &vec![0u8; 128 * 1024]);
    let t = text(&tool(&d, &["info", path(&rom)]));
    assert!(t.contains("role: ipl"), "{t}");
    let x = put(
        &d,
        "r.x",
        &synth::hu(&[0x4E, 0x71, 0, 0, 0, 0, 0, 0], &[], 8, &[4], 0, &[]),
    );
    let t = text(&tool(&d, &["info", path(&x)]));
    assert!(t.contains("exe.relocations: 1"), "{t}");
}

#[test]
fn ls_cat_over_floppy_and_hard_disk() {
    let d = scratch("x68k-ls");
    let f = put(&d, "a.xdf", &synth::xdf(&tree()));
    let t = text(&tool(&d, &["ls", path(&f)]));
    assert!(
        t.contains("HUMAN.SYS") && t.contains("A_LONG_FILE_NAME.TXT"),
        "{t}"
    );
    assert!(t.contains("d 10") && t.contains("SUB"), "{t}");
    assert!(t.contains("2026-12-25 12:30:30"), "{t}");
    let t = text(&tool(&d, &["ls", path(&f), "SUB"]));
    assert!(t.contains("INNER.TXT"), "{t}");
    let out = tool(&d, &["cat", path(&f), "sub/inner.txt"]);
    assert_eq!(out.stdout, b"inside");
    let fs = synth::human68k(&FsSpec::hard(), &tree());
    let h = put(&d, "a.hds", &synth::hds(&[human_part(fs)]));
    assert_eq!(
        tool(&d, &["cat", path(&h), "SUB\\INNER.TXT"]).stdout,
        b"inside"
    );
    assert_eq!(
        tool(&d, &["cat", path(&h), "A_LONG_FILE_NAME.TXT"]).stdout,
        b"long name data"
    );
}

#[test]
fn sparse_images_only_need_tracks_for_the_requested_file() {
    let d = scratch("x68k-sparse");
    let raw = synth::xdf(&[file("SMALL.BIN", b"present"), file("LARGE.BIN", &[9; 8192])]);
    let skip: Vec<_> = (2..154).collect();
    let dim = synth::dim_from_xdf(&raw, &skip);
    let mut d88 = synth::d88_from_xdf(&raw, "SPARSE");
    d88.truncate(0x2B0 + 2 * 8 * (16 + 1024));
    let len = u32::try_from(d88.len()).unwrap();
    d88[0x1C..0x20].copy_from_slice(&len.to_le_bytes());
    d88[0x28..0x2B0].fill(0);
    for (name, bytes) in [("s.dim", dim), ("s.d88", d88)] {
        let image = put(&d, name, &bytes);
        let info = tool(&d, &["info", path(&image), "--json"]);
        let v: serde_json::Value = serde_json::from_slice(&info.stdout).expect("JSON output");
        assert_eq!(v["geometry"]["cylinders"], 77, "{name}");
        assert_eq!(v["volume"]["total_sectors"], 1232, "{name}");
        let listing = tool(&d, &["ls", path(&image)]);
        assert!(listing.status.success(), "{name}: {:?}", listing.stderr);
        assert!(text(&listing).contains("LARGE.BIN"), "{name}");
        let ok = tool(&d, &["cat", path(&image), "SMALL.BIN"]);
        assert!(ok.status.success(), "{name}: {:?}", ok.stderr);
        assert_eq!(ok.stdout, b"present", "{name}");
        let missing = tool(&d, &["cat", path(&image), "LARGE.BIN"]);
        assert_eq!(missing.status.code(), Some(1), "{name}");
        assert!(missing.stdout.is_empty(), "{name}");
        assert!(
            String::from_utf8_lossy(&missing.stderr).contains("logical sector 16"),
            "{name}: {:?}",
            missing.stderr
        );
    }
}

#[test]
fn x_prints_the_header() {
    let d = scratch("x68k-x");
    let x = put(
        &d,
        "r.x",
        &synth::hu(&[0x4E, 0x71, 0, 0, 0, 0, 0, 0], &[9; 4], 8, &[4], 0, &[]),
    );
    let t = text(&tool(&d, &["x", path(&x)]));
    assert!(
        t.contains("exe.text: 8") && t.contains("exe.data: 4"),
        "{t}"
    );
    assert!(
        t.contains("exe.bss: 8") && t.contains("exe.relocations: 1"),
        "{t}"
    );
    let out = tool(&d, &["x", path(&x), "--json"]);
    let v: serde_json::Value = serde_json::from_slice(&out.stdout).expect("JSON output");
    assert_eq!(v["relocations"], 1);
}

#[test]
fn bad_input_is_one_line_on_stderr() {
    let d = scratch("x68k-bad");
    let e = put(&d, "e.bin", &[]);
    let out = tool(&d, &["info", path(&e)]);
    assert_eq!(out.status.code(), Some(1));
    assert!(String::from_utf8_lossy(&out.stderr).contains("malformed"));
    let f = put(&d, "a.xdf", &synth::xdf(&tree()));
    let out = tool(&d, &["cat", path(&f), "NOPE.TXT"]);
    assert_eq!(out.status.code(), Some(1));
    assert!(String::from_utf8_lossy(&out.stderr).contains("not found"));
    let out = tool(&d, &["cat", path(&f), "SUB"]);
    assert_eq!(out.status.code(), Some(1));
    let junk = put(&d, "j.bin", &[1, 2, 3]);
    let out = tool(&d, &["info", path(&junk)]);
    assert_eq!(out.status.code(), Some(1));
    assert!(String::from_utf8_lossy(&out.stderr).contains("unsupported"));
    let bad = put(&d, "bad.x", &synth::hu_raw_reloc(&[0; 8], &[0, 0x20]));
    let out = tool(&d, &["x", path(&bad)]);
    assert_eq!(out.status.code(), Some(1));
    assert!(String::from_utf8_lossy(&out.stderr).contains("relocation"));
}
