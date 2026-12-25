use crate::common::*;
use relift_wince_formats::pe::{
    Cpu, Error, Family, Image, ImportRef, MACHINE_ARMNT, Options, Pdata, RelocKind, ResId,
};

#[test]
fn reads_every_field_of_a_sample_image() {
    let bytes = build_pe(&sample());
    let img = Image::parse(&bytes).unwrap();
    assert_eq!(img.cpu, Cpu::Arm);
    assert_eq!(img.subsystem, 9);
    assert_eq!(img.subsystem_version, (4, 20));
    assert_eq!(img.ce_version(), (4, 20));
    assert!(!img.is_dll);
    assert_eq!(img.image_base, BASE);
    assert_eq!(img.entry, TEXT);
    assert_eq!(img.size_of_image, 0x6000);
    let names: Vec<&str> = img.sections.iter().map(|s| s.name.as_str()).collect();
    assert_eq!(names, [".text", ".rdata", ".pdata", ".reloc", ".rsrc"]);
    assert!(img.sections[0].is_code());
    assert!(img.sections[0].is_readable());
    assert!(!img.sections[0].is_writable());
    assert!(img.sections[3].flags & 0x0200_0000 != 0);
}

#[test]
fn imports_keep_ordinals_and_names_per_dll() {
    let bytes = build_pe(&sample());
    let img = Image::parse(&bytes).unwrap();
    assert_eq!(img.imports.len(), 2);
    assert_eq!(img.imports[0].name, "coredll.dll");
    assert_eq!(
        img.imports[0].entries,
        [
            ImportRef::Ordinal(1),
            ImportRef::Ordinal(0x21A),
            ImportRef::Name {
                hint: 7,
                name: "GetTickCount".into()
            }
        ]
    );
    assert_eq!(img.imports[1].name, "gx.dll");
    assert_eq!(img.imports[1].entries.len(), 1);
    assert!(img.imports[0].iat_rva >= RDATA);
}

#[test]
fn exports_have_ordinals_names_rvas_and_forwarders() {
    let bytes = build_pe(&sample());
    let img = Image::parse(&bytes).unwrap();
    let ex = img.exports.as_ref().unwrap();
    assert_eq!(ex.dll_name.as_deref(), Some("game.dll"));
    assert_eq!(ex.ordinal_base, 1);
    assert_eq!(ex.entries.len(), 3);
    assert_eq!(ex.entries[0].name.as_deref(), Some("Start"));
    assert_eq!(ex.entries[0].rva, Some(TEXT + 4));
    assert_eq!(ex.entries[1].name, None);
    assert_eq!(ex.entries[1].ordinal, 2);
    assert_eq!(ex.entries[2].forwarder.as_deref(), Some("coredll.Sleep"));
    assert_eq!(ex.entries[2].rva, None);
}

#[test]
fn relocations_decode_arm_kinds_and_highadj_pairs() {
    let bytes = build_pe(&sample());
    let img = Image::parse(&bytes).unwrap();
    assert_eq!(img.relocs.len(), 1);
    let b = &img.relocs[0];
    assert_eq!(b.page, TEXT);
    assert_eq!(b.entries[0].kind, RelocKind::HighLow);
    assert_eq!(b.entries[1].kind, RelocKind::ArmMov32);
    assert_eq!(b.entries[1].offset, 0x14);
    assert_eq!(b.entries[2].kind, RelocKind::HighAdj);
    assert_eq!(b.entries[2].param, Some(0x1234));
}

#[test]
fn relocation_numbers_follow_the_machine() {
    use relift_wince_formats::pe::Family;
    assert_eq!(RelocKind::from_raw(5, Family::Mips), RelocKind::MipsJmpAddr);
    assert_eq!(
        RelocKind::from_raw(9, Family::Mips),
        RelocKind::Mips16JmpAddr
    );
    assert_eq!(RelocKind::from_raw(7, Family::Arm), RelocKind::ThumbMov32);
    assert_eq!(RelocKind::from_raw(5, Family::Sh), RelocKind::Other(5));
    for raw in 0..16u8 {
        for fam in [Family::Arm, Family::Mips, Family::Sh] {
            assert_eq!(RelocKind::from_raw(raw, fam).raw(), raw);
        }
    }
}

#[test]
fn pdata_has_the_ce_shape() {
    let bytes = build_pe(&sample());
    let img = Image::parse(&bytes).unwrap();
    assert_eq!(
        img.pdata[0],
        Pdata {
            begin: BASE + TEXT,
            prolog_len: 8,
            func_len: 0x10,
            is_32bit: true,
            exception: true
        }
    );
    assert!(!img.pdata[1].exception);
    assert_eq!(img.pdata[0].end(Cpu::Arm), Some(BASE + TEXT + 0x40));
    let thumb = Pdata {
        is_32bit: false,
        ..img.pdata[0]
    };
    assert_eq!(thumb.end(Cpu::Thumb), Some(BASE + TEXT + 0x20));
    assert_eq!(img.pdata[0].end(Cpu::Sh3), Some(BASE + TEXT + 0x20));
}

