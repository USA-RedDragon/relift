use relift_orbis_formats::elf::{self, ET_SCE_DYNAMIC, PROC_PARAM_MAGIC, r};
use relift_orbis_formats::nid::{self, NidName};
use relift_orbis_formats::synth::{self, BASE, ExportSpec, ImportSpec, Spec};
use relift_orbis_formats::{Container, Error, Layout, ParamJson, Sfo, SonyElf, container};

#[test]
fn dynamic_extent_is_checked_even_after_the_terminator() {
    let mut bytes = synth::build(&Spec::default());
    let elf = SonyElf::parse(&bytes).unwrap();
    let index = elf
        .segments
        .iter()
        .position(|s| s.kind == elf::PT_DYNAMIC)
        .unwrap();
    let size = 64 + index * 56 + 32;
    let past_end = bytes.len() as u64 - elf.segments[index].offset + 16;
    bytes[size..size + 8].copy_from_slice(&past_end.to_le_bytes());
    assert!(matches!(SonyElf::parse(&bytes), Err(Error::Range { .. })));
}

#[test]
fn a_hash_table_must_fit_the_load_segment() {
    let mut bytes = synth::build(&Spec {
        layout: Layout::Standard,
        ..Spec::default()
    });
    let elf = SonyElf::parse(&bytes).unwrap();
    let hash = elf
        .dynamic
        .as_ref()
        .unwrap()
        .entries
        .iter()
        .find(|e| e.0 == elf::dt::HASH)
        .unwrap()
        .1;
    let at = elf.file_offset(hash, 8).unwrap() as usize;
    bytes[at..at + 4].copy_from_slice(&u32::MAX.to_le_bytes());
    assert!(matches!(SonyElf::parse(&bytes), Err(Error::Range { .. })));
}

fn libc_kernel() -> Vec<ImportSpec> {
    vec![
        ImportSpec {
            library: "libkernel".into(),
            library_id: 1,
            module: "libkernel".into(),
            module_id: 1,
            funcs: vec!["sceKernelUsleep".into(), "__stack_chk_fail".into()],
        },
        ImportSpec {
            library: "libc".into(),
            library_id: 2,
            module: "libc".into(),
            module_id: 2,
            funcs: vec!["exit".into()],
        },
    ]
}

/// coverage-test: orbis/formats nid.hash nid.decode
#[test]
fn nids_match_the_published_names() {
    for (name, text) in [
        ("__stack_chk_fail", "Ou3iL1abvng"),
        ("__stack_chk_guard", "f7uOxY9mM1U"),
        ("sceKernelUsleep", "1jfXLRVzisc"),
        ("exit", "uMei1W9uyNo"),
    ] {
        assert_eq!(nid::encode(nid::nid(name)), text, "{name}");
        assert_eq!(nid::decode(text), Some(nid::nid(name)), "{name}");
    }
}

#[test]
fn nid_text_rejects_bad_forms() {
    assert_eq!(nid::decode("Ou3iL1abvn"), None);
    assert_eq!(nid::decode("Ou3iL1abvng0"), None);
    assert_eq!(nid::decode("Ou3iL1abvn*"), None);
    assert_eq!(nid::decode("Ou3iL1abvnh"), None);
    assert_eq!(NidName::parse("Ou3iL1abvng#B"), None);
    assert_eq!(NidName::parse("Ou3iL1abvng#B#B#B"), None);
    assert_eq!(NidName::parse("printf"), None);
}

#[test]
fn ids_round_trip_through_text() {
    for id in [0u16, 1, 2, 63, 64, 100, 4095, 4096, u16::MAX] {
        assert_eq!(nid::decode_id(&nid::encode_id(id)), Some(id), "{id}");
    }
    assert_eq!(nid::encode_id(0), "A");
    assert_eq!(nid::encode_id(1), "B");
    let n = NidName::parse("Ou3iL1abvng#B#C").unwrap();
    assert_eq!((n.library, n.module), (1, 2));
    assert_eq!(n.text(), "Ou3iL1abvng#B#C");
}

