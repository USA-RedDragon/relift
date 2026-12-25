//! The database reader against synthetic databases.

use relift_palm_formats::app::{ARMC_UPPER, CODE};
use relift_palm_formats::category::{self, CategoryInfo};
use relift_palm_formats::code::{JumpTable, Pref};
use relift_palm_formats::data0::{self, expand};
use relift_palm_formats::date::EPOCH_1904_TO_1970;
use relift_palm_formats::synth;
use relift_palm_formats::{
    App, Attributes, Code0, Data0, Database, Entries, Epoch, Error, FourCc, HEADER_LEN, JumpEntry,
    Kind, PalmDate, PqaHeader, RecordAttributes, Region,
};

fn set32(b: &mut [u8], at: usize, v: u32) {
    b[at..at + 4].copy_from_slice(&v.to_be_bytes());
}

fn set16(b: &mut [u8], at: usize, v: u16) {
    b[at..at + 2].copy_from_slice(&v.to_be_bytes());
}

fn memo() -> Database {
    synth::records(
        "SynthMemoDB",
        b"DATA",
        b"SyNt",
        &[(b"first", 0), (b"second record", 3), (b"", 15)],
    )
}

#[test]
fn record_database_round_trips() {
    let db = memo();
    let bytes = synth::database(&db);
    assert_eq!(bytes.len(), HEADER_LEN + 3 * 8 + 2 + 5 + 13);
    let back = Database::parse(&bytes).expect("a valid database");
    assert_eq!(back, db);
    assert_eq!(synth::database(&back), bytes);
    assert_eq!(back.kind(), Kind::Records);
    assert_eq!(back.header.name_text(), "SynthMemoDB");
    assert_eq!(back.header.kind, FourCc::new(b"DATA"));
    assert_eq!(back.header.creator.to_string(), "SyNt");
    let r = back.records();
    assert_eq!(r[1].data, b"second record");
    assert_eq!(r[1].attributes.category(), 3);
    assert_eq!(r[2].attributes.category(), 15);
    assert!(r[2].data.is_empty());
    assert_eq!(r[0].unique_id, 1);
    assert!(back.resources().is_empty());
    let layout = Database::layout(&bytes).expect("a valid layout");
    assert_eq!(layout.gap, 2);
    assert_eq!(layout.list_end, HEADER_LEN + 24);
    assert_eq!(layout.entries[2].len, 0);
}

#[test]
fn record_attributes_and_unique_ids() {
    let mut db = memo();
    if let Entries::Records(r) = &mut db.entries {
        r[0].attributes = RecordAttributes(0xF5);
        r[0].unique_id = 0x00AB_CDEF;
    }
    let back = Database::parse(&synth::database(&db)).expect("a valid database");
    let a = back.records()[0].attributes;
    assert_eq!(a.names(), ["delete", "dirty", "busy", "secret"]);
    assert_eq!(a.category(), 5);
    assert!(a.has(RecordAttributes::SECRET));
    assert_eq!(back.records()[0].unique_id, 0x00AB_CDEF);
}

#[test]
fn every_attribute_flag_is_named() {
    let all = Attributes(0xFFFF);
    assert_eq!(all.names().len(), 13);
    assert_eq!(all.unknown(), 0x7000);
    let a = Attributes(Attributes::BACKUP | Attributes::LAUNCHABLE_DATA | Attributes::OPEN);
    assert_eq!(a.names(), ["backup", "launchable-data", "open"]);
    assert_eq!(a.unknown(), 0);
    let mut db = memo();
    db.header.attributes = Attributes(0x8FFE);
    let back = Database::parse(&synth::database(&db)).expect("a valid database");
    assert_eq!(back.header.attributes, Attributes(0x8FFE));
}

#[test]
fn resource_database_round_trips() {
    let db = synth::app("Synth App", b"SyAp");
    let bytes = synth::database(&db);
    let back = Database::parse(&bytes).expect("a valid database");
    assert_eq!(back, db);
    assert_eq!(synth::database(&back), bytes);
    assert_eq!(back.kind(), Kind::Application);
    assert!(back.header.attributes.has(Attributes::RESOURCE_DB));
    assert!(back.records().is_empty());
    assert_eq!(back.resources().len(), 11);
    assert_eq!(back.resource(CODE, 1).expect("code 1").data.len(), 4);
    let layout = Database::layout(&bytes).expect("a valid layout");
    assert_eq!(layout.list_end, HEADER_LEN + 11 * 10);
}