#[test]
fn resources_walk_to_type_name_lang() {
    let bytes = build_pe(&sample());
    let img = Image::parse(&bytes).unwrap();
    assert_eq!(img.resources.len(), 2);
    let named = &img.resources[0];
    assert_eq!(named.kind, ResId::Name("DATA".into()));
    assert_eq!(named.name, ResId::Id(1));
    assert_eq!(named.lang, ResId::Id(0x409));
    assert_eq!(named.size, 5);
    assert_eq!(named.codepage, 1252);
    assert_eq!(img.bytes_at(named.rva, 5).unwrap(), b"blob!");
    let id = &img.resources[1];
    assert_eq!(id.kind, ResId::Id(6));
    assert_eq!(img.bytes_at(id.rva, id.size as usize).unwrap(), b"strings");
}

#[test]
fn tls_directory_is_read() {
    let bytes = build_pe(&sample());
    let img = Image::parse(&bytes).unwrap();
    let t = img.tls.unwrap();
    assert_eq!(t.start, BASE + RDATA);
    assert_eq!(t.end, BASE + RDATA + 8);
    assert_eq!(t.index_addr, BASE + RDATA + 0x10);
}

#[test]
fn load_maps_sections_at_their_rvas() {
    let mut spec = sample();
    spec.text = (0..0x40u8).collect();
    let bytes = build_pe(&spec);
    let img = Image::parse(&bytes).unwrap();
    let mapped = img.load().unwrap();
    assert_eq!(mapped.len(), 0x6000);
    assert_eq!(&mapped[..2], b"MZ");
    assert_eq!(&mapped[TEXT as usize..TEXT as usize + 0x40], &spec.text[..]);
    assert_eq!(mapped[TEXT as usize + 0x40], 0);
    assert_eq!(img.rva_to_offset(TEXT).unwrap(), HEADERS);
    assert!(img.rva_to_offset(0x5FFF0).is_none());
}

#[test]
fn every_ce_machine_maps_and_round_trips() {
    let table: [(u16, Cpu, Family, &str); 12] = [
        (0x1C0, Cpu::Arm, Family::Arm, "ARM"),
        (0x1C2, Cpu::Thumb, Family::Arm, "ARM Thumb"),
        (0x162, Cpu::MipsR3000, Family::Mips, "MIPS R3000"),
        (0x166, Cpu::MipsR4000, Family::Mips, "MIPS R4000"),
        (0x169, Cpu::MipsV2, Family::Mips, "MIPS WCE v2"),
        (0x266, Cpu::Mips16, Family::Mips, "MIPS16"),
        (0x366, Cpu::MipsFpu, Family::Mips, "MIPS FPU"),
        (0x466, Cpu::MipsFpu16, Family::Mips, "MIPS16 FPU"),
        (0x1A2, Cpu::Sh3, Family::Sh, "SH-3"),
        (0x1A3, Cpu::Sh3Dsp, Family::Sh, "SH-3 DSP"),
        (0x1A4, Cpu::Sh3E, Family::Sh, "SH-3E"),
        (0x1A6, Cpu::Sh4, Family::Sh, "SH-4"),
    ];
    for (machine, cpu, family, name) in table {
        let spec = Spec {
            machine,
            ..Spec::default()
        };
        let bytes = build_pe(&spec);
        let img = Image::parse(&bytes).unwrap();
        assert_eq!(img.cpu, cpu);
        assert_eq!(cpu.machine(), machine);
        assert_eq!(cpu.family(), family);
        assert_eq!(cpu.name(), name);
    }
}

#[test]
fn desktop_and_unknown_machines_are_named_errors() {
    for (machine, want) in [
        (MACHINE_ARMNT, Error::NotCe { machine: 0x1C4 }),
        (0x14C, Error::UnsupportedMachine { machine: 0x14C }),
        (0x8664, Error::UnsupportedMachine { machine: 0x8664 }),
    ] {
        let bytes = build_pe(&Spec {
            machine,
            ..Spec::default()
        });
        assert_eq!(Image::parse(&bytes).unwrap_err(), want);
    }
}