fn check_imports(layout: Layout, ps5_tags: bool) {
    let file = synth::build(&Spec {
        layout,
        imports: libc_kernel(),
        ps5_tags,
        ..Spec::default()
    });
    let e = SonyElf::parse(&file).expect("synthetic ELF");
    assert!(e.is_sony_type());
    assert!(!e.is_module());
    assert_eq!(e.entry, BASE);
    let d = e.dynamic.as_ref().expect("dynamic");
    assert_eq!(d.layout, Some(layout));
    assert_eq!(d.module.as_ref().unwrap().name, "synthetic");
    let mods: Vec<_> = d
        .needed_modules
        .iter()
        .map(|m| (m.name.as_str(), m.id))
        .collect();
    assert_eq!(mods, [("libkernel", 1), ("libc", 2)]);
    let libs: Vec<_> = d
        .import_libs
        .iter()
        .map(|l| (l.name.as_str(), l.id, l.attr))
        .collect();
    assert_eq!(libs, [("libkernel", 1, Some(9)), ("libc", 2, Some(9))]);
    let imports: Vec<_> = d
        .imports()
        .iter()
        .map(|b| (b.nid.nid, b.library.unwrap(), b.module.unwrap()))
        .collect();
    assert_eq!(
        imports,
        [
            (nid::nid("sceKernelUsleep"), "libkernel", "libkernel"),
            (nid::nid("__stack_chk_fail"), "libkernel", "libkernel"),
            (nid::nid("exit"), "libc", "libc"),
        ]
    );
    assert_eq!(d.jmprel.len(), 3);
    assert!(d.jmprel.iter().all(|r| r.kind == r::JUMP_SLOT));
    assert_eq!(
        d.jmprel.iter().map(|r| r.sym).collect::<Vec<_>>(),
        [1, 2, 3]
    );
    assert_eq!(d.rela.len(), 1);
    assert_eq!(d.rela[0].kind, r::RELATIVE);
    assert_eq!(d.init, Some(BASE));
    assert!(d.pltgot.is_some_and(|g| g > BASE));
    let p = e.proc_param.expect("process parameter");
    assert_eq!(p.magic, PROC_PARAM_MAGIC);
    assert_eq!(p.sdk_version, 0x0100_0000);
}

/// coverage-test: orbis/formats elf.header elf.segments elf.dynamic elf.dynlibdata elf.modules elf.libraries elf.symbols elf.relocations elf.procparam
#[test]
fn ps4_style_dynlibdata_tables_read() {
    check_imports(Layout::Dynlibdata, false);
}

/// coverage-test: orbis/formats elf.standard-tables
#[test]
fn standard_tag_tables_read() {
    check_imports(Layout::Standard, false);
}

/// coverage-test: orbis/formats elf.modules elf.libraries
#[test]
fn ps5_module_and_library_tag_numbers_read() {
    check_imports(Layout::Standard, true);
    let file = synth::build(&Spec {
        layout: Layout::Standard,
        imports: libc_kernel(),
        ps5_tags: true,
        ..Spec::default()
    });
    let d = SonyElf::parse(&file).unwrap().dynamic.unwrap();
    assert!(d.entries.iter().any(|e| e.0 == elf::dt::SCE_IMPORT_LIB_PS5));
    assert!(!d.entries.iter().any(|e| e.0 == elf::dt::SCE_IMPORT_LIB));
}

#[test]
fn module_exports_resolve_to_their_library() {
    let file = synth::build(&Spec {
        e_type: ET_SCE_DYNAMIC,
        code: vec![0x90; 32],
        module: ("libSceSynth".into(), 5),
        exports: vec![ExportSpec {
            library: "libSceSynth".into(),
            library_id: 5,
            funcs: vec![("sceSynthA".into(), 0), ("sceSynthB".into(), 16)],
        }],
        sdk_version: None,
        ..Spec::default()
    });
    let e = SonyElf::parse(&file).unwrap();
    assert!(e.is_module());
    assert!(e.proc_param.is_none());
    let d = e.dynamic.unwrap();
    let ex: Vec<_> = d
        .exports()
        .iter()
        .map(|b| (b.nid.nid, b.symbol.value, b.library.unwrap()))
        .collect();
    assert_eq!(
        ex,
        [
            (nid::nid("sceSynthA"), BASE, "libSceSynth"),
            (nid::nid("sceSynthB"), BASE + 16, "libSceSynth"),
        ]
    );
    assert!(d.imports().is_empty());
}

/// coverage-test: orbis/formats self.refuse
#[test]
fn self_containers_are_refused() {
    let mut ps4 = vec![0x4F, 0x15, 0x3D, 0x1D, 0, 1, 1, 0x12];
    ps4.resize(0x100, 0);
    let mut ps5 = vec![0x54, 0x14, 0xF5, 0xEE];
    ps5.resize(0x100, 0);
    assert_eq!(container(&ps4), Container::SelfPs4);
    assert_eq!(container(&ps5), Container::SelfPs5);
    assert_eq!(SonyElf::parse(&ps4), Err(Error::Encrypted));
    assert_eq!(SonyElf::parse(&ps5), Err(Error::Encrypted));
    assert!(matches!(SonyElf::parse(b"MZ\0\0"), Err(Error::Format(_))));
}

