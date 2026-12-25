//! The NE reader against synthetic modules.

use relift_win16_formats::entry::{self, Entry, EntryFlags, EntryKind};
use relift_win16_formats::header::{ModuleFlags, SegOff};
use relift_win16_formats::reloc::{OsFixup, Reloc, Source, Target};
use relift_win16_formats::resource::{ResId, ResourceType};
use relift_win16_formats::segment::{SegmentFlags, expand_iterated};
use relift_win16_formats::synth::{self, SegmentSpec, Spec};
use relift_win16_formats::{Error, Module, TargetOs};

fn code_with_chain() -> Vec<u8> {
    let mut code = vec![0x90u8; 0x40];
    code[0x10] = 0x9a;
    code[0x11..0x15].copy_from_slice(&[0x21, 0x00, 0xff, 0xff]);
    code[0x20] = 0x9a;
    code[0x21..0x25].copy_from_slice(&[0xff, 0xff, 0x00, 0x00]);
    code
}

fn app() -> Spec {
    let mut s = Spec {
        name: "HELLO".into(),
        description: "relift hello".into(),
        cs_ip: SegOff {
            segment: 1,
            offset: 0,
        },
        ss_sp: SegOff {
            segment: 2,
            offset: 0,
        },
        auto_data: 2,
        imports: vec!["KERNEL".into(), "USER".into()],
        import_names: vec!["MESSAGEBOX".into()],
        resident: vec![("WNDPROC".into(), 1)],
        nonresident: vec![("ABOUTPROC".into(), 3)],
        entries: vec![
            Entry {
                ordinal: 1,
                flags: EntryFlags(EntryFlags::EXPORTED | EntryFlags::SHARED_DATA),
                kind: EntryKind::Fixed { segment: 1 },
                offset: 0x30,
            },
            Entry {
                ordinal: 3,
                flags: EntryFlags(EntryFlags::EXPORTED),
                kind: EntryKind::Moveable { segment: 3 },
                offset: 0x04,
            },
        ],
        ..Spec::default()
    };
    let name = s.import_name_offset(0);
    s.segments = vec![
        SegmentSpec {
            flags: SegmentFlags::PRELOAD | SegmentFlags::READ_ONLY,
            min_alloc: 0,
            data: code_with_chain(),
            relocs: vec![
                Reloc {
                    source: Source::FarAddr,
                    additive: false,
                    offset: 0x11,
                    target: Target::ImportOrdinal {
                        module: 1,
                        ordinal: 91,
                    },
                },
                Reloc {
                    source: Source::FarAddr,
                    additive: true,
                    offset: 0x31,
                    target: Target::ImportName { module: 2, name },
                },
                Reloc {
                    source: Source::Segment,
                    additive: false,
                    offset: 0x3a,
                    target: Target::Internal {
                        segment: 2,
                        offset: 0,
                    },
                },
                Reloc {
                    source: Source::Offset,
                    additive: true,
                    offset: 0x3c,
                    target: Target::Os(OsFixup::Fiwrqq),
                },
                Reloc {
                    source: Source::FarAddr,
                    additive: true,
                    offset: 0x34,
                    target: Target::Moveable { ordinal: 3 },
                },
            ],
        },
        SegmentSpec {
            flags: SegmentFlags::DATA | SegmentFlags::MOVEABLE | SegmentFlags::PRELOAD,
            min_alloc: 0x200,
            data: b"data".to_vec(),
            relocs: Vec::new(),
        },
        SegmentSpec {
            flags: SegmentFlags::MOVEABLE | SegmentFlags::DISCARDABLE,
            min_alloc: 0x100,
            data: Vec::new(),
            relocs: Vec::new(),
        },
    ];
    s.resources = vec![
        synth::resource(ResId::Number(6), ResId::Number(1), b"\x05Hello"),
        synth::resource(ResId::Number(4), ResId::Name(b"MAINMENU".to_vec()), b"menu"),
        synth::resource(
            ResId::Name(b"WAVE".to_vec()),
            ResId::Number(7),
            &[1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17],
        ),
        synth::resource(ResId::Number(6), ResId::Number(2), b"\x02Hi"),
    ];
    s
}

