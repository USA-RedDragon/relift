use relift_xbox360_formats::pe::{MACHINE_POWERPCBE, Pe};
use relift_xbox360_formats::synth::{self, ImportSpec, Section, Spec};
use relift_xbox360_formats::xex::{THUNK_SIZE, Version};
use relift_xbox360_formats::{
    Compression, Error, ExecutionInfo, ImportKind, RawHeader, Resource, RuntimeFunction,
    SectionKind, Tls, Xex,
};

fn be(d: &[u8], at: usize) -> u32 {
    u32::from_be_bytes([d[at], d[at + 1], d[at + 2], d[at + 3]])
}

fn code_words(n: usize) -> Vec<u8> {
    (0..n)
        .flat_map(|i| (0x3860_0000u32 + i as u32).to_be_bytes())
        .collect()
}

fn full_spec() -> Spec {
    let mut s = Spec::flat(&code_words(0x40), &[1, 2, 3, 4, 0, 0, 0, 0, 9, 9, 9, 9]);
    s.sections.push(Section::bss(".bss", 0x6000, 0x2000));
    s.imports = vec![
        ImportSpec::thunk("xboxkrnl.exe", 0x1A),
        ImportSpec::variable("xboxkrnl.exe", 0x2B),
        ImportSpec::thunk("xam.xex", 0x300),
        ImportSpec::thunk("xboxkrnl.exe", 0x1B),
        ImportSpec::variable("xam.xex", 7),
    ];
    s.functions = vec![
        RuntimeFunction {
            begin: 0x8200_1000,
            prolog_len: 5,
            length: 0x20,
            is_32bit: true,
            has_exception: false,
        },
        RuntimeFunction {
            begin: 0x8200_1080,
            prolog_len: 0,
            length: 0x20,
            is_32bit: true,
            has_exception: true,
        },
    ];
    s.stack_size = Some(0x40000);
    s.heap_size = Some(0x80000);
    s.fs_cache_size = Some(0x10000);
    s.system_flags = Some(0x0000_0200);
    s.original_base = Some(0x8200_0000);
    s.execution = Some(ExecutionInfo {
        media_id: 0x1122_3344,
        version: Version {
            major: 1,
            minor: 2,
            build: 3000,
            qfe: 4,
        },
        base_version: Version {
            major: 1,
            minor: 0,
            build: 1,
            qfe: 0,
        },
        title_id: 0xFFFE_07FF,
        platform: 6,
        executable_type: 2,
        disc_number: 1,
        disc_count: 2,
        savegame_id: 0x55,
    });
    s.tls = Some(Tls {
        slot_count: 4,
        raw_data_address: 0x8200_2000,
        data_size: 0x40,
        raw_data_size: 0x20,
    });
    s.resources = vec![Resource {
        name: "TESTRES".into(),
        address: 0x8200_2000,
        size: 12,
    }];
    s.original_pe_name = Some("synthetic.exe".into());
    s.bounding_path = Some("\\Device\\Test\\bound".into());
    s.extra_headers = vec![
        RawHeader {
            key: 0x0004_0310,
            value: 0,
            data: (0..64).collect(),
        },
        RawHeader {
            key: 0x0001_8002,
            value: 0,
            data: vec![0, 0, 0, 1, 0, 0, 0, 2],
        },
        RawHeader {
            key: 0x00E1_0200,
            value: 0xCAFE_0001,
            data: Vec::new(),
        },
        RawHeader {
            key: 0x0040_77FF,
            value: 0,
            data: vec![5, 6, 7],
        },
    ];
    s
}

