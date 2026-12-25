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
