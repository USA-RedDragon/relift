//! `relift-macppcrom` as a subprocess over synthetic files.

use std::path::{Path, PathBuf};
use std::process::{Output, Stdio};

use relift_macppc_formats::synth::{self, Library, Loader, Section};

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
    relift_proc::command(env!("CARGO_BIN_EXE_relift-macppcrom"))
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
    serde_json::from_slice(&out.stdout).expect("json")
}

fn pef() -> Vec<u8> {
    synth::pef(
        b"pwpc",
        &[Section::code(32), Section::data(vec![0; 16], 16)],
        Some(&Loader {
            main: Some((1, 0)),
            libraries: vec![Library {
                name: "InterfaceLib",
                options: 0,
                symbols: vec![(2, "NewPtr")],
            }],
            relocs: vec![(1, vec![0x0001, 0x6000])],
            exports: vec![("main", 2, 1, 0)],
            ..Loader::default()
        }),
    )
}

#[test]
fn json_reports_a_pef() {
    let d = dir("macppcrom-pef");
    let f = put(&d, "app", &pef());
    let v = json(&tool(&d, &["info", path(&f), "--json"]));
    assert_eq!(v["kind"], "pef");
    assert_eq!(v["architecture"], "pwpc");
    assert_eq!(v["sections"][0]["kind"], "code");
    assert_eq!(v["sections"][2]["kind"], "loader");
    assert_eq!(v["loader"]["main"]["section"], 1);
    assert_eq!(v["loader"]["libraries"][0]["name"], "InterfaceLib");
    assert_eq!(v["loader"]["imports"][0]["class"], "tvector");
    assert_eq!(v["loader"]["relocations"][0]["fixups"], 2);
    assert_eq!(v["loader"]["relocations"][0]["import_fixups"], 1);
    assert_eq!(v["loader"]["exports"][0]["name"], "main");
    assert_eq!(v["loader"]["hash_consistent"], true);
}

#[test]
fn text_reports_a_pef_from_stdin() {
    let d = dir("macppcrom-stdin");
    let f = put(&d, "app", &pef());
    let out = relift_proc::command(env!("CARGO_BIN_EXE_relift-macppcrom"))
        .args(["info", "-"])
        .stdin(std::fs::File::open(&f).expect("the fixture opens"))
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .output()
        .expect("the tool runs");
    assert!(out.status.success());
    let t = String::from_utf8_lossy(&out.stdout);
    assert!(t.contains("kind: pef"), "{t}");
    assert!(t.contains("import library: InterfaceLib"), "{t}");
    assert!(t.contains("export: main tvector"), "{t}");
}

#[test]
fn a_cfrg_resource_is_read_with_the_flag() {
    let d = dir("macppcrom-cfrg");
    let f = put(&d, "cfrg0", &synth::cfrg(&[(*b"pwpc", 1, 1, 0, 0, "Demo")]));
    let v = json(&tool(&d, &["info", "--cfrg", "--json", path(&f)]));
    assert_eq!(v["kind"], "cfrg");
    assert_eq!(v["members"][0]["name"], "Demo");
    assert_eq!(v["members"][0]["usage"], "application");
    assert_eq!(v["members"][0]["where"], "data-fork");
}

#[test]
fn an_old_world_rom_reports_its_checksum() {
    let d = dir("macppcrom-old");
    let f = put(&d, "rom", &synth::oldworld(0x10_0000, Some(0xC_0000)));
    let v = json(&tool(&d, &["info", "--json", path(&f)]));
    assert_eq!(v["kind"], "oldworld-rom");
    assert_eq!(v["version"], "0x077d");
    assert_eq!(v["checksum_ok"], true);
    assert_eq!(v["size_ok"], false);
    assert_eq!(v["configinfo"][0]["offset"], 0xC_0000);
    let t = String::from_utf8_lossy(&tool(&d, &["info", path(&f)]).stdout).to_string();
    assert!(t.contains("checksum: stored"), "{t}");
    assert!(t.contains("never ships"), "{t}");
}

#[test]
fn a_new_world_rom_lists_its_parcels() {
    let d = dir("macppcrom-new");
    let blob = synth::parcels(&[(
        *b"rom ",
        0,
        "",
        "",
        vec![(*b"rom ", 4, true, "", vec![1u8; 64])],
    )]);
    let f = put(&d, "Mac OS ROM", &synth::newworld(&blob, false));
    let v = json(&tool(&d, &["info", "--json", path(&f)]));
    assert_eq!(v["kind"], "newworld-rom");
    assert_eq!(v["payload"]["kind"], "parcels");
    assert_eq!(v["parcels"][0]["type"], "rom ");
    assert_eq!(v["parcels"][0]["children"][0]["lzss"], true);
    assert_eq!(v["parcels"][0]["children"][0]["checksum_ok"], true);
}

