//! The Apple II image readers against synthetic images.

use relift_apple2_formats::crc::crc32;
use relift_apple2_formats::gcr;
use relift_apple2_formats::order;
use relift_apple2_formats::rom;
use relift_apple2_formats::sector::{self, Layout, denibblize, nibblize};
use relift_apple2_formats::synth::{self, DosFile, ProFile, WozSpec};
use relift_apple2_formats::twoimg::{DataFormat, TwoImg};
use relift_apple2_formats::woz::{CrcStatus, Woz};
use relift_apple2_formats::{Catalog, Container, Disk, Error, Image, Model, Order, RomKind, Track};

fn dos_files() -> Vec<DosFile<'static>> {
    vec![
        DosFile {
            name: "HELLO",
            kind: 4,
            locked: true,
            sectors: 12,
        },
        DosFile {
            name: "NOTES",
            kind: 0,
            locked: false,
            sectors: 3,
        },
        DosFile {
            name: "PROG",
            kind: 2,
            locked: false,
            sectors: 40,
        },
    ]
}

fn pro_root() -> Vec<ProFile<'static>> {
    vec![
        ProFile {
            name: "README",
            file_type: 0x04,
            blocks: 2,
            eof: 700,
        },
        ProFile {
            name: "STARTUP",
            file_type: 0xFC,
            blocks: 5,
            eof: 2000,
        },
    ]
}

fn pro_sub() -> Vec<ProFile<'static>> {
    vec![ProFile {
        name: "TOOL.1",
        file_type: 0x06,
        blocks: 9,
        eof: 4000,
    }]
}

fn pro_bytes() -> Vec<u8> {
    synth::prodos_disk("RELIFT", &pro_root(), Some(("UTILS", &pro_sub())))
}

#[test]
fn four_and_four_round_trips() {
    for b in 0..=255u8 {
        let e = gcr::encode_4and4(b);
        assert!(e.iter().all(|x| x & 0xAA == 0xAA));
        assert_eq!(gcr::decode_4and4(e[0], e[1]), b);
    }
}

#[test]
fn six_and_two_round_trips_and_checks() {
    for seed in 0..40usize {
        let mut s = [0u8; 256];
        for (i, b) in s.iter_mut().enumerate() {
            *b = (i * (seed + 3) + seed * 11 + (i >> 2)) as u8;
        }
        let n = gcr::encode_62(&s);
        assert_eq!(n.len(), gcr::NIBBLES_62);
        assert!(n.iter().all(|b| gcr::SIX_AND_TWO.contains(b)));
        assert_eq!(gcr::decode_62(&n), Ok(s));
        let mut bad = n.clone();
        bad[100] = if bad[100] == 0x96 { 0x97 } else { 0x96 };
        assert_eq!(gcr::decode_62(&bad), Err(gcr::GcrError::BadChecksum));
        bad[100] = 0x00;
        assert_eq!(gcr::decode_62(&bad), Err(gcr::GcrError::BadNibble));
    }
    assert_eq!(gcr::decode_62(&[0x96; 10]), Err(gcr::GcrError::Length));
}

#[test]
fn five_and_three_round_trips_and_checks() {
    for seed in 0..40usize {
        let mut s = [0u8; 256];
        for (i, b) in s.iter_mut().enumerate() {
            *b = (i * (seed + 5) + seed * 13 + (i >> 3)) as u8;
        }
        let n = gcr::encode_53(&s);
        assert_eq!(n.len(), gcr::NIBBLES_53);
        assert!(n.iter().all(|b| gcr::FIVE_AND_THREE.contains(b)));
        assert_eq!(gcr::decode_53(&n), Ok(s));
        let mut bad = n.clone();
        bad[7] = if bad[7] == 0xAB { 0xAD } else { 0xAB };
        assert_eq!(gcr::decode_53(&bad), Err(gcr::GcrError::BadChecksum));
    }
}

