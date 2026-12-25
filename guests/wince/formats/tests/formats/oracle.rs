use crate::common::*;
use cab::CompressionType;
use relift_wince_formats::cab::Archive;
use relift_wince_formats::pe::{Image, ImportRef};
use std::path::PathBuf;

fn enabled() -> bool {
    std::env::var("RELIFT_WINCE_ORACLE").is_ok_and(|v| v == "1")
}

fn work(name: &str) -> PathBuf {
    let d = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join(name);
    let _ = std::fs::remove_dir_all(&d);
    std::fs::create_dir_all(&d).unwrap();
    d
}

fn run(program: &str, args: &[&str], cwd: Option<&std::path::Path>) -> String {
    let mut c = relift_proc::command(program);
    c.args(args);
    if let Some(d) = cwd {
        c.current_dir(d);
    }
    let out = c.output().unwrap_or_else(|e| panic!("{program}: {e}"));
    assert!(
        out.status.success(),
        "{program} failed: {}",
        String::from_utf8_lossy(&out.stderr)
    );
    String::from_utf8_lossy(&out.stdout).into_owned()
}

fn field(text: &str, key: &str) -> String {
    text.lines()
        .find_map(|l| {
            let l = l.trim();
            l.strip_prefix(key)
                .and_then(|r| r.strip_prefix(':'))
                .map(|r| r.trim().to_string())
        })
        .unwrap_or_else(|| panic!("no {key} in llvm-readobj output:\n{text}"))
}

fn hex(s: &str) -> u64 {
    let t = s.split_whitespace().next().unwrap_or("");
    match t.strip_prefix("0x") {
        Some(h) => u64::from_str_radix(h, 16).unwrap(),
        None => t.parse().unwrap(),
    }
}

#[test]
fn pe_fields_agree_with_llvm_readobj() {
    if !enabled() {
        return;
    }
    let dir = work("wince-oracle-pe");
    for spec in [
        sample(),
        Spec {
            machine: 0x1A6,
            version: (5, 1),
            dll: true,
            ..sample()
        },
        Spec {
            machine: 0x166,
            ..Spec::default()
        },
    ] {
        let bytes = build_pe(&spec);
        let path = dir.join("t.exe");
        relift_cache::write_if_changed(&path, &bytes).unwrap();
        let img = Image::parse(&bytes).unwrap();
        let text = run(
            "llvm-readobj",
            &[
                "--file-headers",
                "--sections",
                "--coff-imports",
                "--coff-exports",
                "--coff-basereloc",
                path.to_str().unwrap(),
            ],
            None,
        );
        assert_eq!(hex(&field(&text, "ImageBase")), u64::from(img.image_base));
        assert_eq!(
            hex(&field(&text, "AddressOfEntryPoint")),
            u64::from(img.entry)
        );
        assert_eq!(
            hex(&field(&text, "SizeOfImage")),
            u64::from(img.size_of_image)
        );
        assert_eq!(
            hex(&field(&text, "MajorSubsystemVersion")),
            u64::from(img.subsystem_version.0)
        );
        assert_eq!(
            hex(&field(&text, "MinorSubsystemVersion")),
            u64::from(img.subsystem_version.1)
        );
        assert_eq!(
            hex(&field(&text, "SectionAlignment")),
            u64::from(img.section_alignment)
        );
        assert_eq!(
            hex(&field(&text, "FileAlignment")),
            u64::from(img.file_alignment)
        );
        let machine = field(&text, "Machine");
        assert!(
            machine
                .to_lowercase()
                .contains(&format!("{:#x}", img.cpu.machine())),
            "{machine}"
        );
        assert_eq!(field(&text, "SectionCount"), img.sections.len().to_string());
        for s in &img.sections {
            assert!(text.contains(&format!("Name: {} (", s.name)), "{}", s.name);
            let at = text.find(&format!("Name: {} (", s.name)).unwrap();
            let block = &text[at..];
            assert_eq!(
                hex(&field(block, "VirtualAddress")),
                u64::from(s.virtual_address)
            );
            assert_eq!(hex(&field(block, "VirtualSize")), u64::from(s.virtual_size));
            assert_eq!(hex(&field(block, "RawDataSize")), u64::from(s.raw_size));
            assert_eq!(
                hex(&field(block, "PointerToRawData")),
                u64::from(s.raw_offset)
            );
        }
        for dll in &img.imports {
            assert!(
                text.contains(&format!("Name: {}", dll.name)),
                "{}",
                dll.name
            );
            for e in &dll.entries {
                match e {
                    ImportRef::Name { name, .. } => {
                        assert!(text.contains(&format!("Symbol: {name}")), "{name}")
                    }
                    ImportRef::Ordinal(o) => {
                        assert!(text.contains(&format!("Symbol:  ({o})")), "ordinal {o}")
                    }
                }
            }
        }
        if let Some(ex) = &img.exports {
            for e in &ex.entries {
                if let Some(n) = &e.name {
                    assert!(text.contains(&format!("Name: {n}")), "{n}");
                }
                assert!(text.contains(&format!("Ordinal: {}", e.ordinal)));
                if let Some(rva) = e.rva {
                    assert!(text.contains(&format!("RVA: {rva:#x}")), "{rva:#x}");
                }
            }
        }
        let total: usize = img.relocs.iter().map(|b| b.entries.len()).sum();
        if total > 0 {
            assert!(text.contains("BaseReloc"), "{text}");
        }
    }
}