#[test]
fn every_header_round_trips() {
    let built = synth::build(&full_spec()).unwrap();
    let x = Xex::parse(&built.bytes).unwrap();
    assert_eq!(x.module_flags, 1);
    assert_eq!(x.file_format.compression, Compression::None);
    assert_eq!(x.file_format.encryption, 0);
    assert!(x.file_format.blocks.is_empty());
    assert_eq!(x.entry_point, Some(0x8200_1000));
    assert_eq!(x.image_base, Some(0x8200_0000));
    assert_eq!(x.original_base, Some(0x8200_0000));
    assert_eq!(x.default_stack_size, Some(0x40000));
    assert_eq!(x.default_heap_size, Some(0x80000));
    assert_eq!(x.default_fs_cache_size, Some(0x10000));
    assert_eq!(x.system_flags, Some(0x200));
    let e = x.execution.unwrap();
    assert_eq!(e.media_id, 0x1122_3344);
    assert_eq!(
        e.version,
        Version {
            major: 1,
            minor: 2,
            build: 3000,
            qfe: 4
        }
    );
    assert_eq!(e.base_version.build, 1);
    assert_eq!(e.title_id, 0xFFFE_07FF);
    assert_eq!(
        (e.platform, e.executable_type, e.disc_number, e.disc_count),
        (6, 2, 1, 2)
    );
    assert_eq!(e.savegame_id, 0x55);
    let t = x.tls.unwrap();
    assert_eq!(
        (
            t.slot_count,
            t.raw_data_address,
            t.data_size,
            t.raw_data_size
        ),
        (4, 0x8200_2000, 0x40, 0x20)
    );
    assert_eq!(x.resources.len(), 1);
    assert_eq!(x.resources[0].name, "TESTRES");
    assert_eq!(x.resources[0].address, 0x8200_2000);
    assert_eq!(x.resources[0].size, 12);
    assert_eq!(x.original_pe_name.as_deref(), Some("synthetic.exe"));
    assert_eq!(x.bounding_path.as_deref(), Some("\\Device\\Test\\bound"));
    assert_eq!(
        x.game_ratings.as_deref(),
        Some(&(0..64).collect::<Vec<u8>>()[..])
    );
    let keys: Vec<u32> = x.unknown.iter().map(|h| h.key).collect();
    assert_eq!(keys, vec![0x0001_8002, 0x00E1_0200, 0x0040_77FF]);
    assert_eq!(x.unknown[0].data, vec![0, 0, 0, 1, 0, 0, 0, 2]);
    assert_eq!(x.unknown[1].value, 0xCAFE_0001);
    assert_eq!(x.unknown[2].data, vec![5, 6, 7]);
    assert_eq!(x.headers.len(), 18);
    assert_eq!(x.basefile, built.basefile);
}

#[test]
fn security_info_and_page_descriptors() {
    let built = synth::build(&full_spec()).unwrap();
    let x = Xex::parse(&built.bytes).unwrap();
    let pe = Pe::parse(&x.basefile).unwrap();
    assert_eq!(x.security.image_size, pe.size_of_image);
    assert_eq!(x.security.load_address, 0x8200_0000);
    assert_eq!(x.security.image_flags, 0);
    assert_eq!(
        x.security.header_size as usize,
        0x184 + 24 * x.security.pages.len()
    );
    assert_eq!(x.security.pages.len(), pe.sections.len());
    assert_eq!(x.security.page_size(), 0x10000);
    assert_eq!(x.security.pages[0].info, 1);
    assert_eq!(x.security.pages[1].info, 3);
    assert_eq!(x.security.pages[0].pages, 1);
    assert_eq!(x.pe_offset % 0x1000, 0);
    assert!(x.security_offset < x.pe_offset);
    assert_eq!(x.load_base(), 0x8200_0000);
}

#[test]
fn pe_headers_sections_and_pdata() {
    let built = synth::build(&full_spec()).unwrap();
    let pe = Pe::parse(&built.basefile).unwrap();
    assert_eq!(pe.machine, MACHINE_POWERPCBE);
    assert_eq!(pe.image_base, 0x8200_0000);
    assert_eq!(pe.entry_rva, 0x1000);
    let names: Vec<&str> = pe.sections.iter().map(|s| s.name.as_str()).collect();
    assert_eq!(
        names,
        vec![".text", ".data", ".bss", ".thunk", ".slots", ".pdata"]
    );
    assert!(pe.sections[0].is_code() && pe.sections[0].executable());
    assert!(pe.sections[1].writable() && !pe.sections[1].is_code());
    assert!(pe.sections[2].is_bss());
    assert_eq!(pe.sections[2].virtual_size, 0x2000);
    assert_eq!(pe.exception_size, 16);
    assert_eq!(pe.size_of_image % 0x1000, 0);
}