#[test]
fn database_kinds() {
    for (k, want) in [
        (b"libr", Kind::Library),
        (b"panl", Kind::Panel),
        (b"ovly", Kind::Overlay),
        (b"DATA", Kind::Resources),
    ] {
        let db = synth::resources("k", k, b"SyNt", &[]);
        let back = Database::parse(&synth::database(&db)).expect("a valid database");
        assert_eq!(back.kind(), want);
    }
    let pqa_type_other_creator = synth::records("p", b"pqa ", b"SyNt", &[]);
    assert_eq!(pqa_type_other_creator.kind(), Kind::Records);
    assert_eq!(Kind::Pqa.name(), "pqa");
}

#[test]
fn empty_databases() {
    let db = synth::records("Empty", b"DATA", b"SyNt", &[]);
    let bytes = synth::database(&db);
    assert_eq!(bytes.len(), HEADER_LEN + 2);
    let back = Database::parse(&bytes).expect("a valid database");
    assert!(back.entries.is_empty());
    assert_eq!(back, db);
    let bare = synth::database_with_gap(&db, 0);
    assert_eq!(bare.len(), HEADER_LEN);
    assert_eq!(Database::parse(&bare).expect("a valid database"), db);
    let res = synth::resources("Empty", b"appl", b"SyNt", &[]);
    let back = Database::parse(&synth::database(&res)).expect("a valid database");
    assert_eq!(back.entries, Entries::Resources(Vec::new()));
}

#[test]
fn app_info_and_sort_info_blocks() {
    let mut db = synth::with_categories(memo(), &["Unfiled", "Business", "Personal"], b"tail");
    db.sort_info = Some(vec![9, 8, 7, 6]);
    let bytes = synth::database(&db);
    let back = Database::parse(&bytes).expect("a valid database");
    assert_eq!(back, db);
    assert_eq!(synth::database(&back), bytes);
    let layout = Database::layout(&bytes).expect("a valid layout");
    assert_eq!(layout.app_info.expect("app info").len, category::LEN + 4);
    assert_eq!(layout.sort_info.expect("sort info").len, 4);
    let (cat, rest) =
        CategoryInfo::parse(back.app_info.as_deref().expect("app info")).expect("a category block");
    assert_eq!(rest, b"tail");
    assert_eq!(cat.name(0), "Unfiled");
    assert_eq!(cat.name(2), "Personal");
    assert_eq!(cat.name(3), "");
    assert_eq!(cat.name(99), "");
    assert_eq!(cat.ids[15], 15);
    assert_eq!(cat.last_unique_id, 15);
    assert_eq!(cat.to_bytes().len(), 276);
    let only_sort = Database {
        app_info: None,
        ..db.clone()
    };
    assert_eq!(
        Database::parse(&synth::database(&only_sort)).expect("valid"),
        only_sort
    );
}

#[test]
fn category_block_fields() {
    let mut c = CategoryInfo::with_names(&["A long category name"]);
    c.renamed = 0x8001;
    c.pad = 0x5A;
    let b = c.to_bytes();
    assert_eq!(&b[..2], &[0x80, 0x01]);
    assert_eq!(&b[2..18], b"A long category\0");
    let (back, rest) = CategoryInfo::parse(&b).expect("a category block");
    assert_eq!(back, c);
    assert!(rest.is_empty());
    assert_eq!(
        CategoryInfo::parse(&b[..275]),
        Err(Error::CategoryTooShort(275))
    );
}

#[test]
fn dates_and_the_1970_quirk() {
    let palm = PalmDate(0xB8E0_0000);
    assert_eq!(palm.epoch(), Some(Epoch::Palm1904));
    assert_eq!(palm.unix_seconds(), Some(0xB8E0_0000 - EPOCH_1904_TO_1970));
    assert_eq!(
        PalmDate(EPOCH_1904_TO_1970 as u32 + 946_684_800).text(),
        "2000-01-01 00:00:00"
    );
    let unix = PalmDate(946_684_800);
    assert_eq!(unix.epoch(), Some(Epoch::Unix1970));
    assert_eq!(unix.text(), "2000-01-01 00:00:00");
    assert_eq!(PalmDate(0).epoch(), None);
    assert_eq!(PalmDate(0).text(), "never");
    assert_eq!(PalmDate(0x8000_0000).text(), "1972-01-19 03:14:08");
    assert_eq!(PalmDate(0xFFFF_FFFF).text(), "2040-02-06 06:28:15");
    assert_eq!(
        PalmDate::from_unix(946_684_800),
        Some(PalmDate(EPOCH_1904_TO_1970 as u32 + 946_684_800))
    );
    assert_eq!(PalmDate::from_unix(0), None);
    assert_eq!(PalmDate::from_unix(5_000_000_000), None);
    let mut db = memo();
    db.header.created = unix;
    db.header.backed_up = PalmDate(0xC000_0000);
    let back = Database::parse(&synth::database(&db)).expect("a valid database");
    assert_eq!(back.header.created.epoch(), Some(Epoch::Unix1970));
    assert_eq!(back.header.backed_up, PalmDate(0xC000_0000));
}