#[test]
fn code_tables_have_no_two_adjacent_zero_bits_pairs_broken() {
    for &b in gcr::SIX_AND_TWO.iter().chain(gcr::FIVE_AND_THREE.iter()) {
        assert!(b & 0x80 != 0);
        assert!(b & 0x7F != 0);
    }
    let mut a = gcr::SIX_AND_TWO.to_vec();
    a.dedup();
    assert_eq!(a.len(), 64);
}

#[test]
fn sector_orders_skew_as_dos_and_prodos_do() {
    let dos = synth::pattern_image(Order::Dos);
    assert_eq!(dos.dos_sector(3, 1), dos.physical(3, 13));
    assert_eq!(dos.dos_sector(3, 2), dos.physical(3, 11));
    assert_eq!(dos.dos_sector(3, 15), dos.physical(3, 15));
    let po = synth::pattern_image(Order::Prodos);
    let block = po.block(9).expect("block 9");
    assert_eq!(&block[..256], po.physical(1, 4));
    assert_eq!(&block[256..], po.physical(1, 6));
    assert!(po.block(280).is_none());
}

#[test]
fn reordering_keeps_the_physical_layout() {
    let dos = synth::pattern_image(Order::Dos);
    let po = dos.reordered(Order::Prodos);
    for t in [0, 17, 34] {
        for p in 0..16 {
            assert_eq!(dos.physical(t, p), po.physical(t, p));
        }
    }
    assert_ne!(dos.data, po.data);
    assert_eq!(po.reordered(Order::Dos), dos);
}

#[test]
fn nibblize_round_trips_in_dos_prodos_and_13_sector_order() {
    for order in [Order::Dos, Order::Prodos, Order::Physical] {
        let img = synth::pattern_image(order);
        let disk = nibblize(&img, Layout::default());
        let back = denibblize(&disk, img.per_track, order).expect("denibblize");
        assert_eq!(back, img, "{order:?}");
    }
}

#[test]
fn nibblized_tracks_have_realistic_bit_counts() {
    let img = synth::pattern_image(Order::Dos);
    let disk = nibblize(&img, Layout::default());
    for t in 0..35 {
        let track = disk.quarter(4 * t).expect("track");
        assert!(
            (51_000..=51_200).contains(&track.bit_count),
            "track {t}: {}",
            track.bit_count
        );
    }
    let d13 = nibblize(&synth::d13_image(), Layout::default());
    for t in 0..35 {
        let c = d13.quarter(4 * t).expect("track").bit_count;
        assert!((49_000..=51_200).contains(&c), "track {t}: {c}");
    }
}

#[test]
fn a_nibblized_track_has_the_standard_fields() {
    let img = synth::pattern_image(Order::Dos);
    let track = nibblize(&img, Layout::default())
        .quarter(8)
        .expect("track 2")
        .clone();
    let scan = track.scan();
    assert_eq!(scan.sectors.len(), 16);
    assert_eq!(scan.address_errors, 0);
    assert_eq!(scan.data_errors(), 0);
    assert_eq!(scan.checksum_errors(), 0);
    for (i, s) in scan.sectors.iter().enumerate() {
        assert_eq!(usize::from(s.sector), i);
        assert_eq!((s.volume, s.track), (254, 2));
        assert!(!s.five_and_three && s.epilogue_ok);
        assert_eq!(s.data.as_ref().expect("data"), img.physical(2, i));
    }
    let n = track.nibbles(1);
    assert_eq!(&n[..3], &[0xFF, 0xFF, 0xFF]);
    let at = n
        .windows(3)
        .position(|w| w == [0xD5, 0xAA, 0x96])
        .expect("address");
    assert_eq!(&n[at + 11..at + 14], &[0xDE, 0xAA, 0xEB]);
}

#[test]
fn a_13_sector_track_uses_the_b5_prologue() {
    let img = synth::d13_image();
    let track = nibblize(&img, Layout::default())
        .quarter(0)
        .expect("track 0")
        .clone();
    let scan = track.scan();
    assert_eq!(scan.sectors.len(), 13);
    assert!(scan.sectors.iter().all(|s| s.five_and_three));
    let n = track.nibbles(1);
    assert!(n.windows(3).any(|w| w == [0xD5, 0xAA, 0xB5]));
    assert!(!n.windows(3).any(|w| w == [0xD5, 0xAA, 0x96]));
}