#[test]
fn load_builds_the_image_with_imports_and_functions() {
    let spec = full_spec();
    let built = synth::build(&spec).unwrap();
    let img = Xex::parse(&built.bytes).unwrap().load().unwrap();
    assert_eq!(img.base, 0x8200_0000);
    assert_eq!(img.entry, 0x8200_1000);
    assert_eq!(img.memory.len() as u32, img.size);
    assert_eq!(img.stack_size, 0x40000);
    assert_eq!(img.heap_size, 0x80000);
    assert_eq!(img.tls.unwrap().slot_count, 4);
    assert_eq!(img.execution.unwrap().title_id, 0xFFFE_07FF);
    assert_eq!(img.bytes(0x8200_1000, 4).unwrap(), &code_words(1)[..]);
    assert_eq!(img.word(0x8200_1004), Some(0x3860_0001));
    assert_eq!(img.word(0x8300_0000 + img.size), None);
    assert!(!img.contains(0x8100_0000));
    let kinds: Vec<SectionKind> = img.sections.iter().map(|s| s.kind).collect();
    assert_eq!(
        kinds,
        vec![
            SectionKind::Code,
            SectionKind::Data,
            SectionKind::Bss,
            SectionKind::Code,
            SectionKind::Data,
            SectionKind::Data
        ]
    );
    let text = &img.sections[0];
    assert!(text.exec && text.read && !text.write);
    assert_eq!(text.addr, 0x8200_1000);
    let bss = &img.sections[2];
    assert!(bss.write && !bss.exec);
    assert!(img.bytes(bss.addr, 0x2000).unwrap().iter().all(|&b| b == 0));
    assert_eq!(img.section_at(0x8200_1004).unwrap().name, ".text");
    assert!(img.section_at(0x8200_0000).is_none());
    assert_eq!(img.functions, spec.functions);
    assert_eq!(img.functions[1].size(), 0x80);
    assert_eq!(img.functions[0].end(), 0x8200_1080);

    assert_eq!(img.imports.len(), 5);
    for (i, want) in spec.imports.iter().enumerate() {
        let got = img
            .imports
            .iter()
            .find(|g| g.address == built.import_addresses[i])
            .unwrap();
        assert_eq!(got.library, want.library);
        assert_eq!(got.ordinal, want.ordinal);
        assert_eq!(got.kind, want.kind);
    }
    let libs: Vec<usize> = img.imports.iter().map(|i| i.library_index).collect();
    assert_eq!(libs, vec![0, 0, 0, 1, 1]);
    let mut thunks = img.thunk_addresses();
    thunks.sort();
    assert_eq!(thunks.len(), 3);
    assert_eq!(thunks[1] - thunks[0], THUNK_SIZE);
    let mut slots = img.variable_slots();
    slots.sort();
    assert_eq!(slots.len(), 2);
    assert_eq!(slots[1] - slots[0], 4);
    assert_eq!(img.word(thunks[0]), Some(0x0100_001A));
    assert_eq!(img.word(slots[1]), Some(0x0001_0007));
    assert_eq!(img.word(thunks[1]), Some(0x0101_0300));
    assert_eq!(img.word(thunks[0] + 12), Some(0x4E80_0020));
    assert_eq!(img.import_at(thunks[1]).unwrap().library, "xam.xex");
    assert_eq!(img.thunk_containing(thunks[2] + 8).unwrap().ordinal, 0x1B);
    assert_eq!(
        img.thunk_containing(thunks[2] + 8).unwrap().address,
        thunks[2]
    );
    assert!(img.thunk_containing(thunks[2] + THUNK_SIZE).is_none());
    assert_eq!(img.imports[0].kind, ImportKind::Thunk);
    let x = Xex::parse(&built.bytes).unwrap();
    assert_eq!(x.libraries.len(), 2);
    assert_eq!(x.libraries[0].name, "xboxkrnl.exe");
    assert_eq!(x.libraries[0].records.len(), 3);
    assert_eq!(x.libraries[0].version, synth::LIBRARY_VERSION);
    assert_eq!(x.libraries[1].min_version, synth::LIBRARY_MIN_VERSION);
}

#[test]
fn basic_compression_matches_uncompressed() {
    let mut plain = full_spec();
    plain.sections[1].data = [vec![7u8; 16], vec![0u8; 0x400], vec![8u8; 16]].concat();
    let mut packed = plain.clone();
    packed.basic = true;
    let a = synth::build(&plain).unwrap();
    let b = synth::build(&packed).unwrap();
    assert!(b.bytes.len() < a.bytes.len());
    let xa = Xex::parse(&a.bytes).unwrap();
    let xb = Xex::parse(&b.bytes).unwrap();
    assert_eq!(xb.file_format.compression, Compression::Basic);
    assert!(xb.file_format.blocks.len() > 1);
    let total: u64 = xb
        .file_format
        .blocks
        .iter()
        .map(|p| u64::from(p.data_size) + u64::from(p.zero_size))
        .sum();
    assert_eq!(total, b.basefile.len() as u64);
    assert_eq!(xb.basefile, a.basefile);
    assert_eq!(xa.load().unwrap(), xb.load().unwrap());
}