#[test]
fn header_fields_land_at_their_offsets() {
    let mut db = memo();
    db.header.version = 0x0102;
    db.header.modification_number = 0x0A0B_0C0D;
    db.header.unique_id_seed = 0x0011_2233;
    db.app_info = Some(vec![1, 2]);
    let b = synth::database(&db);
    assert_eq!(&b[34..36], &[1, 2]);
    assert_eq!(&b[48..52], &[0x0A, 0x0B, 0x0C, 0x0D]);
    assert_eq!(
        u32::from_be_bytes([b[52], b[53], b[54], b[55]]),
        (HEADER_LEN + 24 + 2) as u32
    );
    assert_eq!(&b[56..60], &[0; 4]);
    assert_eq!(&b[60..64], b"DATA");
    assert_eq!(&b[64..68], b"SyNt");
    assert_eq!(&b[68..72], &[0x00, 0x11, 0x22, 0x33]);
    assert_eq!(&b[72..76], &[0; 4]);
    assert_eq!(&b[76..78], &[0, 3]);
    let n = synth::records("x", b"DATA", b"SyNt", &[]).header;
    assert_eq!(n.name_text(), "x");
    let long = relift_palm_formats::Header::named(
        &"n".repeat(40),
        FourCc::new(b"DATA"),
        FourCc::new(b"SyNt"),
    );
    assert_eq!(long.name_text().len(), 31);
    assert_eq!(long.name[31], 0);
    assert_eq!(format!("{:?}", FourCc::new(b"pqa ")), "'pqa '");
    assert_eq!(FourCc([0, 1, 2, 3]).to_string(), "0x00010203");
}

#[test]
fn malformed_headers() {
    let good = synth::database(&memo());
    assert_eq!(Database::parse(&good[..77]), Err(Error::TooShort(77)));
    assert_eq!(Database::parse(&[]), Err(Error::TooShort(0)));
    let mut b = good.clone();
    b[..32].fill(b'A');
    assert_eq!(Database::parse(&b), Err(Error::NameNotTerminated));
    let mut b = good.clone();
    set32(&mut b, 72, 0x1234);
    assert_eq!(Database::parse(&b), Err(Error::NextRecordList(0x1234)));
    let mut b = good.clone();
    set16(&mut b, 76, 40);
    assert_eq!(
        Database::parse(&b),
        Err(Error::ListTruncated {
            count: 40,
            need: HEADER_LEN + 320,
            len: good.len()
        })
    );
}

#[test]
fn malformed_offsets() {
    let good = synth::database(&memo());
    let first = HEADER_LEN;
    let mut b = good.clone();
    set32(&mut b, first, 10);
    assert_eq!(
        Database::parse(&b),
        Err(Error::InHeader {
            region: Region::Record(0),
            offset: 10
        })
    );
    let mut b = good.clone();
    set32(&mut b, first + 8, 0xFFFF);
    assert_eq!(
        Database::parse(&b),
        Err(Error::OutOfRange {
            region: Region::Record(1),
            offset: 0xFFFF,
            len: good.len()
        })
    );
    let mut b = good.clone();
    let r0 = u32::from_be_bytes([b[first], b[first + 1], b[first + 2], b[first + 3]]);
    set32(&mut b, first + 16, r0 + 1);
    let r1 = u32::from_be_bytes([b[first + 8], b[first + 9], b[first + 10], b[first + 11]]);
    assert_eq!(
        Database::parse(&b),
        Err(Error::Overlap {
            region: Region::Record(2),
            offset: r0 + 1,
            previous: r1
        })
    );
    let mut b = good.clone();
    set32(&mut b, 52, 0x40);
    assert_eq!(
        Database::parse(&b),
        Err(Error::InHeader {
            region: Region::AppInfo,
            offset: 0x40
        })
    );
    let mut b = good.clone();
    set32(&mut b, 56, 0x1_0000);
    assert!(matches!(
        Database::parse(&b),
        Err(Error::OutOfRange {
            region: Region::SortInfo,
            ..
        })
    ));
    let res = synth::database(&synth::app("A", b"SyAp"));
    let mut b = res.clone();
    set32(&mut b, HEADER_LEN + 6, 3);
    assert_eq!(
        Database::parse(&b),
        Err(Error::InHeader {
            region: Region::Resource(0),
            offset: 3
        })
    );
    let at_end = good.len() as u32;
    let mut b = good.clone();
    set32(&mut b, first + 16, at_end);
    let db = Database::parse(&b).expect("an empty record at the end is valid");
    assert!(db.records()[2].data.is_empty());
}

