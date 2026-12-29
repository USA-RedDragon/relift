use relift_3ds_formats::cro::{Export, ImportTarget, RelocKind, SegOffset, SegmentKind};
use relift_3ds_formats::exheader::{KernelCap, NewMode, OldMode};
use relift_3ds_formats::romfs::{Kind, RomFs};
use relift_3ds_formats::smdh::Smdh;
use relift_3ds_formats::synth::{self, CroSpec, ExHeaderSpec, NcchSpec, SmdhSpec, X3dsxSpec};
use relift_3ds_formats::x3dsx::{self, Segment, X3dsx};
use relift_3ds_formats::{Cro, Error, ExHeader, ExeFs, Language, Ncch, TitleId, TitleKind, lz};

fn authored_export_trie() -> Vec<u8> {
    let mut b = synth::cro(&CroSpec::default());
    let w = |b: &mut [u8], at: usize, value: u32| {
        b[at..at + 4].copy_from_slice(&value.to_le_bytes());
    };
    for (at, val) in [
        (0xD0, 0x800),
        (0xD4, 2),
        (0xE0, 0x810),
        (0xE4, 4),
        (0xE8, 0x818),
        (0xEC, 3),
        (0x800, 0x810),
        (0x804, 0x40),
        (0x808, 0x812),
        (0x80C, 0x80),
    ] {
        w(&mut b, at, val);
    }
    b[0x810..0x814].copy_from_slice(b"a\0b\0");
    for (i, value) in [0u16, 1, 0x8000, 0xFFFF, 0, 0x8001, 0x8002, 1, 0, 0, 0, 0]
        .into_iter()
        .enumerate()
    {
        let at = 0x818 + i * 2;
        b[at..at + 2].copy_from_slice(&value.to_le_bytes());
    }
    b
}

#[test]
fn cro_export_trie_matches_the_same_modules_linear_exports() -> Result<(), Error> {
    let bytes = authored_export_trie();
    let module = Cro::parse(&bytes)?;
    let linear = module.exports()?;
    for query in ["a", "b", "ab", "", "c", "absent"] {
        let expected = linear.iter().find_map(|symbol| match symbol {
            Export::Named { name, at } if name == query => Some(*at),
            _ => None,
        });
        assert_eq!(module.lookup_export(query)?, expected, "{query:?}");
    }
    Ok(())
}

#[test]
fn cro_export_trie_refuses_broken_ranges_and_loops() -> Result<(), Error> {
    let bytes = authored_export_trie();
    for (at, val, error) in [
        (0x824, 0x8042u16, "CRO export trie child is out of range"),
        (0x82E, 4, "CRO export trie export is out of range"),
        (0x824, 1, "CRO export trie loops"),
    ] {
        let mut bad = bytes.clone();
        bad[at..at + 2].copy_from_slice(&val.to_le_bytes());
        assert_eq!(
            Cro::parse(&bad)?.lookup_export("a"),
            Err(Error::Malformed(error))
        );
    }
    let mut bad = bytes;
    bad[0x810..0x814].fill(b'a');
    assert_eq!(
        Cro::parse(&bad)?.lookup_export("a"),
        Err(Error::Malformed("CRO export name is not terminated"))
    );
    Ok(())
}

fn spec_3dsx() -> X3dsxSpec {
    X3dsxSpec {
        code: vec![0xE1A0_0000, 0x0000_2000, 0x0000_0010, 0xDEAD_BEEF],
        rodata: vec![0x0000_1004, 0x1111_1111],
        data: vec![0x0000_2000, 0x0000_0008, 0x5555_5555],
        bss: 8,
        abs: [vec![(1, 1)], vec![(0, 1)], vec![(0, 1)]],
        rel: [vec![(2, 1)], vec![], vec![(1, 1)]],
        smdh: None,
        romfs: None,
    }
}

#[test]
fn x3dsx_headers_and_segments() {
    let bytes = synth::x3dsx(&spec_3dsx());
    let x = X3dsx::parse(&bytes).unwrap();
    let h = x.header();
    assert_eq!(h.header_size, 32);
    assert_eq!(h.code_size, 16);
    assert_eq!(h.rodata_size, 8);
    assert_eq!(h.data_size, 20);
    assert_eq!(h.bss_size, 8);
    assert!(h.ext.is_none());
    assert_eq!(x.segment_bytes(Segment::Code).len(), 16);
    assert_eq!(x.segment_bytes(Segment::Data).len(), 12);
    assert_eq!(x.reloc_counts()[0].absolute, 1);
    assert_eq!(x.reloc_counts()[0].relative, 1);
    let runs = x.runs(Segment::Code, true).unwrap();
    assert_eq!((runs[0].skip, runs[0].patch), (2, 1));
}