#[test]
fn basic_compression_of_hand_written_blocks() {
    let (pairs, stored) = synth::compress_basic(&[1, 2, 3]);
    assert_eq!(pairs, vec![(3, 0)]);
    assert_eq!(stored, vec![1, 2, 3]);
    let mut pe = vec![5u8; 10];
    pe.extend(vec![0u8; 200]);
    pe.extend([6u8; 4]);
    pe.extend(vec![0u8; 70]);
    let (pairs, stored) = synth::compress_basic(&pe);
    assert_eq!(pairs, vec![(10, 200), (4, 70)]);
    assert_eq!(stored.len(), 14);
    assert!(synth::compress_basic(&[]).0.is_empty());
}

#[test]
fn refuses_encrypted_input() {
    let mut s = full_spec();
    s.encryption = Some(1);
    let e = Xex::parse(&synth::build(&s).unwrap().bytes).unwrap_err();
    assert_eq!(e, Error::Encrypted { kind: 1 });
    let m = e.to_string();
    assert!(m.contains("decrypted and decompressed first by an outside tool"));
}

#[test]
fn refuses_lzx_delta_and_unknown_compression() {
    for (k, word) in [(2u16, "LZX"), (3, "delta"), (9, "unknown")] {
        let mut s = full_spec();
        s.compression = Some(k);
        let e = Xex::parse(&synth::build(&s).unwrap().bytes).unwrap_err();
        assert_eq!(e, Error::Compressed { kind: k });
        let m = e.to_string();
        assert!(m.contains(word), "{m}");
        assert!(m.contains("decrypted and decompressed first by an outside tool"));
    }
}

#[test]
fn encryption_is_refused_before_compression() {
    let mut s = full_spec();
    s.encryption = Some(1);
    s.compression = Some(2);
    let e = Xex::parse(&synth::build(&s).unwrap().bytes).unwrap_err();
    assert_eq!(e, Error::Encrypted { kind: 1 });
}

#[test]
fn rejects_wrong_magic_and_missing_pieces() {
    let good = synth::build(&full_spec()).unwrap().bytes;
    let mut bad = good.clone();
    bad[0] = b'Y';
    assert!(matches!(Xex::parse(&bad), Err(Error::Format(_))));
    assert!(matches!(Xex::parse(b"XEX"), Err(Error::Range { .. })));
    assert!(Xex::parse(&[]).is_err());
}

#[test]
fn corrupt_fields_are_errors() {
    let built = synth::build(&full_spec()).unwrap();
    let x = Xex::parse(&built.bytes).unwrap();

    let mut b = built.bytes.clone();
    b[0x14..0x18].copy_from_slice(&0x00FF_FFFFu32.to_be_bytes());
    assert!(matches!(Xex::parse(&b), Err(Error::Range { .. })));

    let mut b = built.bytes.clone();
    b[8..12].copy_from_slice(&0xFFFF_FFF0u32.to_be_bytes());
    assert!(matches!(Xex::parse(&b), Err(Error::Range { .. })));

    let mut b = built.bytes.clone();
    b[0x10..0x14].copy_from_slice(&0xFFFF_FFF0u32.to_be_bytes());
    assert!(Xex::parse(&b).is_err());

    let mut b = built.bytes.clone();
    let off = x.pe_offset as usize + 0x3C;
    b[off..off + 4].copy_from_slice(&0xFFFF_FF00u32.to_be_bytes());
    assert!(matches!(
        Xex::parse(&b).unwrap().load(),
        Err(Error::Range { .. })
    ));

    let mut b = built.bytes.clone();
    let off = x.pe_offset as usize + 0x80 + 4;
    b[off..off + 2].copy_from_slice(&0x014Cu16.to_be_bytes());
    assert!(matches!(Xex::parse(&b).unwrap().load(), Err(Error::Pe(_))));

    let mut b = built.bytes.clone();
    b[x.pe_offset as usize] = b'N';
    assert!(matches!(Xex::parse(&b).unwrap().load(), Err(Error::Pe(_))));
}

#[test]
fn corrupt_import_records_are_errors() {
    let mut s = full_spec();
    s.imports.truncate(1);
    let built = synth::build(&s).unwrap();
    let x = Xex::parse(&built.bytes).unwrap();
    let mut found = None;
    for at in (0..built.bytes.len() - 4).step_by(4) {
        if be(&built.bytes, at) == 0x0100_001A && at > x.pe_offset as usize {
            found = Some(at);
            break;
        }
    }
    let at = found.expect("thunk word in file");
    let mut b = built.bytes.clone();
    b[at] = 7;
    assert!(matches!(
        Xex::parse(&b).unwrap().load(),
        Err(Error::Format(_))
    ));
}