#[test]
fn subsystem_must_be_ce_unless_allowed() {
    for sub in [2u16, 3] {
        let bytes = build_pe(&Spec {
            subsystem: sub,
            ..Spec::default()
        });
        assert_eq!(
            Image::parse(&bytes).unwrap_err(),
            Error::UnsupportedSubsystem { subsystem: sub }
        );
        let ok = Image::parse_with(
            &bytes,
            Options {
                allow_desktop_subsystems: true,
            },
        )
        .unwrap();
        assert_eq!(ok.subsystem, sub);
    }
    let bytes = build_pe(&Spec {
        subsystem: 1,
        ..Spec::default()
    });
    let opt = Options {
        allow_desktop_subsystems: true,
    };
    assert_eq!(
        Image::parse_with(&bytes, opt).unwrap_err(),
        Error::UnsupportedSubsystem { subsystem: 1 }
    );
}

#[test]
fn dll_flag_is_read() {
    let bytes = build_pe(&Spec {
        dll: true,
        ..sample()
    });
    assert!(Image::parse(&bytes).unwrap().is_dll);
}

#[test]
fn pe32_plus_is_not_pe32() {
    let mut bytes = build_pe(&Spec::default());
    bytes[0x80 + 24..0x80 + 26].copy_from_slice(&0x20Bu16.to_le_bytes());
    assert_eq!(
        Image::parse(&bytes).unwrap_err(),
        Error::NotPe32 { magic: 0x20B }
    );
}

#[test]
fn malformed_headers_are_named_errors() {
    assert!(matches!(Image::parse(b""), Err(Error::Header(_))));
    assert!(matches!(Image::parse(b"MZ"), Err(Error::Header(_))));
    let good = build_pe(&Spec::default());
    let mut bad = good.clone();
    bad[0] = b'X';
    assert!(matches!(Image::parse(&bad), Err(Error::Header(_))));
    let mut bad = good.clone();
    bad[0x80] = b'Q';
    assert!(matches!(Image::parse(&bad), Err(Error::Header(_))));
    assert!(matches!(Image::parse(&good[..0x90]), Err(Error::Header(_))));
}

#[test]
fn import_directory_outside_its_section_is_refused() {
    let mut bytes = build_pe(&sample());
    let dir = 0x80 + 24 + 96 + 8;
    bytes[dir..dir + 4].copy_from_slice(&0x7000_0000u32.to_le_bytes());
    let err = Image::parse(&bytes).unwrap_err();
    assert!(
        matches!(
            err,
            Error::Directory {
                name: "imports",
                ..
            }
        ),
        "{err}"
    );
}

#[test]
fn bad_relocation_blocks_are_named_errors() {
    let mut spec = sample();
    spec.relocs = vec![(TEXT, vec![(3, 0x10, None)])];
    let mut bytes = build_pe(&spec);
    let img = Image::parse(&bytes).unwrap();
    let reloc = img.sections.iter().find(|s| s.name == ".reloc").unwrap();
    let off = reloc.raw_offset as usize;
    bytes[off + 4..off + 8].copy_from_slice(&3u32.to_le_bytes());
    let err = Image::parse(&bytes).unwrap_err();
    assert_eq!(
        err,
        Error::Directory {
            name: "relocations",
            reason: "block size is wrong"
        }
    );
    let mut bytes = build_pe(&spec);
    bytes[off..off + 4].copy_from_slice(&0x0F00_0000u32.to_le_bytes());
    let err = Image::parse(&bytes).unwrap_err();
    assert_eq!(
        err,
        Error::Directory {
            name: "relocations",
            reason: "entry is outside the image"
        }
    );
}

#[test]
fn pdata_outside_the_image_or_misaligned_is_refused() {
    let mut spec = sample();
    spec.pdata = vec![(0x10, 0)];
    assert_eq!(
        Image::parse(&build_pe(&spec)).unwrap_err(),
        Error::Directory {
            name: "pdata",
            reason: "function begins outside the image"
        }
    );
    let mut bytes = build_pe(&sample());
    let dir = 0x80 + 24 + 96 + 3 * 8 + 4;
    bytes[dir..dir + 4].copy_from_slice(&13u32.to_le_bytes());
    assert_eq!(
        Image::parse(&bytes).unwrap_err(),
        Error::Directory {
            name: "pdata",
            reason: "size is not a multiple of 8"
        }
    );
}

#[test]
fn huge_images_are_refused_before_mapping() {
    let mut bytes = build_pe(&Spec::default());
    let at = 0x80 + 24 + 56;
    bytes[at..at + 4].copy_from_slice(&0x4000_0000u32.to_le_bytes());
    assert_eq!(
        Image::parse(&bytes).unwrap_err(),
        Error::Limit {
            what: "image bytes"
        }
    );
}

#[test]
fn errors_print_readably() {
    let e = Error::NotCe { machine: 0x1C4 };
    assert!(e.to_string().contains("0x1c4"));
    let e = Error::UnsupportedSubsystem { subsystem: 2 };
    assert!(e.to_string().contains("subsystem 2"));
}