#[test]
fn a_damaged_data_field_is_reported_as_a_checksum_error() {
    let img = synth::pattern_image(Order::Dos);
    let mut track = nibblize(&img, Layout::default())
        .quarter(0)
        .expect("track")
        .clone();
    let clean = track.scan();
    assert_eq!(clean.checksum_errors(), 0);
    let byte = (track.bit_count / 16) as usize;
    track.bits[byte] ^= 0x04;
    let scan = track.scan();
    assert!(scan.checksum_errors() + scan.data_errors() >= 1);
    assert!(scan.sectors.len() <= 16);
}

#[test]
fn order_detection_finds_dos_and_prodos_volumes() {
    let dos = synth::dos33_disk(254, &dos_files());
    let d = order::detect(&dos, Order::Prodos);
    assert_eq!(d.order, Order::Dos);
    assert!(!d.ambiguous);
    assert_eq!(d.source, "probe");
    assert!(d.dos_score > d.prodos_score);
    assert!(d.reasons.iter().any(|r| r.contains("DOS 3.3 volume")));
    let po = pro_bytes();
    let p = order::detect(&po, Order::Dos);
    assert_eq!(p.order, Order::Prodos);
    assert!(!p.ambiguous);
    assert!(
        p.reasons
            .iter()
            .any(|r| r.contains("ProDOS volume directory"))
    );
}

#[test]
fn a_blank_image_is_ambiguous_and_takes_the_hint() {
    let blank = vec![0u8; sector::LEN_16];
    let d = order::detect(&blank, Order::Prodos);
    assert!(d.ambiguous);
    assert_eq!(d.order, Order::Prodos);
    assert_eq!(d.source, "default");
    assert!(d.reasons.iter().any(|r| r.contains("does not decide")));
}

#[test]
fn an_override_wins_and_warns_when_the_evidence_disagrees() {
    let dos = synth::dos33_disk(254, &dos_files());
    let d = order::chosen(&dos, Order::Prodos, "override");
    assert_eq!(d.order, Order::Prodos);
    assert_eq!(d.source, "override");
    assert!(d.reasons.iter().any(|r| r.starts_with("warning")));
    let img = Image::parse(&dos, Some("dsk"), Some(Order::Prodos)).expect("parse");
    assert_eq!(img.order.expect("order").order, Order::Prodos);
    assert!(!img.warnings.is_empty());
}

#[test]
fn extensions_pick_the_order_and_the_container() {
    let dos = synth::dos33_disk(254, &dos_files());
    for (ext, c, o, src) in [
        ("do", Container::Do, Order::Dos, "extension"),
        ("po", Container::Po, Order::Prodos, "extension"),
        ("dsk", Container::Dsk, Order::Dos, "probe"),
    ] {
        let img = Image::parse(&dos, Some(ext), None).expect("parse");
        let d = img.order.expect("order");
        assert_eq!((img.container, d.order, d.source), (c, o, src), "{ext}");
    }
}

#[test]
fn dos33_catalog_lists_files() {
    let bytes = synth::dos33_disk(77, &dos_files());
    let img = Image::parse(&bytes, Some("dsk"), None).expect("parse");
    let Catalog::Dos(c) = img.catalog().expect("catalog") else {
        panic!("expected a DOS catalog");
    };
    assert_eq!((c.volume, c.tracks, c.sectors_per_track), (77, 35, 16));
    assert_eq!(c.catalog_sectors, 15);
    let names: Vec<_> = c.entries.iter().map(|e| e.name.as_str()).collect();
    assert_eq!(names, ["HELLO", "NOTES", "PROG"]);
    assert_eq!(c.entries[0].kind, 'B');
    assert!(c.entries[0].locked && !c.entries[1].locked);
    assert_eq!(c.entries[0].sectors, 12);
    assert_eq!(c.entries[2].kind, 'A');
    assert!(c.free_sectors > 0);
}