#[test]
fn an_unknown_file_fails_with_one_line() {
    let d = dir("macppcrom-bad");
    let f = put(&d, "x", &[1, 2, 3]);
    let out = tool(&d, &["info", path(&f)]);
    assert!(!out.status.success());
    let e = String::from_utf8_lossy(&out.stderr);
    assert!(e.contains("unsupported"), "{e}");
    assert_eq!(e.lines().count(), 1);
}

fn hfs_image() -> Vec<u8> {
    use relift_macppc_formats::synth::hfsplus::{Image, Item, pattern};
    let mut img = Image::new("Tool Volume");
    img.journal = true;
    img.root = vec![
        Item::file("Hello", b"hello\n"),
        Item::folder(
            "Apps",
            vec![Item::forks("Tool", pattern(900, 2), b"RSRC".to_vec(), 1)],
        ),
        Item::link("alias", 200),
    ];
    img.inodes = vec![(200, b"linked\n".to_vec())];
    img.bytes()
}

#[test]
fn hfsplus_info_json() {
    let d = dir("macppcrom-hfs-info");
    let f = put(&d, "vol.img", &hfs_image());
    let v = json(&tool(&d, &["hfsplus", "info", "--json", path(&f)]));
    assert_eq!(v["kind"], "hfsplus");
    assert_eq!(v["name"], "Tool Volume");
    assert_eq!(v["name_order"], "case-folding");
    assert_eq!(v["journal"]["replayed"], false);
    assert_eq!(v["journal"]["header"]["empty"], true);
    assert_eq!(v["catalog"]["node_size"], 512);
    assert!(v["hard_links_folder"].is_u64());
    let text = tool(&d, &["hfsplus", "info", path(&f)]);
    assert!(text.status.success());
    let s = String::from_utf8_lossy(&text.stdout);
    assert!(s.contains("journal:"), "{s}");
    assert!(s.contains("not replayed"), "{s}");
}

#[test]
fn hfsplus_ls_and_cat() {
    let d = dir("macppcrom-hfs-ls");
    let f = put(&d, "vol.img", &hfs_image());
    let v = json(&tool(&d, &["hfsplus", "ls", "/", "--json", path(&f)]));
    let names: Vec<&str> = v["entries"]
        .as_array()
        .expect("entries")
        .iter()
        .map(|e| e["name"].as_str().expect("name"))
        .collect();
    assert_eq!(names, ["alias", "Apps", "Hello"]);
    assert_eq!(v["entries"][0]["kind"], "link");
    assert_eq!(v["entries"][0]["data_size"], 7);
    let v = json(&tool(
        &d,
        &["hfsplus", "ls", "/apps/tool", "--json", path(&f)],
    ));
    assert_eq!(v["entries"][0]["data_size"], 900);
    assert_eq!(v["entries"][0]["rsrc_size"], 4);
    let out = tool(&d, &["hfsplus", "cat", "/Hello", path(&f)]);
    assert!(out.status.success());
    assert_eq!(out.stdout, b"hello\n");
    let out = tool(&d, &["hfsplus", "cat", "/alias", path(&f)]);
    assert_eq!(out.stdout, b"linked\n");
    let out = tool(&d, &["hfsplus", "cat", "--rsrc", "/Apps/Tool", path(&f)]);
    assert_eq!(out.stdout, b"RSRC");
    let out = tool(&d, &["hfsplus", "cat", "/Apps/Tool", path(&f)]);
    assert_eq!(out.stdout.len(), 900);
}

#[test]
fn hfsplus_errors_are_one_line() {
    let d = dir("macppcrom-hfs-err");
    let f = put(&d, "vol.img", &hfs_image());
    let out = tool(&d, &["hfsplus", "cat", "/missing", path(&f)]);
    assert!(!out.status.success());
    let err = String::from_utf8_lossy(&out.stderr);
    assert!(err.contains("not found"), "{err}");
    assert_eq!(err.trim_end().lines().count(), 1);
    let g = put(&d, "zero.img", &[0u8; 4096]);
    let out = tool(&d, &["hfsplus", "info", path(&g)]);
    assert!(!out.status.success());
    assert!(String::from_utf8_lossy(&out.stderr).contains("unsupported"));
}