#[test]
fn x3dsx_load_relocates_absolute_and_relative() {
    let bytes = synth::x3dsx(&spec_3dsx());
    let img = X3dsx::parse(&bytes).unwrap().load().unwrap();
    let w = |at: usize| u32::from_le_bytes(img.bytes[at..at + 4].try_into().unwrap());
    assert_eq!(img.base, x3dsx::BASE);
    assert_eq!(img.rodata_offset, 0x1000);
    assert_eq!(img.data_offset, 0x2000);
    assert_eq!(img.bytes.len(), 0x3000);
    assert_eq!(w(0), 0xE1A0_0000);
    assert_eq!(w(4), 0x2000 + 0x10_0000);
    assert_eq!(w(8), 0x10u32.wrapping_sub(8));
    assert_eq!(w(12), 0xDEAD_BEEF);
    assert_eq!(w(0x1000), 0x1004 + 0x10_0000);
    assert_eq!(w(0x1004), 0x1111_1111);
    assert_eq!(w(0x2000), 0x2000 + 0x10_0000);
    assert_eq!(w(0x2004), 8u32.wrapping_sub(0x2004));
    assert_eq!(w(0x2008), 0x5555_5555);
    assert_eq!(w(0x200C), 0);
    assert_eq!(img.entry(), 0x10_0000);
    assert_eq!(img.rodata_address(), 0x10_1000);
    assert_eq!(img.data_address(), 0x10_2000);
    assert_eq!(img.end(), 0x10_3000);
}

#[test]
fn x3dsx_extended_header_carries_smdh_and_romfs() {
    let smdh = synth::smdh(&SmdhSpec::default());
    let romfs = synth::romfs_level3(&[("a/b.txt", b"xyz".to_vec())]);
    let mut spec = spec_3dsx();
    spec.smdh = Some(smdh.clone());
    spec.romfs = Some(romfs.clone());
    let bytes = synth::x3dsx(&spec);
    let x = X3dsx::parse(&bytes).unwrap();
    assert_eq!(x.header().header_size, 44);
    assert_eq!(x.smdh().unwrap().unwrap(), smdh.as_slice());
    let r = x.romfs().unwrap().unwrap();
    assert_eq!(r, romfs.as_slice());
    let fs = RomFs::parse(r).unwrap();
    assert_eq!(fs.file("a/b.txt").unwrap().unwrap(), b"xyz");
    let img = x.load().unwrap();
    assert_eq!(img.bytes.len(), 0x3000);
}

#[test]
fn x3dsx_rejects_bad_input() {
    assert!(matches!(X3dsx::parse(b"XX"), Err(Error::Range { .. })));
    assert_eq!(
        X3dsx::parse(&[0u8; 64]).unwrap_err(),
        Error::BadMagic("3DSX")
    );
    let mut bytes = synth::x3dsx(&spec_3dsx());
    bytes.truncate(bytes.len() - 6);
    assert!(matches!(X3dsx::parse(&bytes), Err(Error::Range { .. })));
    let mut spec = spec_3dsx();
    spec.abs[0] = vec![(0x2000, 1)];
    let bytes = synth::x3dsx(&spec);
    assert!(X3dsx::parse(&bytes).unwrap().load().is_err());
}

#[test]
fn lz_round_trips() {
    let mut data = Vec::new();
    for i in 0..40 {
        data.extend(synth::pattern(37, (i % 3) as u8));
    }
    data.extend(vec![0u8; 500]);
    let packed = lz::compress(&data).unwrap();
    assert!(packed.len() < data.len());
    assert_eq!(lz::decompress(&packed).unwrap(), data);
    assert!(lz::compress(&synth::pattern(64, 9)).is_err());
}

#[test]
fn lz_rejects_bad_footers() {
    assert!(lz::decompress(&[1, 2, 3]).is_err());
    let mut packed = lz::compress(&vec![7u8; 400]).unwrap();
    let n = packed.len();
    packed[n - 5] = 0xFF;
    assert!(lz::decompress(&packed).is_err());
}

