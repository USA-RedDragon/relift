//! The BBC media readers against synthetic images.

use relift_bbc_formats::synth::{DiscFile, cfs_file, dsd, gzip, rom, side, uef, watford};
use relift_bbc_formats::{
    Boot, Catalogue, Cpu, Disc, Error, Machine, RomHeader, Sides, Uef, crc16,
};

fn two_files() -> Vec<u8> {
    let code: Vec<u8> = (0..700u32).map(|i| i as u8).collect();
    side(
        "SYNTHETIC D1",
        Boot::Run,
        400,
        &[
            DiscFile {
                dir: '$',
                name: "!BOOT",
                load: 0x31900,
                exec: 0x31900,
                locked: false,
                data: b"*RUN CODE\r",
            },
            DiscFile {
                dir: 'B',
                name: "CODE",
                load: 0x1100,
                exec: 0x31234,
                locked: true,
                data: &code,
            },
        ],
    )
}

#[test]
fn crc_matches_the_xmodem_check_value() {
    assert_eq!(crc16(b"123456789"), 0x31C3);
}

#[test]
fn ssd_catalogue_reads_every_field() {
    let img = two_files();
    let d = Disc::parse(&img, None).expect("valid");
    assert_eq!(d.sides, Sides::Single);
    assert_eq!(d.side_count(), 1);
    assert_eq!(d.tracks, 40);
    let c = d.catalogues[0].as_ref().expect("catalogue");
    assert_eq!(c.title, "SYNTHETIC D1");
    assert_eq!(c.boot, Boot::Run);
    assert_eq!(c.sectors, 400);
    assert_eq!(c.cycle, 1);
    assert!(!c.watford);
    assert_eq!(c.entries.len(), 2);
    let code = c.find("b.code").expect("B.CODE");
    assert_eq!(code.full_name(), "B.CODE");
    assert!(code.locked);
    assert_eq!(code.load, 0x1100);
    assert_eq!(code.exec, 0x31234);
    assert_eq!(relift_bbc_formats::Entry::widen(code.exec), 0xFFFF_1234);
    assert_eq!(relift_bbc_formats::Entry::widen(code.load), 0x1100);
    assert_eq!(code.length, 700);
    assert_eq!(code.start, 3);
    assert_eq!(code.sectors(), 3);
    let data = code.data(d.side(0).expect("side 0")).expect("in image");
    assert_eq!(data.len(), 700);
    assert_eq!(data[699], (699u32 & 0xFF) as u8);
    let boot = c.find("!BOOT").expect("$.!BOOT");
    assert_eq!(boot.start, 2);
    assert_eq!(
        boot.data(d.side(0).expect("side")).expect("in image"),
        b"*RUN CODE\r"
    );
    assert!(c.find("$.NONE").is_none());
    assert_eq!(d.side(1), Err(Error::NoSide(1)));
}

#[test]
fn truncated_ssd_pads_with_zeros() {
    let mut img = two_files();
    img.truncate(5 * 256 + 17);
    let d = Disc::parse(&img, Some(Sides::Single)).expect("valid");
    assert_eq!(d.tracks, 1);
    let c = d.catalogues[0].as_ref().expect("catalogue");
    let code = c.find("B.CODE").expect("file");
    assert_eq!(
        code.data(d.side(0).expect("side")).expect("padded").len(),
        700
    );
}

#[test]
fn dsd_interleaves_tracks() {
    let mut a = two_files();
    a.resize(800 * 256, 0);
    a[256 + 6] |= 3;
    a[256 + 7] = 0x20;
    let b = side(
        "SIDE TWO",
        Boot::None,
        800,
        &[DiscFile {
            dir: '$',
            name: "DATA",
            load: 0x3000,
            exec: 0x3000,
            locked: false,
            data: &[0xAB; 3000],
        }],
    );
    let img = dsd(&a, &b);
    assert_eq!(&img[2560..2568], b"SIDE TWO");
    let d = Disc::parse(&img, None).expect("valid");
    assert_eq!(d.sides, Sides::Double);
    assert!(!d.ambiguous);
    let c1 = d.catalogues[1].as_ref().expect("side 1");
    assert_eq!(c1.title, "SIDE TWO");
    let f = c1.find("DATA").expect("file");
    let bytes = f.data(d.side(1).expect("side 1")).expect("in image");
    assert!(bytes.iter().all(|&x| x == 0xAB));
    assert_eq!(
        d.catalogues[0].as_ref().expect("side 0").title,
        "SYNTHETIC D1"
    );
}