#[test]
fn wrong_machine_and_class_are_refused() {
    let mut f = synth::build(&Spec::default());
    f[0x12] = 0xB7;
    assert!(matches!(SonyElf::parse(&f), Err(Error::Format(m)) if m.contains("x86-64")));
    let mut f = synth::build(&Spec::default());
    f[4] = 1;
    assert!(matches!(SonyElf::parse(&f), Err(Error::Format(_))));
}

#[test]
fn every_truncation_fails_cleanly() {
    let f = synth::build(&Spec {
        imports: libc_kernel(),
        ..Spec::default()
    });
    for n in 0..f.len() {
        let _ = SonyElf::parse(&f[..n]);
    }
    assert!(SonyElf::parse(&f[..f.len() - 1]).is_err());
}

#[test]
fn single_byte_flips_never_panic() {
    for layout in [Layout::Dynlibdata, Layout::Standard] {
        let f = synth::build(&Spec {
            layout,
            imports: libc_kernel(),
            ..Spec::default()
        });
        for i in 0..f.len() {
            for x in [0x01u8, 0x80, 0xFF] {
                let mut g = f.clone();
                g[i] ^= x;
                let _ = SonyElf::parse(&g);
            }
        }
    }
}

/// coverage-test: orbis/formats param.sfo
#[test]
fn param_sfo_round_trips() {
    use relift_orbis_formats::sfo::Value;
    let s = Sfo {
        entries: vec![
            (
                "CONTENT_ID".into(),
                Value::Text("IV0000-RLFT00001_00-RELIFTTEST000000".into()),
            ),
            ("TITLE".into(), Value::Text("relift test".into())),
            ("SYSTEM_VER".into(), Value::Int(0x0100_0000)),
        ],
    };
    let back = Sfo::parse(&s.to_bytes()).unwrap();
    assert_eq!(back, s);
    assert_eq!(back.text("TITLE"), Some("relift test"));
    assert!(matches!(
        Sfo::parse(b"\0PSF\x01\x01\0\0\0\0\0\0\0\0\0\0\xff\xff\xff\xff"),
        Err(Error::Sfo(_))
    ));
}

/// coverage-test: orbis/formats param.json
#[test]
fn param_json_reads_the_fields_and_drops_asa() {
    let text = br#"{
        "titleId": "PPSA99999",
        "contentId": "IV9999-PPSA99999_00-RELIFTTEST000000",
        "contentVersion": "01.000.000",
        "masterVersion": "01.00",
        "applicationCategoryType": 0,
        "sdkVersion": "0x0100000000000000",
        "requiredSystemSoftwareVersion": "0x0114000000000000",
        "attribute": 1, "attribute3": 64,
        "kernel": {"flexibleMemorySize": 268435456},
        "asa": {"sign": ["00"]},
        "localizedParameters": {
            "defaultLanguage": "en-US",
            "en-US": {"titleName": "relift test"},
            "ja-JP": {"titleName": "relift tesuto"}
        }
    }"#;
    let p = ParamJson::parse(text).unwrap();
    assert_eq!(p.title_id(), Some("PPSA99999"));
    assert_eq!(p.content_version(), Some("01.000.000"));
    assert_eq!(p.master_version(), Some("01.00"));
    assert_eq!(p.category(), Some(0));
    assert_eq!(p.sdk_version(), Some(0x0100_0000_0000_0000));
    assert_eq!(p.required_system_version(), Some(0x0114_0000_0000_0000));
    assert_eq!(p.attributes(), [1, 0, 64]);
    assert_eq!(p.kernel().flexible_memory_size, Some(268_435_456));
    assert_eq!(p.title_name(None), Some("relift test"));
    assert_eq!(p.title_name(Some("ja-JP")), Some("relift tesuto"));
    assert_eq!(p.title_name(Some("de-DE")), Some("relift test"));
    assert!(!p.raw.contains_key("asa"));
    let mut bom = vec![0xEF, 0xBB, 0xBF];
    bom.extend_from_slice(b"{\"titleId\":\"PPSA00001\"}");
    assert_eq!(
        ParamJson::parse(&bom).unwrap().title_id(),
        Some("PPSA00001")
    );
    assert!(matches!(ParamJson::parse(b"[1]"), Err(Error::Json(_))));
    assert!(matches!(ParamJson::parse(b"{"), Err(Error::Json(_))));
}

#[test]
fn segment_lookup_maps_addresses_to_file_offsets() {
    let f = synth::build(&Spec::default());
    let e = SonyElf::parse(&f).unwrap();
    let load = e.segment(elf::PT_LOAD).unwrap();
    assert_eq!(e.file_offset(BASE, 1), Some(load.offset));
    assert_eq!(e.file_offset(BASE + load.filesz, 1), None);
    assert_eq!(e.file_offset(u64::MAX, 2), None);
}
