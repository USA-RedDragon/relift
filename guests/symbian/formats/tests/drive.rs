//! Drive trees: a synthetic tree written to a scratch folder, read back with
//! case-insensitive lookups, and the summaries of each reader.

use relift_symbian_formats::drive::{Drive, DriveError, FileKind};
use relift_symbian_formats::e32::E32Builder;
use relift_symbian_formats::report;
use relift_symbian_formats::sis::{BuildFile, BuildLine, Sis, SisBuilder};
use std::path::{Path, PathBuf};

fn scratch(name: &str) -> PathBuf {
    let base = std::env::var_os("TMPDIR").map_or_else(std::env::temp_dir, PathBuf::from);
    let dir = base.join(format!(
        "relift-symbian-drive-{}-{name}",
        std::process::id()
    ));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).expect("scratch");
    dir
}

fn app(uid: u32) -> Vec<u8> {
    let mut b = E32Builder::new([0x1000_0079, 0x1000_39CE, uid]);
    b.text = vec![0; 32];
    b.flags = 1;
    b.imports = vec![("EUSER".to_string(), vec![1])];
    b.build()
}

fn write(root: &Path, rel: &str, bytes: &[u8]) {
    let p = root.join(rel);
    std::fs::create_dir_all(p.parent().expect("parent")).expect("mkdir");
    relift_cache::write_if_changed(&p, bytes).expect("write");
}

#[test]
fn apps_are_found_by_uid_and_paths_ignore_case() {
    let root = scratch("ok");
    write(&root, "System/Apps/Demo/DEMO.APP", &app(0x1000_0F01));
    write(&root, "System/Apps/Demo/demo.rsc", b"rsc");
    write(&root, "System/Apps/Demo/demo.r01", b"rsc");
    write(&root, "System/Apps/Demo/Demo.aif", b"aif");
    write(&root, "System/Apps/Demo/demo.mbm", b"mbm");
    write(&root, "System/Apps/Demo/level1.dat", b"dat");
    write(&root, "System/Apps/other/other.app", &app(0x1000_0F02));
    let drive = Drive::open(&root).expect("opens");
    assert_eq!(drive.apps.len(), 2);
    let demo = drive.app(0x1000_0F01).expect("demo");
    assert_eq!(demo.name, "Demo");
    let kinds: Vec<_> = demo
        .files
        .iter()
        .map(|f| (f.name.as_str(), f.kind))
        .collect();
    assert_eq!(
        kinds,
        vec![
            ("Demo.aif", FileKind::Aif),
            ("demo.mbm", FileKind::Bitmaps),
            ("demo.r01", FileKind::Resource),
            ("demo.rsc", FileKind::Resource),
            ("level1.dat", FileKind::Other),
        ]
    );
    assert_eq!(drive.app(0x1000_0F02).expect("other").name, "other");
    assert!(drive.app(0x1234).is_none());
    let p = drive
        .resolve("!:\\SYSTEM\\apps\\demo\\Demo.Rsc")
        .expect("reads")
        .expect("found");
    assert_eq!(std::fs::read(p).expect("read"), b"rsc");
    assert!(
        drive
            .resolve("e:\\system\\apps\\demo\\none.rsc")
            .expect("reads")
            .is_none()
    );
    assert!(drive.resolve("\\system\\..\\x").expect("reads").is_none());
    assert!(
        drive
            .resolve("\\system\\apps\\demo\\demo.rsc\\x")
            .expect("reads")
            .is_none()
    );
    let text = report::drive_text(&drive);
    assert!(text.contains("Demo 0x10000f01 (5 files)"), "{text}");
    let json = report::drive_json(&drive);
    assert!(
        json.starts_with("{\"format\":\"drive\",\"apps\":[{\"name\":\"Demo\",\"uid\":268439297")
    );
    std::fs::remove_dir_all(&root).expect("cleanup");
}

#[test]
fn a_tree_without_apps_is_named() {
    let root = scratch("empty");
    assert!(matches!(Drive::open(&root), Err(DriveError::NoApps { .. })));
    std::fs::remove_dir_all(&root).expect("cleanup");
}

#[test]
fn a_folder_without_its_image_is_named() {
    let root = scratch("noimage");
    write(&root, "system/apps/demo/demo.rsc", b"rsc");
    assert!(matches!(
        Drive::open(&root),
        Err(DriveError::NoImage { .. })
    ));
    std::fs::remove_dir_all(&root).expect("cleanup");
}

#[test]
fn a_malformed_or_foreign_image_is_named() {
    let root = scratch("bad");
    write(&root, "system/apps/demo/demo.app", b"not an image");
    assert!(matches!(Drive::open(&root), Err(DriveError::Image { .. })));
    let mut b = E32Builder::new([0x1000_007A, 0, 0]);
    b.text = vec![0; 8];
    write(&root, "system/apps/demo/demo.app", &b.build());
    assert!(matches!(Drive::open(&root), Err(DriveError::NotApp { .. })));
    std::fs::remove_dir_all(&root).expect("cleanup");
}

#[test]
fn the_summaries_name_the_fields() {
    let img = relift_symbian_formats::e32::E32Image::parse(&app(0x1000_0F01)).expect("parses");
    let text = report::e32_text(&img);
    assert!(text.contains("E32 image: app 0x10000f01"), "{text}");
    assert!(text.contains("  EUSER: 1"), "{text}");
    let json = report::e32_json(&img);
    assert!(
        json.contains("\"imports\":[{\"dll\":\"EUSER\",\"ordinals\":[1]}]"),
        "{json}"
    );

    let mut s = SisBuilder::new(0x1000_0F01);
    s.component_names = vec!["Quote \"x\"".to_string()];
    s.lines = vec![BuildLine::File(BuildFile::standard(
        "!:\\system\\apps\\demo\\demo.app",
        &app(0x1000_0F01),
    ))];
    let sis = Sis::parse(&s.build()).expect("parses");
    let text = report::sis_text(&sis);
    assert!(
        text.contains("file Standard !:\\system\\apps\\demo\\demo.app (1 versions)"),
        "{text}"
    );
    let json = report::sis_json(&sis);
    assert!(json.contains("\"names\":[\"Quote \\\"x\\\"\"]"), "{json}");
    assert!(json.contains("\"compressed\":true"), "{json}");
}