#[test]
fn dos33_catalog_follows_a_chain_of_sectors() {
    let names: Vec<String> = (0..16).map(|i| format!("FILE{i:02}")).collect();
    let files: Vec<DosFile<'_>> = names
        .iter()
        .map(|n| DosFile {
            name: n,
            kind: 4,
            locked: false,
            sectors: 2,
        })
        .collect();
    let bytes = synth::dos33_disk(254, &files);
    let img = Image::parse(&bytes, Some("do"), None).expect("parse");
    let Catalog::Dos(c) = img.catalog().expect("catalog") else {
        panic!("expected a DOS catalog");
    };
    assert_eq!(c.catalog_sectors, 15);
    assert_eq!(c.entries.len(), 16);
    assert_eq!(c.entries[15].name, "FILE15");
}

#[test]
fn prodos_catalog_lists_files_and_subdirectories() {
    let img = Image::parse(&pro_bytes(), Some("po"), None).expect("parse");
    let Catalog::Prodos(c) = img.catalog().expect("catalog") else {
        panic!("expected a ProDOS catalog");
    };
    assert_eq!(
        (c.name.as_str(), c.total_blocks, c.file_count),
        ("RELIFT", 280, 3)
    );
    let paths: Vec<_> = c.entries.iter().map(|e| e.path.as_str()).collect();
    assert_eq!(paths, ["README", "STARTUP", "UTILS", "UTILS/TOOL.1"]);
    assert_eq!(c.entries[0].file_type, 0x04);
    assert_eq!((c.entries[0].blocks, c.entries[0].eof), (2, 700));
    assert!(c.entries[2].is_dir && !c.entries[3].is_dir);
    assert_eq!(c.entries[3].eof, 4000);
}

#[test]
fn a_blank_disk_has_no_catalog() {
    let img = Image::parse(&vec![0u8; sector::LEN_16], Some("dsk"), None).expect("parse");
    assert_eq!(img.catalog().err(), Some(Error::NoFileSystem));
}

#[test]
fn a_directory_loop_is_an_error() {
    let mut img = SectorImage::from_bytes(pro_bytes());
    let mut b3 = img.block(3).expect("block 3");
    b3[2] = 2;
    img.set_block(3, &b3);
    let image = Image::parse(&img.data, Some("po"), None).expect("parse");
    assert!(matches!(image.catalog(), Err(Error::Malformed(_))));
}

use relift_apple2_formats::SectorImage;

trait FromBytes {
    fn from_bytes(b: Vec<u8>) -> SectorImage;
}

impl FromBytes for SectorImage {
    fn from_bytes(b: Vec<u8>) -> SectorImage {
        SectorImage::new(b, Order::Prodos).expect("140 KiB")
    }
}

fn sample_disk() -> (SectorImage, Disk) {
    let img = SectorImage::new(synth::dos33_disk(254, &dos_files()), Order::Dos).expect("image");
    let disk = nibblize(&img, Layout::default());
    (img, disk)
}

#[test]
fn woz2_round_trips_tracks_and_reports_info() {
    let (img, disk) = sample_disk();
    let spec = WozSpec {
        meta: &[("title", "Synthetic"), ("version", "1.0")],
        writ: true,
        ..WozSpec::default()
    };
    let file = synth::woz2(&disk, &spec);
    let w = Woz::parse(&file).expect("parse");
    assert_eq!(w.container, 2);
    assert_eq!(w.crc, CrcStatus::Ok);
    assert_eq!(w.info.version, 2);
    assert_eq!(w.info.media, relift_apple2_formats::Media::Floppy525);
    assert!(!w.info.write_protected && w.info.synchronized && w.info.cleaned);
    assert_eq!(w.info.creator, "relift synth");
    assert_eq!((w.info.sides, w.info.boot_sector_format), (1, 1));
    assert_eq!(w.info.optimal_bit_timing, 32);
    assert_eq!(
        w.info.hardware_names(),
        [
            "Apple ][",
            "Apple ][ plus",
            "Apple //e",
            "Apple //e enhanced"
        ]
    );
    assert_eq!(w.tracks.len(), 35);
    assert_eq!(w.records.len(), 35);
    assert_eq!(w.records[0].start_block, 3);
    assert_eq!(
        w.meta,
        [
            ("title".into(), "Synthetic".into()),
            ("version".into(), "1.0".into())
        ]
    );
    assert_eq!(w.skipped_chunks(), ["WRIT"]);
    let back = denibblize(&w.disk(), 16, Order::Dos).expect("denibblize");
    assert_eq!(back, img);
}