#[test]
fn cab_extraction_agrees_with_gcab() {
    if !enabled() {
        return;
    }
    let dir = work("wince-oracle-cab");
    let payloads: Vec<(&str, Vec<u8>)> = vec![
        ("0Game.001", (0..3000u32).map(|i| (i * 31) as u8).collect()),
        ("SETUP~1.000", build_setup(&bin_setup())),
        ("00Data.002", vec![7; 70_000]),
    ];
    for ctype in [CompressionType::None, CompressionType::MsZip] {
        let bytes = cab_with(&[(ctype, payloads.clone())]);
        let cab_path = dir.join("t.cab");
        relift_cache::write_if_changed(&cab_path, &bytes).unwrap();
        let out = dir.join("out");
        let _ = std::fs::remove_dir_all(&out);
        std::fs::create_dir_all(&out).unwrap();
        run(
            "gcab",
            &[
                "-x",
                "-C",
                out.to_str().unwrap(),
                cab_path.to_str().unwrap(),
            ],
            None,
        );
        let mut ours = Archive::open(&bytes).unwrap();
        for (name, data) in &payloads {
            assert_eq!(&ours.extract(name).unwrap(), data, "{name}");
            assert_eq!(&std::fs::read(out.join(name)).unwrap(), data, "gcab {name}");
        }
    }
}

fn res_records(res: &[u8]) -> Vec<(u16, u16, Vec<u8>)> {
    let mut out = Vec::new();
    let mut at = 0usize;
    while at + 8 <= res.len() {
        let size = u32::from_le_bytes(res[at..at + 4].try_into().unwrap()) as usize;
        let header = u32::from_le_bytes(res[at + 4..at + 8].try_into().unwrap()) as usize;
        let ids = &res[at + 8..at + header];
        let kind = u16::from_le_bytes([ids[2], ids[3]]);
        let name = u16::from_le_bytes([ids[6], ids[7]]);
        let data = res[at + header..at + header + size].to_vec();
        if kind != 0 {
            out.push((kind, name, data));
        }
        at += (header + size).div_ceil(4) * 4;
    }
    out
}

