//! The C64 media readers against synthetic images.

use relift_c64_formats::d64::{Geometry, SECTOR, sectors_per_track};
use relift_c64_formats::g64::Speed;
use relift_c64_formats::synth;
use relift_c64_formats::{
    Cartridge, ChipKind, D64, Error, FileType, G64, Image, Kind, Mode, P00, Prg, T64, Tap, gcr,
};

#[test]
fn prg_load_address_and_sys_stub() {
    let p = Prg::parse(&synth::prg(0xC000, 300)).expect("valid");
    assert_eq!(p.load, 0xC000);
    assert_eq!(p.data.len(), 300);
    assert_eq!(p.end(), 0xC000 + 300);
    assert_eq!(p.to_bytes(), synth::prg(0xC000, 300));
    assert_eq!(p.sys_address(), None);
    let b = Prg::parse(&synth::basic_sys(2064)).expect("valid");
    assert_eq!(b.sys_address(), Some(2064));
    assert!(matches!(Prg::parse(&[1]), Err(Error::Short { .. })));
    assert!(matches!(
        Prg::parse(&synth::prg(0xFFFF, 2)),
        Err(Error::Malformed { .. })
    ));
}

#[test]
fn p00_wraps_a_prg() {
    let inner = synth::prg(0x0801, 10);
    let p = P00::parse(&synth::p00(b"HELLO", &inner)).expect("valid");
    assert_eq!(p.name, b"HELLO");
    assert_eq!(p.record_len, 0);
    assert_eq!(p.prg().expect("prg").load, 0x0801);
    assert_eq!(P00::parse(&[0; 30]), Err(Error::Signature("P00")));
}

#[test]
fn t64_rejects_a_program_extending_past_ram() {
    let t64 = synth::t64(&[(b"EDGE", 0xffff, &[0x60, 0x60])], true);
    let err = T64::parse(&t64).unwrap_err();
    assert!(err.to_string().contains("past $FFFF"), "{err}");
    let exact = synth::t64(&[(b"EDGE", 0xffff, &[0x60])], true);
    assert_eq!(T64::parse(&exact).unwrap().entries[0].data, [0x60]);
}

#[test]
fn t64_records_and_bad_end_address() {
    let a = synth::pattern(100, 1);
    let b = synth::pattern(40, 2);
    let img = synth::t64(&[(b"ONE", 0x0801, &a), (b"TWO", 0x2000, &b)], false);
    let t = T64::parse(&img).expect("valid");
    assert_eq!(t.description, b"SYNTHETIC");
    assert_eq!(t.entries.len(), 2);
    assert_eq!(t.entries[0].name, b"ONE");
    assert_eq!(t.entries[0].data, a);
    assert!(!t.entries[0].fixed_len);
    assert_eq!(t.entries[1].prg().load, 0x2000);
    let bad = T64::parse(&synth::t64(
        &[(b"ONE", 0x0801, &a), (b"TWO", 0x2000, &b)],
        true,
    ))
    .expect("valid");
    assert_eq!(bad.entries[0].data, a);
    assert_eq!(bad.entries[1].data, b);
    assert!(bad.entries.iter().all(|e| e.fixed_len));
}

#[test]
fn tap_pulses_by_version() {
    let pulses = [0x2F * 8, 0x40 * 8, 5000, 8];
    let v1 = Tap::parse(&synth::tap(1, &pulses)).expect("valid");
    assert_eq!(v1.pulses().expect("pulses"), pulses);
    assert_eq!(v1.clock(), 985_248);
    assert!(!v1.length_mismatch);
    let v0 = Tap::parse(&synth::tap(0, &pulses)).expect("valid");
    assert_eq!(v0.pulses().expect("pulses")[2], 2048);
    let mut cut = synth::tap(1, &[5000]);
    cut.pop();
    let t = Tap::parse(&cut).expect("header ok");
    assert!(t.length_mismatch);
    assert!(t.pulses().is_err());
}

