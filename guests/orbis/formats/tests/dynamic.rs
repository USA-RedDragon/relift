use relift_orbis_formats::elf::{PT_DYNAMIC, dt};
use relift_orbis_formats::synth::{self, ExportSpec, ImportSpec, Spec};
use relift_orbis_formats::{Layout, SonyElf};

fn image(layout: Layout) -> Vec<u8> {
    synth::build(&Spec {
        layout,
        ps5_tags: true,
        module: ("authored-example.sprx".into(), 5),
        imports: vec![ImportSpec {
            library: "library".into(),
            library_id: 6,
            module: "dependency".into(),
            module_id: 3,
            funcs: vec!["call".into()],
        }],
        exports: vec![ExportSpec {
            library: "public".into(),
            library_id: 7,
            funcs: vec![("answer".into(), 0)],
        }],
        ..Spec::default()
    })
}

fn replace(bytes: &mut [u8], old: u64, tag: u64, value: u64) {
    let elf = SonyElf::parse(bytes).unwrap();
    let seg = elf.segment(PT_DYNAMIC).unwrap();
    let at = seg.offset as usize;
    let entry = bytes[at..at + seg.filesz as usize]
        .as_chunks_mut::<16>()
        .0
        .iter_mut()
        .find(|record| record[..8] == old.to_le_bytes())
        .unwrap();
    entry[..8].copy_from_slice(&tag.to_le_bytes());
    entry[8..].copy_from_slice(&value.to_le_bytes());
}

#[test]
fn declared_symbol_extent_includes_unreferenced_exports() {
    let mut bytes = image(Layout::Standard);
    let expected = SonyElf::parse(&bytes).unwrap().dynamic.unwrap();
    assert_eq!(expected.symbols.len(), 3);
    assert_eq!(expected.exports()[0].library, Some("public"));
    replace(&mut bytes, dt::HASH, 39, 72);
    let file = synth::ps5_self(&bytes, 0, 0);
    let clear = relift_orbis_formats::to_elf(&file).unwrap();
    let actual = SonyElf::from_file(&clear).unwrap().dynamic.unwrap();
    assert_eq!(actual.symbols, expected.symbols);
    assert_eq!(actual.exports()[0].module, Some("authored-example.sprx"));
    assert_eq!(actual.export_libs[0].version, 1);
}

#[test]
fn inconsistent_symbol_extents_are_refused() {
    for size in [0, 24, 71, u64::MAX - 15] {
        let mut bytes = image(Layout::Standard);
        replace(&mut bytes, dt::HASH, 39, size);
        assert!(SonyElf::parse(&bytes).is_err(), "size {size}");
    }
    let mut bytes = image(Layout::Standard);
    replace(&mut bytes, dt::INIT, 39, 48);
    assert!(SonyElf::parse(&bytes).is_err());
    let mut bytes = image(Layout::Standard);
    replace(&mut bytes, dt::HASH, 39, 72);
    replace(&mut bytes, dt::INIT, 39, 72);
    assert!(SonyElf::parse(&bytes).is_err());
}

#[test]
fn explicit_table_shapes_must_match_the_records() {
    for (standard, sony, value) in [
        (9, dt::SCE_RELAENT, 24),
        (11, dt::SCE_SYMENT, 24),
        (20, dt::SCE_PLTREL, 7),
    ] {
        for (layout, old, tag) in [
            (Layout::Standard, dt::INIT, standard),
            (Layout::Dynlibdata, sony, sony),
        ] {
            let mut bytes = image(layout);
            replace(&mut bytes, old, tag, value);
            let parsed = SonyElf::parse(&bytes).unwrap().dynamic.unwrap();
            assert_eq!(parsed.symbols.len(), 3);
            assert_eq!(parsed.rela.len(), 1);
            assert_eq!(parsed.jmprel.len(), 1);
            replace(&mut bytes, tag, tag, if value == 7 { 17 } else { 16 });
            assert!(SonyElf::parse(&bytes).is_err(), "tag {tag:#x}");
        }
    }
}

#[test]
fn search_paths_are_bounded_by_the_string_table() {
    let mut bytes = image(Layout::Standard);
    let d = SonyElf::parse(&bytes).unwrap().dynamic.unwrap();
    let offset = |tag| d.entries.iter().find(|e| e.0 == tag).unwrap().1 & 0xffff_ffff;
    let module = offset(dt::SCE_MODULE_INFO_PS5);
    let dependency = offset(dt::SCE_NEEDED_MODULE_PS5);
    replace(&mut bytes, dt::SCE_IMPORT_LIB_ATTR, 15, module);
    replace(&mut bytes, dt::PLTGOT, 29, dependency);
    replace(&mut bytes, dt::SCE_MODULE_INFO_PS5, dt::SONAME, module);
    replace(
        &mut bytes,
        dt::SCE_NEEDED_MODULE_PS5,
        dt::NEEDED,
        dependency,
    );
    let d = SonyElf::parse(&bytes).unwrap().dynamic.unwrap();
    assert_eq!(d.rpath.as_deref(), Some("authored-example.sprx"));
    assert_eq!(d.runpath.as_deref(), Some("dependency"));
    assert_eq!(d.soname.as_deref(), Some("authored-example.sprx"));
    assert_eq!(d.needed, ["dependency"]);
    for field in [15, 29] {
        let mut bytes = image(Layout::Standard);
        replace(&mut bytes, dt::INIT, field, u64::MAX);
        assert!(SonyElf::parse(&bytes).is_err());
    }
}

#[test]
fn sony_metadata_uses_the_declared_string_table() {
    for tag in [dt::SCE_ORIGINAL_FILENAME, dt::SCE_ORIGINAL_FILENAME_PS5] {
        let mut bytes = image(Layout::Standard);
        let d = SonyElf::parse(&bytes).unwrap().dynamic.unwrap();
        let offset = d
            .entries
            .iter()
            .find(|e| e.0 == dt::SCE_MODULE_INFO_PS5)
            .unwrap()
            .1
            & 0xffff_ffff;
        replace(&mut bytes, dt::INIT, tag, offset);
        replace(
            &mut bytes,
            dt::SCE_IMPORT_LIB_ATTR,
            dt::SCE_EXPORT_LIB_ATTR,
            (7 << 48) | 0x1234,
        );
        replace(&mut bytes, dt::PLTGOT, dt::SCE_FINGERPRINT, offset);
        let d = SonyElf::parse(&bytes).unwrap().dynamic.unwrap();
        assert_eq!(
            d.original_filename.as_deref(),
            Some("authored-example.sprx")
        );
        assert_eq!(d.export_libs[0].attr, Some(0x1234));
        assert_eq!(
            d.fingerprint.as_deref(),
            Some(&b"authored-example.sprx"[..20])
        );
        for field in [tag, dt::SCE_FINGERPRINT] {
            let mut bad = bytes.clone();
            replace(&mut bad, field, field, u64::MAX);
            assert!(SonyElf::parse(&bad).is_err());
        }
    }
}