#[test]
fn entry_outside_the_image_is_an_error() {
    let mut s = full_spec();
    s.entry = 0x9000_0000;
    let built = synth::build(&s).unwrap();
    assert!(matches!(
        Xex::parse(&built.bytes).unwrap().load(),
        Err(Error::Format(_))
    ));
}

#[test]
fn every_truncation_is_an_error_or_a_load_without_panic() {
    for basic in [false, true] {
        let mut s = full_spec();
        s.basic = basic;
        let bytes = synth::build(&s).unwrap().bytes;
        let pe_at = Xex::parse(&bytes).unwrap().pe_offset as usize;
        for n in 0..bytes.len() {
            match Xex::parse(&bytes[..n]) {
                Ok(x) => {
                    assert!(n >= pe_at, "{n}");
                    let _ = x.load();
                }
                Err(_) => assert!(n < bytes.len()),
            }
        }
        for n in 0..pe_at {
            assert!(Xex::parse(&bytes[..n]).is_err(), "{n}");
        }
        assert!(Xex::parse(&bytes).unwrap().load().is_ok());
    }
}

#[test]
fn every_single_byte_flip_in_the_headers_is_handled() {
    let bytes = synth::build(&full_spec()).unwrap().bytes;
    let x = Xex::parse(&bytes).unwrap();
    let end = x.pe_offset as usize + 0x400;
    for at in 0..end.min(bytes.len()) {
        for v in [0x00u8, 0xFF, 0x80, 0x01] {
            let mut b = bytes.clone();
            b[at] = v;
            if let Ok(x) = Xex::parse(&b) {
                let _ = x.load();
            }
        }
    }
}

#[test]
fn builder_validates_its_input() {
    let mut s = full_spec();
    s.sections[0].rva = 0x10;
    assert!(synth::build(&s).is_err());
    let mut s = full_spec();
    s.sections[0].name = "a_very_long_name".into();
    assert!(synth::build(&s).is_err());
}

#[test]
fn record_words_pack_type_library_and_ordinal() {
    assert_eq!(
        synth::record_word(ImportKind::Thunk, 3, 0x1234),
        0x0103_1234
    );
    assert_eq!(
        synth::record_word(ImportKind::Variable, 0, 0xFFFF),
        0x0000_FFFF
    );
}

#[test]
fn runtime_function_bits() {
    let f = RuntimeFunction::decode(0x8200_1000, 0xC000_2A05);
    assert_eq!(f.prolog_len, 5);
    assert_eq!(f.length, 0x2A);
    assert!(f.is_32bit && f.has_exception);
    assert_eq!(f.encode(), (0x8200_1000, 0xC000_2A05));
    let g = RuntimeFunction::decode(4, 0x3FFF_FFFF);
    assert_eq!(g.length, 0x3F_FFFF);
    assert!(!g.is_32bit && !g.has_exception);
}

#[test]
fn version_words() {
    let v = Version::from_word(0x2103_E804);
    assert_eq!(
        v,
        Version {
            major: 2,
            minor: 1,
            build: 0x03E8,
            qfe: 4
        }
    );
    assert_eq!(v.to_word(), 0x2103_E804);
}

fn elf64(entry: u64, segs: &[(u32, u64, &[u8], u64)]) -> Vec<u8> {
    let mut f = vec![0u8; 64 + 56 * segs.len()];
    f[0..4].copy_from_slice(b"\x7fELF");
    f[4] = 2;
    f[5] = 2;
    f[6] = 1;
    f[16..18].copy_from_slice(&2u16.to_be_bytes());
    f[18..20].copy_from_slice(&21u16.to_be_bytes());
    f[24..32].copy_from_slice(&entry.to_be_bytes());
    f[32..40].copy_from_slice(&64u64.to_be_bytes());
    f[54..56].copy_from_slice(&56u16.to_be_bytes());
    f[56..58].copy_from_slice(&(segs.len() as u16).to_be_bytes());
    for (i, (flags, vaddr, data, memsz)) in segs.iter().enumerate() {
        let off = f.len() as u64;
        f.extend(*data);
        let at = 64 + 56 * i;
        f[at..at + 4].copy_from_slice(&1u32.to_be_bytes());
        f[at + 4..at + 8].copy_from_slice(&flags.to_be_bytes());
        f[at + 8..at + 16].copy_from_slice(&off.to_be_bytes());
        f[at + 16..at + 24].copy_from_slice(&vaddr.to_be_bytes());
        f[at + 24..at + 32].copy_from_slice(&vaddr.to_be_bytes());
        f[at + 32..at + 40].copy_from_slice(&(data.len() as u64).to_be_bytes());
        f[at + 40..at + 48].copy_from_slice(&memsz.to_be_bytes());
        f[at + 48..at + 56].copy_from_slice(&0x1000u64.to_be_bytes());
    }
    f
}