#[test]
fn d64_geometry_sizes() {
    for (len, tracks, errors) in [
        (174_848, 35, false),
        (175_531, 35, true),
        (196_608, 40, false),
        (197_376, 40, true),
        (205_312, 42, false),
        (206_114, 42, true),
    ] {
        let g = Geometry::from_len(len).expect("known size");
        assert_eq!((g.tracks, g.errors), (tracks, errors));
        assert_eq!(g.len(), len);
    }
    assert_eq!(Geometry::STANDARD.sectors(), 683);
    assert_eq!(Geometry::STANDARD.index(18, 0), Some(357));
    assert_eq!(Geometry::STANDARD.index(36, 0), None);
    assert_eq!(Geometry::STANDARD.index(18, 19), None);
    assert!(matches!(
        D64::parse(&[0; 1000]),
        Err(Error::UnknownSize { .. })
    ));
}

#[test]
fn d64_format_save_and_read_back() {
    let mut d = D64::format(Geometry::STANDARD, b"SYNTH DISK", *b"ID");
    assert_eq!(d.name(), b"SYNTH DISK");
    assert_eq!(d.id(), *b"ID");
    assert_eq!(d.blocks_free(), 664);
    assert!(d.directory().expect("dir").is_empty());
    let big = synth::prg(0x0801, 5000);
    let small = synth::prg(0xC000, 10);
    d.save(b"BIG", FileType::Prg, &big).expect("saved");
    d.save(b"SMALL", FileType::Prg, &small).expect("saved");
    d.save(b"NOTES", FileType::Seq, b"text").expect("saved");
    let dir = d.directory().expect("dir");
    assert_eq!(dir.len(), 3);
    assert_eq!(dir[0].name, b"BIG");
    assert_eq!(dir[0].blocks, 20);
    assert_eq!(dir[0].start, (17, 0));
    assert!(dir[0].closed);
    assert_eq!(dir[2].file_type, FileType::Seq);
    assert_eq!(d.read(&dir[0]).expect("read"), big);
    assert_eq!(d.read(&dir[1]).expect("read"), small);
    assert_eq!(d.read(&dir[2]).expect("read"), b"text");
    let chain = d.chain(dir[0].start).expect("chain");
    assert_eq!(&chain[..3], &[(17, 0), (17, 10), (17, 20)]);
    assert_eq!(d.blocks_free(), 664 - 20 - 1 - 1);
    let again = D64::parse(d.bytes()).expect("reparse");
    let (e, p) = again.first_prg().expect("prg");
    assert_eq!(e.name, b"BIG");
    assert_eq!(p.load, 0x0801);
}

#[test]
fn d64_directory_grows_past_one_sector() {
    let mut d = D64::format(Geometry::STANDARD, b"MANY", *b"01");
    for i in 0..20u8 {
        d.save(&[b'F', b'A' + i], FileType::Prg, &[0x01, 0x08, i])
            .expect("saved");
    }
    let dir = d.directory().expect("dir");
    assert_eq!(dir.len(), 20);
    let sectors: Vec<u8> = dir.iter().map(|e| e.at.1).collect();
    assert_eq!(sectors[0], 1);
    assert_eq!(sectors[8], 4);
    assert_eq!(sectors[16], 7);
    assert_eq!(d.read(&dir[19]).expect("read"), [0x01, 0x08, 19]);
}

#[test]
fn d64_chain_loop_and_bad_link() {
    let mut d = D64::format(Geometry::STANDARD, b"LOOP", *b"01");
    let mut s = [0u8; SECTOR];
    s[0] = 1;
    s[1] = 0;
    d.put(1, 0, &s);
    assert_eq!(
        d.chain((1, 0)),
        Err(Error::ChainLoop {
            track: 1,
            sector: 0
        })
    );
    s[0] = 50;
    d.put(1, 0, &s);
    assert_eq!(
        d.chain((1, 0)),
        Err(Error::BadSector {
            track: 50,
            sector: 0
        })
    );
}

#[test]
fn d64_error_bytes() {
    let d = D64::format(
        Geometry {
            tracks: 35,
            errors: true,
        },
        b"E",
        *b"01",
    );
    assert_eq!(d.error_code(1, 0), Some(1));
    assert_eq!(
        D64::format(Geometry::STANDARD, b"E", *b"01").error_code(1, 0),
        None
    );
}

#[test]
fn gcr_round_trip() {
    let bytes: Vec<u8> = (0..=255u8).collect();
    let enc = gcr::encode(&bytes);
    assert_eq!(enc.len(), 320);
    assert_eq!(gcr::decode(&enc).expect("valid"), bytes);
    assert_eq!(gcr::encode(&[0, 0, 0, 0]), [0x52, 0x94, 0xA5, 0x29, 0x4A]);
    assert_eq!(gcr::decode(&[0; 5]), None);
}