#[test]
fn errors_print() {
    for e in [
        Error::TooShort(1),
        Error::NameNotTerminated,
        Error::NextRecordList(1),
        Error::ListTruncated {
            count: 1,
            need: 2,
            len: 3,
        },
        Error::InHeader {
            region: Region::AppInfo,
            offset: 1,
        },
        Error::OutOfRange {
            region: Region::SortInfo,
            offset: 1,
            len: 0,
        },
        Error::Overlap {
            region: Region::Resource(1),
            offset: 1,
            previous: 2,
        },
        Error::CategoryTooShort(1),
        Error::NotPqa,
        Error::PqaTruncated("icon"),
        Error::Truncated {
            resource: "pref",
            field: "x",
        },
        Error::JumpTable { size: 3, have: 0 },
        Error::BadRun { offset: 1, byte: 5 },
        Error::OutsideA5 {
            a5_offset: -4,
            len: 8,
        },
    ] {
        assert!(e.to_string().starts_with("malformed: "), "{e}");
    }
    assert_eq!(Region::Record(3).to_string(), "record 3");
}

#[test]
fn pqa_launch_header() {
    let launch = PqaHeader::new("1.0", "Synth Clip", &[1, 2, 3], &[4, 5]);
    let db = synth::pqa("SynthClip", &launch, &[b"<page>", b"x"]);
    let bytes = synth::database(&db);
    let back = Database::parse(&bytes).expect("a valid database");
    assert_eq!(back.kind(), Kind::Pqa);
    assert!(back.header.attributes.has(Attributes::LAUNCHABLE_DATA));
    let (p, rest) =
        PqaHeader::parse(back.app_info.as_deref().expect("app info")).expect("a launch header");
    assert!(rest.is_empty());
    assert_eq!(p, launch);
    assert_eq!(p.title_text(), "Synth Clip");
    assert_eq!(p.version_text(), "1.0");
    assert_eq!(p.version, b"1.0\0");
    assert_eq!(p.title.len(), 12);
    assert_eq!(p.icon, [1, 2, 3, 0]);
    assert_eq!(back.records().len(), 2);
    let b = launch.to_bytes();
    assert_eq!(&b[..4], b"lnch");
    assert_eq!(PqaHeader::parse(b"nope"), Err(Error::NotPqa));
    assert_eq!(PqaHeader::parse(b"lnc"), Err(Error::NotPqa));
    assert_eq!(
        PqaHeader::parse(b"lnch\0\x01"),
        Err(Error::PqaTruncated("hdrVersion"))
    );
    assert_eq!(
        PqaHeader::parse(&b[..9]),
        Err(Error::PqaTruncated("verStr"))
    );
    assert_eq!(
        PqaHeader::parse(&b[..11]),
        Err(Error::PqaTruncated("verStr"))
    );
    assert_eq!(
        PqaHeader::parse(&b[..15]),
        Err(Error::PqaTruncated("pqaTitleStr"))
    );
    assert_eq!(
        PqaHeader::parse(&b[..b.len() - 6]),
        Err(Error::PqaTruncated("icon"))
    );
    assert_eq!(
        PqaHeader::parse(&b[..b.len() - 1]),
        Err(Error::PqaTruncated("smIcon"))
    );
}