#[test]
fn woz1_round_trips_and_keeps_bit_counts() {
    let (img, disk) = sample_disk();
    let file = synth::woz1(&disk, &WozSpec::default());
    let w = Woz::parse(&file).expect("parse");
    assert_eq!(w.container, 1);
    assert_eq!(w.info.version, 1);
    assert_eq!(w.tracks.len(), 35);
    assert_eq!(w.tracks[3].bit_count, disk.tracks[3].bit_count);
    assert_eq!(w.records[0].splice_point, 0xFFFF);
    let back = denibblize(&w.disk(), 16, Order::Dos).expect("denibblize");
    assert_eq!(back, img);
}

#[test]
fn a_woz_crc_mismatch_is_detected() {
    let (_, disk) = sample_disk();
    let bad = synth::corrupt_crc(synth::woz2(&disk, &WozSpec::default()));
    let e = Woz::parse(&bad).expect_err("mismatch");
    assert!(e.to_string().contains("CRC mismatch"), "{e}");
    let w = Woz::parse_lenient(&bad).expect("lenient");
    assert!(matches!(w.crc, CrcStatus::Mismatch { .. }));
    let img = Image::parse(&bad, None, None).expect("image");
    assert!(img.warnings.iter().any(|w| w.contains("CRC mismatch")));
    let mut body_bad = synth::woz2(&disk, &WozSpec::default());
    let last = body_bad.len() - 1;
    body_bad[last] ^= 0xFF;
    assert!(Woz::parse(&body_bad).is_err());
}

#[test]
fn a_zero_crc_means_not_computed() {
    let (_, disk) = sample_disk();
    let mut f = synth::woz2(&disk, &WozSpec::default());
    f[8..12].fill(0);
    assert_eq!(Woz::parse(&f).expect("parse").crc, CrcStatus::Unset);
}

#[test]
fn woz2_tmap_holes_are_holes() {
    let (_, disk) = sample_disk();
    let file = synth::woz2(&disk, &WozSpec::default());
    let w = Woz::parse(&file).expect("parse");
    assert_eq!(w.tmap[0], 0);
    assert_eq!(w.tmap[1], 0);
    assert_eq!(w.tmap[2], 0xFF);
    assert_eq!(w.tmap[3], 1);
    assert_eq!(w.tmap[4], 1);
    let d = w.disk();
    assert!(d.quarter(2).is_none());
    assert!(d.quarter(3).is_some());
    assert_eq!(d.mapped().count(), disk.mapped().count());
}

#[test]
fn woz2_with_an_empty_track_entry_in_the_middle() {
    let (_, full) = sample_disk();
    let mut disk = Disk::empty();
    disk.tracks = vec![
        full.tracks[0].clone(),
        Track::default(),
        full.tracks[2].clone(),
    ];
    disk.map[0] = Some(0);
    disk.map[8] = Some(2);
    let file = synth::woz2(&disk, &WozSpec::default());
    let w = Woz::parse(&file).expect("parse");
    assert_eq!(w.tracks.len(), 3);
    assert_eq!(w.tracks[1].bit_count, 0);
    assert_eq!(w.records[1].block_count, 0);
    assert!(w.disk().quarter(4).is_none());
    let got = w.disk();
    let (a, b) = (
        got.quarter(8).expect("track 2"),
        disk.quarter(8).expect("track 2"),
    );
    assert_eq!(a.bit_count, b.bit_count);
    assert_eq!(a.bits[..b.bits.len()], b.bits[..]);
}