#[test]
fn lz_keeps_a_raw_prefix() {
    let tail = vec![9u8; 300];
    let mut blob = vec![1, 2, 3, 4, 5];
    blob.extend(lz::compress(&tail).unwrap());
    let out = lz::decompress(&blob).unwrap();
    assert_eq!(&out[..5], &[1, 2, 3, 4, 5]);
    assert_eq!(&out[5..], tail.as_slice());
}

#[test]
fn smdh_titles_settings_and_icons() {
    let bytes = synth::smdh(&SmdhSpec::default());
    let s = Smdh::parse(&bytes).unwrap();
    assert_eq!(s.title(Language::English).short, "Synth App");
    assert_eq!(s.title(Language::English).long, "A synthetic application");
    assert_eq!(s.title(Language::English).publisher, "relift tests");
    assert_eq!(s.title(Language::Japanese).short, "テスト");
    assert_eq!(s.preferred_title().short, "Synth App");
    assert!(s.settings.regions.is_free());
    assert!(s.settings.visible());
    assert!(s.settings.uses_save_data());
    assert!(!s.settings.uses_3d());
    assert_eq!(s.settings.eula_version, (1, 2));
    assert_eq!(s.settings.match_maker_id, 0x55AA);
    assert_eq!((s.small.width, s.large.width), (24, 48));
    let px = |i: &relift_3ds_formats::smdh::Icon, x: usize, y: usize| {
        let o = (y * i.width + x) * 4;
        [i.rgba[o], i.rgba[o + 1], i.rgba[o + 2], i.rgba[o + 3]]
    };
    assert_eq!(px(&s.large, 0, 0), [0, 255, 0, 255]);
    assert_eq!(px(&s.large, 1, 9), [255, 0, 0, 255]);
    assert_eq!(px(&s.small, 1, 9), [255, 0, 0, 255]);
    assert_eq!(px(&s.small, 23, 23), [0, 255, 0, 255]);
}

#[test]
fn smdh_rejects_bad_input() {
    assert!(matches!(
        Smdh::parse(&[0; 100]),
        Err(Error::TooShort { .. })
    ));
    assert_eq!(
        Smdh::parse(&vec![0; 0x36C0]).unwrap_err(),
        Error::BadMagic("SMDH")
    );
}

fn romfs_files() -> Vec<(&'static str, Vec<u8>)> {
    let mut v = vec![
        ("root.txt", b"r".to_vec()),
        ("folder/file.txt", synth::pattern(50, 1)),
        ("folder/deep/x.bin", synth::pattern(5, 2)),
        ("フォルダ/ファイル.txt", b"unicode".to_vec()),
    ];
    for i in 0..30 {
        v.push((
            Box::leak(format!("many/f{i:02}").into_boxed_str()),
            synth::pattern(i + 1, i as u8),
        ));
    }
    v
}

#[test]
fn romfs_walks_and_reads_every_file() {
    let files = romfs_files();
    let l3 = synth::romfs_level3(&files);
    for image in [l3.clone(), synth::romfs_ivfc(&l3)] {
        let fs = RomFs::parse(&image).unwrap();
        let entries = fs.walk().unwrap();
        let nfiles = entries
            .iter()
            .filter(|e| matches!(e.kind, Kind::File { .. }))
            .count();
        assert_eq!(nfiles, files.len());
        assert!(
            entries
                .iter()
                .any(|e| e.path == "folder/deep" && e.kind == Kind::Dir)
        );
        for (path, data) in &files {
            assert_eq!(fs.file(path).unwrap().unwrap(), data.as_slice(), "{path}");
        }
        assert_eq!(fs.file("folder/nope").unwrap(), None);
        assert_eq!(fs.file("nope/x").unwrap(), None);
        assert_eq!(fs.lookup("folder").unwrap(), Some(Kind::Dir));
        assert_eq!(fs.lookup("").unwrap(), Some(Kind::Dir));
    }
}

#[test]
fn romfs_ivfc_header_is_read() {
    let l3 = synth::romfs_level3(&romfs_files());
    let image = synth::romfs_ivfc(&l3);
    let fs = RomFs::parse(&image).unwrap();
    let ivfc = fs.ivfc().unwrap();
    assert_eq!(ivfc.master_hash_size, 0x20);
    assert_eq!(ivfc.levels[2].2, 12);
    assert_eq!(ivfc.levels[2].1, l3.len() as u64);
    assert!(RomFs::parse(&l3).unwrap().ivfc().is_none());
}