#[test]
fn small_dsd_without_a_hint_is_ambiguous() {
    let a = two_files();
    let small = dsd(&a[..10 * 2560], &a[..10 * 2560]);
    let d = Disc::parse(&small, None).expect("valid");
    assert_eq!(d.sides, Sides::Single);
    assert!(d.ambiguous);
    let d = Disc::parse(&small, Some(Sides::Double)).expect("valid");
    assert!(!d.ambiguous);
    assert_eq!(Sides::from_extension("DSD"), Some(Sides::Double));
    assert_eq!(Sides::from_extension("img"), None);
}

#[test]
fn bad_images_are_refused() {
    assert_eq!(Disc::parse(&[], None).unwrap_err(), Error::Empty);
    assert_eq!(
        Disc::parse(&[0; 100], None).unwrap_err(),
        Error::BadSize(100)
    );
    assert!(matches!(
        Disc::parse(&vec![0; 409_601], None),
        Err(Error::TooLong { .. })
    ));
    assert!(matches!(
        Disc::parse(&vec![0; 300_000], Some(Sides::Single)),
        Err(Error::TooLong { .. })
    ));
    let mut img = two_files();
    img[256 + 5] = 0x0C;
    assert!(matches!(
        Catalogue::parse(&img),
        Err(Error::BadCatalogue(_))
    ));
    let mut img = two_files();
    img[256 + 7] = 3;
    img[256 + 6] &= 0xF0;
    assert!(matches!(
        Catalogue::parse(&img),
        Err(Error::FileOutside { .. })
    ));
    let d = Disc::parse(&img, None).expect("the image still reads");
    assert!(d.catalogues[0].is_err());
}

#[test]
fn watford_second_catalogue_adds_files() {
    let names: Vec<String> = (0..33).map(|i| format!("F{i:02}")).collect();
    let datas: Vec<Vec<u8>> = (0..33u8).map(|i| vec![i; 10 + usize::from(i)]).collect();
    let files: Vec<DiscFile<'_>> = names
        .iter()
        .zip(&datas)
        .map(|(n, d)| DiscFile {
            dir: 'W',
            name: n,
            load: 0x1900,
            exec: 0x1900,
            locked: false,
            data: d,
        })
        .collect();
    let img = watford("WATFORD", Boot::None, 800, &files);
    let c = Catalogue::parse(&img).expect("valid");
    assert!(c.watford);
    assert_eq!(c.sectors, 800);
    assert_eq!(c.entries.len(), 33);
    assert_eq!(c.find("W.F00").expect("first").start, 4);
    for i in [0usize, 30, 31, 32] {
        let e = c.find(&format!("W.F{i:02}")).expect("file");
        assert_eq!(e.data(&img).expect("in image"), datas[i].as_slice());
    }
    let mut plain = img.clone();
    plain[512] = 0;
    assert_eq!(Catalogue::parse(&plain).expect("valid").entries.len(), 31);
}

#[test]
fn uef_tape_files_read_back() {
    let prog: Vec<u8> = (0..600u32).map(|i| (i * 3) as u8).collect();
    let mut tape = cfs_file("PROG", 0xFFFF_1900, 0xFFFF_8023, &prog, 256);
    tape.extend(cfs_file("EMPTY", 0, 0, &[], 256));
    let (first, second) = tape.split_at(300);
    let img = uef(&[
        (0x0000, b"synthetic\0"),
        (0x0005, &[0x02]),
        (0x0110, &[0xE8, 0x03]),
        (0x0100, first),
        (0x0112, &[0x10, 0x00]),
        (0x0100, second),
        (0x0102, &[0x00, 0xFF]),
    ]);
    for bytes in [img.clone(), gzip(&img)] {
        let u = Uef::parse(&bytes).expect("valid");
        assert_eq!(u.gzip, bytes[0] == 0x1F);
        assert_eq!(u.version, (0, 10));
        assert_eq!(u.chunks.len(), 7);
        assert_eq!(u.machine(), Some(Machine::ModelB));
        assert_eq!(u.text(0x0000).as_deref(), Some("synthetic"));
        assert_eq!(u.uninterpreted_data(), vec![0x0102]);
        let blocks = u.blocks().expect("blocks");
        assert_eq!(blocks.len(), 4);
        assert!(blocks.iter().all(|b| b.header_crc_ok && b.data_crc_ok));
        let files = u.files().expect("files");
        assert_eq!(files.len(), 2);
        assert_eq!(files[0].name, "PROG");
        assert_eq!(files[0].blocks, 3);
        assert_eq!(files[0].load, 0xFFFF_1900);
        assert_eq!(files[0].exec, 0xFFFF_8023);
        assert_eq!(files[0].data, prog);
        assert!(files[0].complete && files[0].crc_ok);
        assert_eq!(files[1].name, "EMPTY");
        assert!(files[1].data.is_empty() && files[1].complete);
    }
}