#[test]
fn a_tmap_pointing_past_the_tracks_is_malformed() {
    let (_, disk) = sample_disk();
    let mut f = synth::woz2(&disk, &WozSpec::default());
    let tmap_at = 12 + 8 + 60 + 8;
    f[tmap_at] = 99;
    let crc = crc32(&f[12..]);
    f[8..12].copy_from_slice(&crc.to_le_bytes());
    assert!(matches!(Woz::parse(&f), Err(Error::Malformed(_))));
}

#[test]
fn flux_writ_and_unknown_chunks_are_listed_and_skipped() {
    let (_, disk) = sample_disk();
    let spec = WozSpec {
        info_version: 3,
        flux: true,
        writ: true,
        ..WozSpec::default()
    };
    let mut f = synth::woz2(&disk, &spec);
    f.extend(b"XYZW");
    f.extend(3u32.to_le_bytes());
    f.extend([1, 2, 3]);
    let crc = crc32(&f[12..]);
    f[8..12].copy_from_slice(&crc.to_le_bytes());
    let w = Woz::parse(&f).expect("parse");
    assert_eq!(w.info.version, 3);
    assert_eq!((w.info.flux_block, w.info.largest_flux_track), (0x0100, 1));
    assert_eq!(w.skipped_chunks(), ["WRIT", "FLUX", "XYZW"]);
    assert_eq!(w.flux_map.as_ref().map(Vec::len), Some(160));
    let img = Image::parse(&f, None, None).expect("image");
    assert_eq!(img.container, Container::Woz2);
    assert!(img.warnings.iter().any(|w| w.contains("FLUX")));
}

#[test]
fn woz_structure_errors() {
    let (_, disk) = sample_disk();
    let good = synth::woz2(&disk, &WozSpec::default());
    assert!(matches!(Woz::parse(b"WOZ2"), Err(Error::Malformed(_))));
    assert!(matches!(Woz::parse(&[0u8; 40]), Err(Error::Malformed(_))));
    let mut bad_magic = good.clone();
    bad_magic[4] = 0;
    assert!(matches!(Woz::parse(&bad_magic), Err(Error::Malformed(_))));
    let mut huge = good.clone();
    huge[12 + 4..12 + 8].copy_from_slice(&u32::MAX.to_le_bytes());
    assert!(matches!(
        Woz::parse_lenient(&huge),
        Err(Error::Bounds { .. })
    ));
    let mut cut = good.clone();
    cut.truncate(2000);
    assert!(Woz::parse_lenient(&cut).is_err());
    let mut no_info = good;
    no_info[12..16].copy_from_slice(b"XXXX");
    assert!(matches!(
        Woz::parse_lenient(&no_info),
        Err(Error::Malformed(_))
    ));
}

#[test]
fn a_woz_track_outside_the_file_is_a_bounds_error() {
    let (_, disk) = sample_disk();
    let mut f = synth::woz2(&disk, &WozSpec::default());
    let trks_at = 12 + 8 + 60 + 8 + 160 + 8;
    f[trks_at + 2..trks_at + 4].copy_from_slice(&900u16.to_le_bytes());
    assert!(matches!(Woz::parse_lenient(&f), Err(Error::Bounds { .. })));
}

#[test]
fn woz_write_protect_and_meta_are_read() {
    let (_, disk) = sample_disk();
    let spec = WozSpec {
        write_protected: true,
        hardware: 0x0004 | 0x0040,
        meta: &[("publisher", "Nobody"), ("language", "English")],
        ..WozSpec::default()
    };
    let w = Woz::parse(&synth::woz2(&disk, &spec)).expect("parse");
    assert!(w.info.write_protected);
    assert_eq!(w.info.hardware_names(), ["Apple //e", "Apple //c plus"]);
    assert_eq!(w.meta.len(), 2);
    assert_eq!(w.meta[1], ("language".to_string(), "English".to_string()));
}