#[test]
fn romfs_rejects_bad_tables() {
    let mut l3 = synth::romfs_level3(&romfs_files());
    l3[16..20].copy_from_slice(&0x00FF_FFFFu32.to_le_bytes());
    assert!(RomFs::parse(&l3).is_err());
    let mut image = synth::romfs_ivfc(&synth::romfs_level3(&romfs_files()));
    image[4] = 9;
    assert!(matches!(RomFs::parse(&image), Err(Error::Unsupported(_))));
}

#[test]
fn romfs_hash_helpers() {
    assert_eq!(relift_3ds_formats::romfs::bucket_count(0), 3);
    assert_eq!(relift_3ds_formats::romfs::bucket_count(4), 5);
    assert_eq!(relift_3ds_formats::romfs::bucket_count(20), 23);
    assert_eq!(relift_3ds_formats::romfs::path_hash(&[], 0), 123_456_789);
}

#[test]
fn exefs_files_and_hashes() {
    let image = synth::exefs(&[
        (".code", synth::pattern(100, 1)),
        ("icon", synth::pattern(40, 2)),
    ]);
    let fs = ExeFs::parse(&image).unwrap();
    assert_eq!(fs.entries().len(), 2);
    assert_eq!(fs.entries()[0].name, ".code");
    assert_eq!(fs.file("icon").unwrap(), synth::pattern(40, 2).as_slice());
    assert_eq!(fs.hash_ok(".code"), Some(true));
    assert_eq!(fs.file("banner"), None);
    assert_eq!(fs.code(false).unwrap(), synth::pattern(100, 1));
    let mut bad = image.clone();
    bad[0x200] ^= 1;
    assert_eq!(ExeFs::parse(&bad).unwrap().hash_ok(".code"), Some(false));
    let mut over = image;
    over[15] = 0x7F;
    assert!(matches!(ExeFs::parse(&over), Err(Error::Range { .. })));
}

#[test]
fn exheader_fields() {
    let bytes = synth::exheader(&ExHeaderSpec::default());
    let x = ExHeader::parse(&bytes).unwrap();
    assert_eq!(x.system.name, "SYNTH");
    assert!(!x.system.compress_code);
    assert!(x.system.sd_application);
    assert_eq!(x.system.remaster, 3);
    assert_eq!(x.system.text.address, 0x10_0000);
    assert_eq!(x.system.text.pages, 1);
    assert_eq!(x.system.rodata.size, 0x200);
    assert_eq!(x.system.bss_size, 0x80);
    assert_eq!(x.system.stack_size, 0x4000);
    assert_eq!(x.system.dependencies, vec![TitleId(0x0004_0130_0000_3302)]);
    assert_eq!(x.system.save_data_size, 0x80000);
    let l = &x.access.local;
    assert_eq!(l.program_id.kind(), TitleKind::Application);
    assert_eq!(l.program_id.unique_id(), 0x1234);
    assert_eq!(l.services, vec!["fs:USER", "gsp::Gpu", "hid:USER"]);
    assert_eq!(l.priority, 0x30);
    assert_eq!(l.old_mode(), OldMode::Prod);
    assert_eq!(l.new_mode(), NewMode::Prod);
    assert_eq!(l.new_mode().memory(), Some(124 << 20));
    assert_eq!(l.old_mode().memory(), Some(64 << 20));
    assert_eq!(l.resource_limits[0], 0x0900);
    assert_eq!(l.storage.extdata_id, 0x1234);
    assert_eq!(l.storage.fs_access, 0x81);
    assert!(l.cpu_804mhz());
    assert!(!l.l2_cache());
    assert_eq!(x.access.arm9_version, 2);
}

#[test]
fn exheader_kernel_caps_decode() {
    let x = ExHeader::parse(&synth::exheader(&ExHeaderSpec::default())).unwrap();
    let k = &x.access.kernel;
    match k.caps[0] {
        KernelCap::Interrupts(v) => assert_eq!(v.as_slice(), &[0x1A, 0x2B]),
        c => panic!("{c:?}"),
    }
    assert!(k.allows_svc(1));
    assert!(!k.allows_svc(0));
    assert!(k.allows_svc(23));
    assert!(k.allows_svc(24));
    assert!(k.allows_svc(40));
    assert!(!k.allows_svc(27));
    assert!(!k.allows_svc(41));
    assert_eq!(k.release_version(), Some((0x02, 0x22)));
    assert_eq!(k.handle_table_size(), Some(0x200));
    assert_eq!(k.flags().unwrap().0, 0x101);
    assert!(k.flags().unwrap().allow_debug());
    assert_eq!(k.flags().unwrap().memory_type(), 1);
    assert!(k.caps.contains(&KernelCap::MapRange {
        start_page: 0x1F000,
        end_page: 0x1F800,
        read_only: false,
        is_static: true
    }));
    assert!(k.caps.contains(&KernelCap::MapPage {
        page: 0x1FF00,
        read_only: false
    }));
    assert!(k.caps.contains(&KernelCap::MapPage {
        page: 0x1FF01,
        read_only: true
    }));
}