#[test]
fn code0_jump_table() {
    let c = synth::app_code0();
    let b = c.to_bytes();
    assert_eq!(b.len(), 16 + 16);
    assert_eq!(&b[16..24], &[0, 0, 0x3F, 0x3C, 0, 1, 0xA9, 0xF0]);
    assert_eq!(Code0::parse(&b), Ok(c.clone()));
    let mut loaded = c.clone();
    let t = loaded.jump_table.as_mut().expect("a table");
    t.entries.push(JumpEntry::Loaded {
        segment: 3,
        target: 0x0001_2340,
    });
    t.entries
        .push(JumpEntry::Other(*b"\x01\x02\x03\x04\x05\x06\x07\x08"));
    t.trailer = vec![0xEE];
    let lb = loaded.to_bytes();
    assert_eq!(&lb[32..36], &[0, 3, 0x4E, 0xF9]);
    assert_eq!(Code0::parse(&lb), Ok(loaded));
    let short = Code0 {
        above_a5: 4,
        below_a5: 128,
        jump_table: None,
    };
    assert_eq!(short.to_bytes().len(), 8);
    assert_eq!(Code0::parse(&short.to_bytes()), Ok(short));
    assert!(matches!(
        Code0::parse(&b[..7]),
        Err(Error::Truncated {
            field: "A5 sizes",
            ..
        })
    ));
    assert!(matches!(
        Code0::parse(&b[..12]),
        Err(Error::Truncated {
            field: "jump table header",
            ..
        })
    ));
    let mut odd = b.clone();
    set32(&mut odd, 8, 12);
    assert_eq!(
        Code0::parse(&odd),
        Err(Error::JumpTable { size: 12, have: 16 })
    );
    let mut long = b.clone();
    set32(&mut long, 8, 24);
    assert_eq!(
        Code0::parse(&long),
        Err(Error::JumpTable { size: 24, have: 16 })
    );
    let empty = Code0 {
        above_a5: 32,
        below_a5: 0,
        jump_table: Some(JumpTable {
            a5_offset: 32,
            entries: Vec::new(),
            trailer: Vec::new(),
        }),
    };
    assert_eq!(Code0::parse(&empty.to_bytes()), Ok(empty));
}

#[test]
fn data0_runs_expand() {
    let s = [
        0x82, 1, 2, 3, 0x43, 0x21, 7, 0x11, 0x01, 0xA, 0xB, 0x02, 1, 2, 3, 0x03, 4, 5, 6, 0x04, 7,
        8, 9, 10, 0x00,
    ];
    let (out, end) = expand(&s, 0).expect("a valid stream");
    assert_eq!(end, s.len());
    let mut want = vec![1, 2, 3, 0, 0, 0, 0, 7, 7, 7, 0xFF, 0xFF];
    want.extend_from_slice(&[0, 0, 0, 0, 0xFF, 0xFF, 0xA, 0xB]);
    want.extend_from_slice(&[0, 0, 0, 0, 0xFF, 1, 2, 3]);
    want.extend_from_slice(&[0xA9, 0xF0, 0, 0, 4, 5, 0, 6]);
    want.extend_from_slice(&[0xA9, 0xF0, 0, 7, 8, 9, 0, 10]);
    assert_eq!(out, want);
    assert_eq!(
        expand(&[0x05, 0], 0),
        Err(Error::BadRun { offset: 0, byte: 5 })
    );
    assert_eq!(
        expand(&[0x80, 1, 0x0F], 0),
        Err(Error::BadRun {
            offset: 2,
            byte: 0x0F
        })
    );
    for cut in [
        &[0x81, 1][..],
        &[0x20],
        &[0x01, 1],
        &[0x02, 1, 2],
        &[0x03],
        &[0x04, 1, 2, 3],
        &[0x40],
    ] {
        assert!(
            matches!(
                expand(cut, 0),
                Err(Error::Truncated {
                    resource: "data 0",
                    ..
                })
            ),
            "{cut:?}"
        );
    }
    let (big, _) = expand(
        &[0xFF]
            .iter()
            .copied()
            .chain(0..128)
            .chain([0x7F, 0x3F, 9, 0x1F, 0])
            .collect::<Vec<u8>>(),
        0,
    )
    .expect("valid");
    assert_eq!(big.len(), 128 + 64 + 33 + 16);
}