#[test]
fn wraps_a_ppc64_elf() {
    let code = code_words(8);
    let data = vec![0xAB, 0xCD, 0xEF, 0x01];
    let elf = elf64(
        0x1000_0000,
        &[
            (5, 0x1000_0000, &code, code.len() as u64),
            (6, 0x1001_0010, &data, 0x2000),
        ],
    );
    let mut spec = synth::from_elf(&elf, false).unwrap();
    spec.imports.push(ImportSpec::thunk("xboxkrnl.exe", 9));
    let built = synth::build(&spec).unwrap();
    let img = Xex::parse(&built.bytes).unwrap().load().unwrap();
    assert_eq!(img.base, 0x0FFF_F000);
    assert_eq!(img.entry, 0x1000_0000);
    assert_eq!(img.bytes(0x1000_0000, code.len()).unwrap(), &code[..]);
    assert_eq!(img.bytes(0x1001_0010, 4).unwrap(), &data[..]);
    assert!(
        img.bytes(0x1001_0014, 0x1000)
            .unwrap()
            .iter()
            .all(|&b| b == 0)
    );
    assert!(img.section_at(0x1000_0000).unwrap().exec);
    assert!(img.section_at(0x1001_0010).unwrap().write);
    assert_eq!(img.thunk_addresses().len(), 1);
}

#[test]
fn wraps_an_elf_with_a_function_descriptor_entry() {
    let code = code_words(4);
    let mut desc = Vec::new();
    desc.extend(0x1000_0008u64.to_be_bytes());
    desc.extend(0x1002_8000u64.to_be_bytes());
    let elf = elf64(
        0x1001_0000,
        &[
            (5, 0x1000_0000, &code, code.len() as u64),
            (4, 0x1001_0000, &desc, 16),
        ],
    );
    let spec = synth::from_elf(&elf, true).unwrap();
    assert_eq!(spec.entry, 0x1000_0008);
    let img = Xex::parse(&synth::build(&spec).unwrap().bytes)
        .unwrap()
        .load()
        .unwrap();
    assert_eq!(img.entry, 0x1000_0008);
    assert!(synth::from_elf(&elf64(0x2000_0000, &[(5, 0x1000_0000, &code, 16)]), true).is_err());
}

#[test]
fn elf_wrapping_rejects_bad_files() {
    let code = code_words(4);
    assert!(synth::from_elf(b"not an elf at all", false).is_err());
    assert!(synth::from_elf(&[], false).is_err());
    let mut elf = elf64(0x1000_0000, &[(5, 0x1000_0000, &code, 16)]);
    elf[18..20].copy_from_slice(&20u16.to_be_bytes());
    assert!(synth::from_elf(&elf, false).is_err());
    let mut elf = elf64(0x1000_0000, &[(5, 0x1000_0000, &code, 16)]);
    elf[5] = 1;
    assert!(synth::from_elf(&elf, false).is_err());
    let share = elf64(
        0x1000_0000,
        &[(5, 0x1000_0000, &code, 16), (6, 0x1000_0800, &code, 16)],
    );
    assert!(synth::from_elf(&share, false).is_err());
    let high = elf64(0x1000_0000, &[(5, 0xFFFF_F000, &code, 0x10000)]);
    assert!(synth::from_elf(&high, false).is_err());
    let empty = elf64(0x1000_0000, &[]);
    assert!(synth::from_elf(&empty, false).is_err());
    for n in 0..elf.len() {
        let _ = synth::from_elf(&elf[..n], false);
    }
}

#[test]
fn error_messages_are_readable() {
    let msgs = [
        Error::Format("x".into()).to_string(),
        Error::Pe("y".into()).to_string(),
        Error::Range {
            what: "w",
            offset: 16,
            len: 4,
        }
        .to_string(),
    ];
    assert!(msgs[0].contains("malformed XEX2"));
    assert!(msgs[1].contains("PE basefile"));
    assert!(msgs[2].contains("0x10"));
}