#[test]
fn exheader_rejects_short_input() {
    assert!(matches!(
        ExHeader::parse(&[0; 10]),
        Err(Error::TooShort { .. })
    ));
}

#[test]
fn ncch_cxi_round_trip() {
    let bytes = synth::ncch(&NcchSpec::default());
    let n = Ncch::parse(&bytes).unwrap();
    let h = n.header();
    assert_eq!(h.product_code, "CTR-P-SYNT");
    assert_eq!(h.maker_code, "01");
    assert_eq!(h.program_id, TitleId(0x0004_0000_0012_3400));
    assert!(h.flags.is_executable());
    assert_eq!(h.flags.content_type(), 4);
    assert_eq!(h.flags.unit_size(), 0x200);
    assert_eq!(h.flags.platform(), 1);
    assert_eq!(h.content_size, bytes.len() as u64);
    assert_eq!(n.exheader().unwrap().unwrap().system.name, "SYNTH");
    assert!(n.plain_region().unwrap().unwrap().starts_with(b"[SDK+"));
    let fs = n.exefs().unwrap().unwrap();
    assert_eq!(fs.entries().len(), 2);
    assert_eq!(n.code().unwrap(), NcchSpec::default().code);
    let rf = n.romfs().unwrap().unwrap();
    assert_eq!(rf.file("hello.txt").unwrap().unwrap(), b"hello");
    assert_eq!(
        rf.file("dir/sub/b.bin").unwrap().unwrap(),
        synth::pattern(33, 3).as_slice()
    );
    let c = n.checks().unwrap();
    assert_eq!(c.exheader, Some(true));
    assert_eq!(c.exefs, Some(true));
    assert_eq!(c.romfs, Some(true));
    assert_eq!(c.logo, None);
}

#[test]
fn ncch_compressed_code() {
    let code: Vec<u8> = (0..40)
        .flat_map(|i| synth::pattern(31, (i % 2) as u8))
        .collect();
    let spec = NcchSpec {
        exheader: Some(ExHeaderSpec {
            compress: true,
            ..ExHeaderSpec::default()
        }),
        code: code.clone(),
        ..NcchSpec::default()
    };
    let bytes = synth::ncch(&spec);
    let n = Ncch::parse(&bytes).unwrap();
    assert!(n.exheader().unwrap().unwrap().system.compress_code);
    let raw = n.exefs().unwrap().unwrap().file(".code").unwrap().len();
    assert!(raw < code.len());
    assert_eq!(n.code().unwrap(), code);
}

#[test]
fn ncch_cfa_has_no_code() {
    let spec = NcchSpec {
        exheader: None,
        extra: vec![("icon".to_owned(), synth::smdh(&SmdhSpec::default()))],
        ..NcchSpec::default()
    };
    let bytes = synth::ncch(&spec);
    let n = Ncch::parse(&bytes).unwrap();
    assert!(!n.header().flags.is_executable());
    assert!(n.exheader().unwrap().is_none());
    assert!(n.code().is_err());
}

#[test]
fn ncch_refuses_encrypted_dumps() {
    let spec = NcchSpec {
        flag7: 0,
        ..NcchSpec::default()
    };
    let bytes = synth::ncch(&spec);
    let err = Ncch::parse(&bytes).unwrap_err();
    assert_eq!(err, Error::Encrypted);
    assert!(err.to_string().contains("decrypted dump"));
}

#[test]
fn ncch_notices_ciphertext_behind_the_nocrypto_flag() {
    let mut bytes = synth::ncch(&NcchSpec::default());
    for b in &mut bytes[0x200..0x208] {
        *b = 0x9C;
    }
    let err = Ncch::parse(&bytes).unwrap_err();
    assert_eq!(err, Error::LooksEncrypted("extended header"));
    assert!(err.to_string().contains("decrypted dump"));
}