#[test]
fn defined_format_chunk_carries_8n1_bytes() {
    let tape = cfs_file("X", 0x1900, 0x1900, b"hello", 256);
    let mut chunk = vec![8, b'N', 1];
    chunk.extend_from_slice(&tape);
    let u = Uef::parse(&uef(&[(0x0104, &chunk)])).expect("valid");
    let files = u.files().expect("files");
    assert_eq!(files.len(), 1);
    assert_eq!(files[0].data, b"hello");
}

#[test]
fn tape_damage_is_reported() {
    let mut tape = cfs_file("PROG", 0x1900, 0x1900, &[7; 300], 256);
    tape[30] ^= 0xFF;
    let u = Uef::parse(&uef(&[(0x0100, &tape)])).expect("valid");
    let files = u.files().expect("files");
    assert!(!files[0].crc_ok);
    let tape = cfs_file("PROG", 0x1900, 0x1900, &[7; 300], 256);
    let first = 1 + 5 + 17 + 2 + 256 + 2;
    assert_eq!(tape[first], 0x2A);
    let missing_first: Vec<u8> = tape[first..].to_vec();
    let u = Uef::parse(&uef(&[(0x0100, &missing_first)])).expect("valid");
    let files = u.files().expect("files");
    assert_eq!(files.len(), 1);
    assert!(!files[0].complete);
    let cut = &tape[..40];
    let u = Uef::parse(&uef(&[(0x0100, cut)])).expect("valid");
    assert!(matches!(u.files(), Err(Error::BadBlock { .. })));
}

#[test]
fn bad_uef_is_refused() {
    assert_eq!(Uef::parse(&[]).unwrap_err(), Error::Empty);
    assert_eq!(Uef::parse(b"not a tape at all").unwrap_err(), Error::NotUef);
    let mut img = uef(&[(0x0100, &[1, 2, 3])]);
    img.truncate(img.len() - 1);
    assert!(matches!(
        Uef::parse(&img),
        Err(Error::ChunkTruncated { .. })
    ));
    assert!(matches!(
        Uef::parse(&[0x1F, 0x8B, 0, 0]),
        Err(Error::Gzip(_))
    ));
}

#[test]
fn sideways_rom_header_reads() {
    let img = rom(0xC2, 3, "SYNTH", Some("1.00"), "(C)relift");
    let h = RomHeader::parse(&img).expect("valid");
    assert!(h.service && h.language && !h.electron);
    assert_eq!(h.cpu, Cpu::Code6502);
    assert_eq!(h.version, 3);
    assert_eq!(h.title, "SYNTH");
    assert_eq!(h.version_string.as_deref(), Some("1.00"));
    assert_eq!(h.copyright, "(C)relift");
    assert_eq!(h.language_entry, Some(0x8100));
    assert_eq!(h.service_entry, Some(0x8200));
    assert_eq!(h.relocation, None);
    let img = rom(0xA0, 1, "LANG", None, "(C)x");
    let h = RomHeader::parse(&img).expect("valid");
    assert_eq!(h.cpu, Cpu::Basic6502);
    assert_eq!(h.version_string, None);
    assert_eq!(h.language_entry, None);
    assert_eq!(h.relocation, Some(0x8000));
    let mut bad = rom(0x82, 1, "X", None, "(C)x");
    bad[7] = 0x20;
    assert!(matches!(RomHeader::parse(&bad), Err(Error::BadRom(_))));
    assert!(matches!(
        RomHeader::parse(&[0; 16385]),
        Err(Error::TooLong { .. })
    ));
    assert_eq!(RomHeader::parse(&[]).unwrap_err(), Error::Empty);
}