#[test]
fn a_woz_disk_has_a_catalog_through_its_tracks() {
    let (_, disk) = sample_disk();
    let file = synth::woz2(&disk, &WozSpec::default());
    let img = Image::parse(&file, None, None).expect("image");
    let Catalog::Dos(c) = img.catalog().expect("catalog") else {
        panic!("expected a DOS catalog");
    };
    assert_eq!(c.entries.len(), 3);
}

#[test]
fn twoimg_reads_the_header_and_the_data() {
    let dos = synth::dos33_disk(254, &dos_files());
    let f = synth::twoimg(&dos, 0, 0, Some(200), Some("a comment"));
    let h = TwoImg::parse(&f).expect("parse");
    assert_eq!(h.creator, "RLFT");
    assert_eq!((h.header_size, h.version), (64, 1));
    assert_eq!(h.format, DataFormat::Dos);
    assert_eq!(h.dos_volume, Some(200));
    assert!(!h.locked);
    assert_eq!(h.data(&f), &dos[..]);
    assert_eq!(h.comment.as_deref(), Some("a comment"));
    let img = Image::parse(&f, None, None).expect("image");
    assert_eq!(img.container, Container::TwoImg);
    let d = img.order.as_ref().expect("order");
    assert_eq!((d.order, d.source), (Order::Dos, "header"));
    let Catalog::Dos(c) = img.catalog().expect("catalog") else {
        panic!("expected a DOS catalog");
    };
    assert_eq!(c.entries.len(), 3);
}

#[test]
fn twoimg_prodos_order_and_lock_flag() {
    let f = synth::twoimg(&pro_bytes(), 1, 280, None, None);
    let mut f2 = f.clone();
    f2[16..20].copy_from_slice(&0x8000_0000u32.to_le_bytes());
    let h = TwoImg::parse(&f2).expect("parse");
    assert!(h.locked);
    assert_eq!(h.dos_volume, None);
    assert_eq!(h.blocks, 280);
    let img = Image::parse(&f, None, None).expect("image");
    assert_eq!(img.order.as_ref().expect("order").order, Order::Prodos);
    assert!(matches!(img.catalog(), Ok(Catalog::Prodos(_))));
}

#[test]
fn twoimg_nibble_format() {
    let img = synth::pattern_image(Order::Dos);
    let f = synth::twoimg(&synth::nib_file(&img), 2, 0, None, None);
    let image = Image::parse(&f, None, None).expect("image");
    assert_eq!(image.container, Container::TwoImg);
    assert_eq!(image.sector_image().expect("sectors"), img);
}

#[test]
fn twoimg_bounds_and_header_errors() {
    let dos = synth::dos33_disk(254, &dos_files());
    let good = synth::twoimg(&dos, 0, 0, None, Some("c"));
    let mut off = good.clone();
    off[24..28].copy_from_slice(&u32::MAX.to_le_bytes());
    assert!(matches!(TwoImg::parse(&off), Err(Error::Bounds { .. })));
    let mut len = good.clone();
    len[28..32].copy_from_slice(&(good.len() as u32).to_le_bytes());
    assert!(matches!(TwoImg::parse(&len), Err(Error::Bounds { .. })));
    let mut com = good.clone();
    com[32..36].copy_from_slice(&(good.len() as u32 - 1).to_le_bytes());
    com[36..40].copy_from_slice(&50u32.to_le_bytes());
    assert!(matches!(TwoImg::parse(&com), Err(Error::Bounds { .. })));
    let mut cr = good.clone();
    cr[40..44].copy_from_slice(&0xFFFF_FFF0u32.to_le_bytes());
    cr[44..48].copy_from_slice(&100u32.to_le_bytes());
    assert!(matches!(TwoImg::parse(&cr), Err(Error::Bounds { .. })));
    let mut fmt = good.clone();
    fmt[12..16].copy_from_slice(&9u32.to_le_bytes());
    assert!(matches!(TwoImg::parse(&fmt), Err(Error::Unsupported(_))));
    let mut hs = good.clone();
    hs[8..10].copy_from_slice(&10u16.to_le_bytes());
    assert!(matches!(TwoImg::parse(&hs), Err(Error::Malformed(_))));
    assert!(matches!(
        TwoImg::parse(&good[..30]),
        Err(Error::Malformed(_))
    ));
    assert!(matches!(
        TwoImg::parse(b"WOZ2xxxx"),
        Err(Error::Malformed(_))
    ));
    let wrong_blocks = synth::twoimg(&pro_bytes(), 1, 100, None, None);
    assert!(matches!(
        Image::parse(&wrong_blocks, None, None),
        Err(Error::Malformed(_))
    ));
}