#[test]
fn data0_compress_round_trips() {
    for data in [
        vec![],
        vec![0],
        vec![1],
        vec![0, 0],
        vec![1, 0, 2, 0, 0, 3],
        (0..300).map(|i| (i % 7) as u8).collect(),
        vec![0; 200],
        [vec![5; 3], vec![0; 70], vec![6]].concat(),
    ] {
        let c = data0::compress(&data);
        assert_eq!(*c.last().expect("an end byte"), 0);
        let (back, end) = expand(&c, 0).expect("valid");
        assert_eq!(back, data);
        assert_eq!(end, c.len());
    }
}

#[test]
fn data0_resource() {
    let d = synth::app_data0();
    let b = d.to_bytes();
    let back = Data0::parse(&b).expect("a valid data 0");
    assert_eq!(back, d);
    assert_eq!(back.to_bytes(), b);
    assert_eq!(back.blocks.len(), 3);
    assert_eq!(back.blocks[0].a5_offset, -64);
    assert_eq!(back.blocks[2].data, Vec::<u8>::new());
    assert_eq!(back.xrefs.len(), 24);
    assert_eq!(back.code_xref_offset as usize, b.len() - 24);
    let img = back.image(64, 48).expect("inside the world");
    assert_eq!(img.len(), 112);
    assert_eq!(&img[..4], &[1, 2, 3, 4]);
    assert_eq!(&img[10..12], &[0xAA, 0xBB]);
    assert_eq!(&img[48..52], &[0, 0, 0, 0x2A]);
    assert_eq!(
        back.image(8, 0),
        Err(Error::OutsideA5 {
            a5_offset: -64,
            len: 12
        })
    );
    let above = Data0::build(&[(4, &[1, 2])], &[]);
    assert_eq!(
        above.image(0, 4),
        Err(Error::OutsideA5 {
            a5_offset: 4,
            len: 2
        })
    );
    assert_eq!(above.image(0, 6).expect("fits")[4..], [1, 2]);
    assert!(matches!(
        Data0::parse(&b[..3]),
        Err(Error::Truncated {
            field: "code xref offset",
            ..
        })
    ));
    assert!(matches!(
        Data0::parse(&b[..6]),
        Err(Error::Truncated {
            field: "A5 offset",
            ..
        })
    ));
    assert!(matches!(
        Data0::parse(&b[..9]),
        Err(Error::Truncated {
            field: "compressed stream",
            ..
        })
    ));
}

#[test]
fn pref_resource() {
    let p = synth::app_pref();
    let b = p.to_bytes();
    assert_eq!(b, [0, 30, 0, 0, 0x10, 0, 0, 0, 0x20, 0]);
    assert_eq!(Pref::parse(&b), Ok(p));
    assert!(matches!(
        Pref::parse(&b[..9]),
        Err(Error::Truncated {
            resource: "pref",
            ..
        })
    ));
}

#[test]
fn app_resources() {
    let db = synth::app("Synth App", b"SyAp");
    let back = Database::parse(&synth::database(&db)).expect("a valid database");
    let app = App::read(&back).expect("valid app resources");
    assert_eq!(app.code0, Some(synth::app_code0()));
    assert_eq!(app.segments, [(1, 4), (2, 32)]);
    assert_eq!(app.data0, Some(synth::app_data0()));
    assert_eq!(app.pref, Some(synth::app_pref()));
    assert_eq!(app.version.as_deref(), Some("1.0"));
    assert_eq!(app.name.as_deref(), Some("Synth App"));
    assert_eq!(app.icons, [1000]);
    assert_eq!(app.bitmaps, [1000]);
    assert_eq!(app.rloc, [0]);
    assert_eq!(app.arm, [(ARMC_UPPER, 1, 4)]);
    let bare = synth::resources("lib", b"libr", b"SyLb", &[(b"armc", 7, &[1, 2])]);
    let app = App::read(&bare).expect("no app resources is fine");
    assert_eq!(app.code0, None);
    assert_eq!(app.arm, [(FourCc::new(b"armc"), 7, 2)]);
    let broken = synth::resources("bad", b"appl", b"SyBd", &[(b"code", 0, &[0; 3])]);
    assert!(App::read(&broken).is_err());
    let broken = synth::resources("bad", b"appl", b"SyBd", &[(b"data", 0, &[0; 3])]);
    assert!(App::read(&broken).is_err());
    let broken = synth::resources("bad", b"appl", b"SyBd", &[(b"pref", 0, &[0; 3])]);
    assert!(App::read(&broken).is_err());
}