#[test]
fn header_and_names_read_back() {
    let m = synth::module(&app());
    assert_eq!(m.mz.new_header, 0x40);
    assert_eq!(m.header.target_os, TargetOs::Windows);
    assert_eq!(m.header.windows_version, 0x030a);
    assert!(m.header.flags.has(ModuleFlags::MULTIPLEDATA));
    assert_eq!(m.header.flags.app_type(), 3);
    assert_eq!(m.header.auto_data, 2);
    assert_eq!(
        m.header.cs_ip,
        SegOff {
            segment: 1,
            offset: 0
        }
    );
    assert_eq!(m.name().as_deref(), Some("HELLO"));
    assert_eq!(m.description().as_deref(), Some("relift hello"));
    assert_eq!(m.ordinal_of("wndproc"), Some(1));
    assert_eq!(m.ordinal_of("ABOUTPROC"), Some(3));
    assert_eq!(m.ordinal_of("MISSING"), None);
    assert_eq!(m.module_ref(1).as_deref(), Some("KERNEL"));
    assert_eq!(m.module_ref(2).as_deref(), Some("USER"));
    assert_eq!(m.module_ref(3), None);
    assert_eq!(m.header.shift(), 4);
}

#[test]
fn segments_and_relocations_read_back() {
    let spec = app();
    let m = synth::module(&spec);
    assert_eq!(m.segments.len(), 3);
    let code = &m.segments[0];
    assert!(code.flags.is_code());
    assert!(code.flags.has(SegmentFlags::RELOCS));
    assert_eq!(code.data, code_with_chain());
    assert_eq!(code.relocs, spec.segments[0].relocs);
    let data = &m.segments[1];
    assert!(!data.flags.is_code());
    assert_eq!(data.image(2).unwrap().len(), 0x200);
    let empty = &m.segments[2];
    assert_eq!(empty.sector, 0);
    assert_eq!(empty.file_len(), 0);
    assert_eq!(empty.image(3).unwrap(), vec![0; 0x100]);
    let imp = m.import_of(&code.relocs[0]).unwrap();
    assert_eq!(imp, ("KERNEL".into(), "@91".into()));
    let imp = m.import_of(&code.relocs[1]).unwrap();
    assert_eq!(imp, ("USER".into(), "MESSAGEBOX".into()));
    assert_eq!(m.import_of(&code.relocs[2]), None);
}

#[test]
fn chains_follow_links_and_additive_records_do_not() {
    let m = synth::module(&app());
    let code = &m.segments[0];
    let image = code.image(1).unwrap();
    assert_eq!(code.relocs[0].locations(&image).unwrap(), vec![0x11, 0x21]);
    assert_eq!(code.relocs[1].locations(&image).unwrap(), vec![0x31]);
    let mut looped = image.clone();
    looped[0x21..0x23].copy_from_slice(&0x11u16.to_le_bytes());
    assert_eq!(
        code.relocs[0].locations(&looped),
        Err(Error::BadChain { at: 0x11 })
    );
    let mut out = image;
    out[0x21..0x23].copy_from_slice(&0x3fu16.to_le_bytes());
    assert_eq!(
        code.relocs[0].locations(&out),
        Err(Error::BadChain { at: 0x3f })
    );
}

#[test]
fn entries_read_back_with_gaps_and_constants() {
    let es = vec![
        Entry {
            ordinal: 2,
            flags: EntryFlags(1),
            kind: EntryKind::Fixed { segment: 1 },
            offset: 0x10,
        },
        Entry {
            ordinal: 3,
            flags: EntryFlags(1),
            kind: EntryKind::Fixed { segment: 1 },
            offset: 0x20,
        },
        Entry {
            ordinal: 300,
            flags: EntryFlags(0x0b),
            kind: EntryKind::Constant,
            offset: 0xa000,
        },
        Entry {
            ordinal: 301,
            flags: EntryFlags(1),
            kind: EntryKind::Moveable { segment: 2 },
            offset: 0x44,
        },
    ];
    let b = entry::write(&es);
    assert_eq!(&b[..2], &[1, 0]);
    assert_eq!(entry::parse(&b).unwrap(), es);
    assert_eq!(es[2].flags.param_words(), 1);
    assert!(es[2].flags.shared_data());
    let mut bad = b.clone();
    let at = bad.iter().rposition(|&x| x == 0xcd).unwrap();
    bad[at] = 0x90;
    assert_eq!(entry::parse(&bad), Err(Error::BadMoveableEntry(301)));
    assert_eq!(
        entry::parse(&b[..b.len() - 3]),
        Err(Error::Truncated("entry table"))
    );
}