#[test]
fn nib_files_read_back_to_the_sectors() {
    let img = synth::pattern_image(Order::Dos);
    let f = synth::nib_file(&img);
    assert_eq!(f.len(), 232_960);
    let image = Image::parse(&f, Some("nib"), None).expect("image");
    assert_eq!(image.container, Container::Nib);
    assert_eq!(image.disk.tracks.len(), 35);
    assert_eq!(image.sector_image().expect("sectors"), img);
    assert!(Image::parse(&f[..1000], Some("nib"), None).is_err());
}

#[test]
fn d13_images_are_thirteen_sector_physical_order() {
    let img = synth::d13_image();
    assert_eq!(img.data.len(), 116_480);
    let image = Image::parse(&img.data, Some("d13"), None).expect("image");
    assert_eq!(image.container, Container::D13);
    assert!(image.order.is_none());
    assert_eq!(image.sector_image().expect("sectors"), img);
    let scan = &image.track_report()[0].scan;
    assert_eq!(scan.sectors.len(), 13);
}

#[test]
fn track_report_lists_every_mapped_quarter_track() {
    let img =
        Image::parse(&synth::dos33_disk(254, &dos_files()), Some("dsk"), None).expect("image");
    let rep = img.track_report();
    assert_eq!(rep.len(), 35 * 2 + 34);
    assert!(
        rep.iter()
            .all(|l| l.scan.sectors.len() == 16 && l.scan.checksum_errors() == 0)
    );
    assert_eq!(rep[0].quarter, 0);
}

#[test]
fn unknown_sizes_and_empty_files_are_errors() {
    assert_eq!(Image::parse(&[], None, None).err(), Some(Error::Empty));
    assert!(matches!(
        Image::parse(&[1, 2, 3], None, None),
        Err(Error::UnknownFormat(3))
    ));
}

#[test]
fn rom_checks_by_size_and_reset_vector() {
    let r = rom::check(&synth::rom_12k(0xFA62)).expect("12k");
    assert_eq!(r.kind, RomKind::Main12k);
    assert_eq!((r.reset, r.reset_ok), (Some(0xFA62), Some(true)));
    assert_eq!(r.models, [Model::Ii, Model::IiPlus]);
    let r = rom::check(&synth::rom_16k(0xC25B)).expect("16k");
    assert_eq!(r.kind, RomKind::Main16k);
    assert_eq!(r.models, [Model::Iie, Model::IieEnhanced, Model::Iic]);
    let r = rom::check(&synth::rom_12k(0x1234)).expect("bad vector");
    assert_eq!(r.reset_ok, Some(false));
    assert!(r.models.is_empty());
    let mut two = synth::rom_16k(0xC25B);
    two.extend(synth::rom_16k(0xC25B));
    let r = rom::check(&two).expect("32k");
    assert_eq!(r.kind, RomKind::Main32k);
    assert_eq!(r.models, [Model::Iic]);
    assert_eq!(rom::check(&[0u8; 256]).expect("prom").kind, RomKind::DiskII);
    assert_eq!(rom::check(&[0u8; 2048]).expect("2k").kind, RomKind::Char2k);
    assert_eq!(rom::check(&[0u8; 4096]).expect("4k").kind, RomKind::Char4k);
    assert!(rom::check(&[0u8; 100]).is_err());
    assert_eq!(Model::IieEnhanced.name(), "iie-enh");
}

#[test]
fn crc32_matches_the_standard_check_value() {
    assert_eq!(crc32(b"123456789"), 0xCBF4_3926);
}