#[test]
fn g64_from_d64_decodes_every_sector() {
    let mut d = D64::format(Geometry::STANDARD, b"GCR", *b"G6");
    d.save(b"P", FileType::Prg, &synth::prg(0x0801, 3000))
        .expect("saved");
    let g = G64::from_d64(&d);
    let back = G64::parse(&g.to_bytes()).expect("valid");
    assert_eq!(back.tracks.len(), 35);
    assert_eq!(back.track(1).expect("t1").speed, Speed::Zone(3));
    assert_eq!(back.track(35).expect("t35").speed, Speed::Zone(0));
    for t in 1..=35u8 {
        let found = gcr::decode_track(&back.track(t).expect("stored").data);
        assert_eq!(found.len(), usize::from(sectors_per_track(t)), "track {t}");
        for f in &found {
            assert!(f.header_ok && f.data_ok);
            assert_eq!(f.track, t);
            assert_eq!(f.id, *b"G6");
            assert_eq!(
                f.data.as_deref(),
                Some(d.sector(t, f.sector).expect("on disk"))
            );
        }
    }
    assert_eq!(G64::parse(b"GCR-1540xxxx"), Err(Error::Signature("G64")));
}

#[test]
fn crt_header_and_chips() {
    let l = synth::pattern(0x2000, 3);
    let h = synth::pattern(0x2000, 4);
    let c =
        Cartridge::parse(&synth::crt(0, 0, 0, &[(0, 0x8000, &l), (0, 0xA000, &h)])).expect("valid");
    assert_eq!(c.hardware.name(), Some("generic"));
    assert_eq!(c.mode(), Mode::Game16k);
    assert_eq!(c.chips.len(), 2);
    assert_eq!(c.chips[1].load, 0xA000);
    assert_eq!(c.chips[0].kind, ChipKind::Rom);
    assert_eq!(c.rom_len(), 0x4000);
    assert_eq!(c.name, b"SYNTHETIC");
    let banks: Vec<(u16, u16, &[u8])> = (0..8).map(|b| (b, 0x8000, &l[..])).collect();
    let m = Cartridge::parse(&synth::crt(19, 0, 1, &banks)).expect("valid");
    assert_eq!(m.banks(), (0..8).collect::<Vec<_>>());
    assert_eq!(m.mode(), Mode::Game8k);
    assert_eq!(Mode::from_lines(true, false), Mode::Ultimax);
    let mut cut = synth::crt(0, 0, 1, &[(0, 0x8000, &l)]);
    cut.truncate(cut.len() - 1);
    assert!(matches!(
        Cartridge::parse(&cut),
        Err(Error::Malformed { .. })
    ));
    let mut vic = synth::crt(0, 0, 1, &[]);
    vic[..16].copy_from_slice(b"VIC20 CARTRIDGE ");
    assert!(matches!(
        Cartridge::parse(&vic),
        Err(Error::Malformed { .. })
    ));
}

#[test]
fn detect_every_kind() {
    let d = D64::format(Geometry::STANDARD, b"D", *b"01");
    let cases: Vec<(Vec<u8>, Kind)> = vec![
        (synth::prg(0x0801, 5), Kind::Prg),
        (synth::p00(b"X", &synth::prg(0x0801, 5)), Kind::P00),
        (synth::t64(&[(b"X", 0x0801, &[1, 2])], false), Kind::T64),
        (synth::tap(1, &[80]), Kind::Tap),
        (d.bytes().to_vec(), Kind::D64),
        (G64::from_d64(&d).to_bytes(), Kind::G64),
        (synth::crt(0, 0, 1, &[(0, 0x8000, &[0; 16])]), Kind::Crt),
    ];
    for (bytes, kind) in cases {
        assert_eq!(Kind::guess(&bytes), Ok(kind));
        assert_eq!(Image::parse(&bytes, None).expect("parses").kind(), kind);
        assert_eq!(Kind::from_name(kind.name()), Some(kind));
    }
    assert_eq!(Kind::guess(&[1]), Err(Error::Unknown));
    let p = Image::parse(&synth::t64(&[(b"X", 0x1000, &[7, 8])], false), None)
        .expect("valid")
        .program()
        .expect("ok")
        .expect("has one");
    assert_eq!((p.load, p.data), (0x1000, vec![7, 8]));
}