#[test]
fn ncch_rejects_bad_magic_and_ranges() {
    assert!(Ncch::parse(&[0; 0x200]).is_err());
    let mut bytes = synth::ncch(&NcchSpec::default());
    bytes[0x1A4..0x1A8].copy_from_slice(&0x00FF_FFFFu32.to_le_bytes());
    let n = Ncch::parse(&bytes).unwrap();
    assert!(matches!(n.exefs(), Err(Error::Range { .. })));
}

#[test]
fn cro_header_segments_and_exports() {
    let bytes = synth::cro(&CroSpec::default());
    let c = Cro::parse(&bytes).unwrap();
    assert!(!c.header().fixed);
    assert_eq!(c.name().unwrap(), "synth.cro");
    assert_eq!(c.header().file_size as usize, bytes.len());
    assert_eq!(
        c.header().control_object,
        Some(SegOffset {
            segment: 0,
            offset: 4
        })
    );
    assert_eq!(
        c.header().on_load,
        Some(SegOffset {
            segment: 0,
            offset: 0
        })
    );
    assert_eq!(c.header().on_exit, None);
    let segs = c.segments().unwrap();
    assert_eq!(segs.len(), 3);
    assert_eq!(segs[0].kind, SegmentKind::Text);
    assert_eq!(segs[1].kind, SegmentKind::Data);
    assert_eq!(segs[2].kind, SegmentKind::Bss);
    assert_eq!(
        c.segment_bytes(0).unwrap(),
        CroSpec::default().code.as_slice()
    );
    assert_eq!(c.segment_bytes(2).unwrap(), &[] as &[u8]);
    let ex = c.exports().unwrap();
    assert_eq!(
        ex[0],
        Export::Named {
            name: "exported".to_owned(),
            at: SegOffset {
                segment: 0,
                offset: 8
            }
        }
    );
    assert_eq!(
        ex[1],
        Export::Indexed {
            index: 0,
            at: SegOffset {
                segment: 1,
                offset: 4
            }
        }
    );
    assert_eq!(c.hash_checks().unwrap(), [true; 4]);
}

#[test]
fn cro_imports_and_relocations() {
    let bytes = synth::cro(&CroSpec::default());
    let c = Cro::parse(&bytes).unwrap();
    let mods = c.imports().unwrap();
    assert_eq!(mods.len(), 1);
    assert_eq!(mods[0].name, "other.cro");
    assert_eq!(mods[0].imports.len(), 2);
    assert_eq!(mods[0].imports[0].target, ImportTarget::Indexed(3));
    assert_eq!(mods[0].imports[0].patches[0].kind, RelocKind::Abs32);
    assert_eq!(mods[0].imports[0].patches[0].addend, 4);
    assert_eq!(
        mods[0].imports[1].target,
        ImportTarget::Anonymous(SegOffset {
            segment: 0,
            offset: 4
        })
    );
    let named = c.named_imports().unwrap();
    assert_eq!(named[0].target, ImportTarget::Named("wanted".to_owned()));
    assert_eq!(named[0].patches.len(), 1);
    assert_eq!(named[0].patches[0].kind, RelocKind::Call);
    assert_eq!(
        named[0].patches[0].target,
        SegOffset {
            segment: 0,
            offset: 0x10
        }
    );
    let internal = c.internal_relocs().unwrap();
    assert_eq!(internal.len(), 1);
    assert_eq!(internal[0].segment, 1);
    assert_eq!(internal[0].addend, 0x10);
    assert_eq!(RelocKind::from_byte(42), RelocKind::Prel31);
    assert_eq!(RelocKind::Other(7).byte(), 7);
}

#[test]
fn cro_rejects_bad_input() {
    let mut bytes = synth::cro(&CroSpec::default());
    assert!(Cro::parse(&bytes[..0x84]).is_err());
    let mut bad = bytes.clone();
    bad[0x80] = b'X';
    assert_eq!(Cro::parse(&bad).unwrap_err(), Error::BadMagic("CRO"));
    bytes[0x80 + 0x4C..0x80 + 0x50].copy_from_slice(&1000u32.to_le_bytes());
    assert!(matches!(Cro::parse(&bytes), Err(Error::Range { .. })));
}

#[test]
fn title_ids_classify() {
    let t = TitleId(0x0004_000E_0012_3401);
    assert_eq!(t.kind(), TitleKind::Patch);
    assert_eq!(t.variation(), 1);
    assert_eq!(t.to_string(), "0004000e00123401");
    assert_eq!(Language::from_index(1), Some(Language::English));
    assert_eq!(Language::from_index(12), None);
}