const RC: &str = "STRINGTABLE\nBEGIN\n  17 \"alpha\"\n  18 \"beta\"\nEND\n100 MENU\nBEGIN\n  POPUP \"File\"\n  BEGIN\n    MENUITEM \"Open\", 200\n    MENUITEM SEPARATOR\n    MENUITEM \"Exit\", 201\n  END\nEND\n101 DIALOG 10, 20, 100, 50\nCAPTION \"Hi\"\nFONT 8, \"Tahoma\"\nBEGIN\n  DEFPUSHBUTTON \"OK\", 1, 4, 5, 30, 12\nEND\n102 ACCELERATORS\nBEGIN\n  \"A\", 300, VIRTKEY, CONTROL\nEND\n";

#[test]
fn llvm_rc_records_decode_back_to_the_rc_input() {
    if !enabled() {
        return;
    }
    let dir = work("wince-oracle-rc");
    relift_cache::write_if_changed(&dir.join("a.rc"), RC.as_bytes()).unwrap();
    run(
        "llvm-rc",
        &["-no-preprocess", "-FO", "out.res", "a.rc"],
        Some(&dir),
    );
    let res = std::fs::read(dir.join("out.res")).unwrap();
    let recs = res_records(&res);
    let get = |kind: u16, name: u16| {
        recs.iter()
            .find(|(k, n, _)| *k == kind && *n == name)
            .map(|(_, _, d)| d.clone())
            .unwrap_or_else(|| panic!("no record {kind}/{name}"))
    };
    let s = relift_wince_formats::res::strings::parse_block(2, &get(6, 2)).unwrap();
    let got: Vec<(u32, &str)> = s.iter().map(|e| (e.id, e.text.as_str())).collect();
    assert_eq!(got, [(17, "alpha"), (18, "beta")]);
    let m = relift_wince_formats::res::menu::parse(&get(4, 100)).unwrap();
    let file = m.items[0].popup.as_ref().unwrap();
    assert_eq!(m.items[0].text, "File");
    assert_eq!(
        file.iter()
            .map(|i| (i.id, i.text.as_str()))
            .collect::<Vec<_>>(),
        [(200, "Open"), (0, ""), (201, "Exit")]
    );
    let d = relift_wince_formats::res::dialog::parse(&get(5, 101)).unwrap();
    assert_eq!(d.title, "Hi");
    assert_eq!((d.x, d.y, d.cx, d.cy), (10, 20, 100, 50));
    assert_eq!(d.font.unwrap().face, "Tahoma");
    assert_eq!(d.items[0].id, 1);
    assert_eq!(
        d.items[0].title,
        relift_wince_formats::res::Ref::Name("OK".into())
    );
    assert_eq!((d.items[0].x, d.items[0].cx), (4, 30));
    let a = relift_wince_formats::res::accel::parse(&get(9, 102)).unwrap();
    assert_eq!((a[0].key, a[0].command), (u16::from(b'A'), 300));
    assert_eq!(
        a[0].flags,
        relift_wince_formats::res::accel::FVIRTKEY | relift_wince_formats::res::accel::FCONTROL
    );
}

#[test]
fn resource_tree_agrees_with_llvm_readobj() {
    if !enabled() {
        return;
    }
    let dir = work("wince-oracle-rsrc");
    let spec = Spec {
        resources: vec![
            (ResKey::Typed(6, 3), res_strings(&["a"])),
            (ResKey::Typed(4, 7), res_menu()),
            (ResKey::Typed(5, 101), res_dialog()),
            (ResKey::Named("SHMENUBAR", 5), res_menubar()),
        ],
        ..Spec::default()
    };
    let bytes = build_pe(&spec);
    let path = dir.join("t.exe");
    relift_cache::write_if_changed(&path, &bytes).unwrap();
    let img = Image::parse(&bytes).unwrap();
    let text = run(
        "llvm-readobj",
        &["--coff-resources", path.to_str().unwrap()],
        None,
    );
    assert_eq!(img.resources.len(), 4);
    for r in &img.resources {
        let needle = format!("{:#x}", r.size);
        assert!(
            text.contains(&format!("Size: {}", r.size)) || text.contains(&needle),
            "size {} missing from:\n{text}",
            r.size
        );
    }
    assert!(text.contains("SHMENUBAR"), "{text}");
}