#[test]
fn resources_group_by_type_and_read_back() {
    let spec = app();
    let m = synth::module(&spec);
    assert_eq!(m.resources.shift, 4);
    assert_eq!(m.resources.resources.len(), 4);
    let s1 = m
        .resources
        .find(&ResId::Number(6), &ResId::Number(1))
        .unwrap();
    assert_eq!(&s1.data[..6], b"\x05Hello");
    assert_eq!(s1.data.len(), 16);
    assert_eq!(s1.predefined(), Some(ResourceType::String));
    let menu = m
        .resources
        .find(&ResId::Number(4), &ResId::Name(b"MAINMENU".to_vec()))
        .unwrap();
    assert_eq!(&menu.data[..4], b"menu");
    let wave = m
        .resources
        .find(&ResId::Name(b"WAVE".to_vec()), &ResId::Number(7))
        .unwrap();
    assert_eq!(wave.data.len(), 32);
    assert_eq!(wave.predefined(), None);
    assert_eq!(wave.id.text(), "7");
    assert_eq!(wave.kind.text(), "WAVE");
}

#[test]
fn iterated_data_expands() {
    let mut rec = Vec::new();
    rec.extend_from_slice(&3u16.to_le_bytes());
    rec.extend_from_slice(&2u16.to_le_bytes());
    rec.extend_from_slice(b"ab");
    rec.extend_from_slice(&1u16.to_le_bytes());
    rec.extend_from_slice(&1u16.to_le_bytes());
    rec.push(b'c');
    assert_eq!(expand_iterated(&rec, 1).unwrap(), b"abababc");
    rec.truncate(rec.len() - 1);
    assert_eq!(expand_iterated(&rec, 1), Err(Error::BadIteration(1)));
}

#[test]
fn bad_files_fail_cleanly() {
    let good = synth::bytes(&app());
    assert_eq!(Module::parse(&good[..10]), Err(Error::TooShort(10)));
    let mut b = good.clone();
    b[0] = b'X';
    assert_eq!(Module::parse(&b), Err(Error::NotMz));
    let mut b = good.clone();
    b[0x40] = b'P';
    assert_eq!(Module::parse(&b), Err(Error::NotNe(*b"PE")));
    let mut b = good.clone();
    b[0x3c..0x40].copy_from_slice(&0x10_0000u32.to_le_bytes());
    assert_eq!(
        Module::parse(&b),
        Err(Error::NewHeaderOutOfRange(0x10_0000))
    );
    let m = Module::parse(&good).unwrap();
    let seg = 0x40 + usize::from(m.header.segment_table);
    let mut b = good.clone();
    b[seg..seg + 2].copy_from_slice(&0xfff0u16.to_le_bytes());
    assert_eq!(Module::parse(&b), Err(Error::SegmentOutOfRange(1)));
    let start = usize::from(m.segments[0].sector) << 4;
    let first = start + m.segments[0].data.len() + 2;
    let mut b = good.clone();
    b[first] = 7;
    assert_eq!(
        Module::parse(&b),
        Err(Error::RelocSource {
            segment: 1,
            source: 7
        })
    );
    let mut b = good;
    b[first + 1] = 0x80;
    assert_eq!(
        Module::parse(&b),
        Err(Error::RelocFlags {
            segment: 1,
            flags: 0x80
        })
    );
}

#[test]
fn a_library_without_resources_or_imports_reads() {
    let s = Spec {
        flags: ModuleFlags::LIBRARY | ModuleFlags::SINGLEDATA,
        name: "SYNTHLIB".into(),
        segments: vec![SegmentSpec {
            data: vec![0xcb],
            ..SegmentSpec::default()
        }],
        entries: vec![Entry {
            ordinal: 1,
            flags: EntryFlags(1),
            kind: EntryKind::Fixed { segment: 1 },
            offset: 0,
        }],
        resident: vec![("WEP".into(), 1)],
        ..Spec::default()
    };
    let m = synth::module(&s);
    assert!(m.header.flags.has(ModuleFlags::LIBRARY));
    assert!(m.resources.resources.is_empty());
    assert!(m.module_refs.is_empty());
    assert_eq!(m.entry(1).unwrap().offset, 0);
    assert_eq!(m.ordinal_of("WEP"), Some(1));
    assert_eq!(synth::bytes(&s), synth::bytes(&s));
}
