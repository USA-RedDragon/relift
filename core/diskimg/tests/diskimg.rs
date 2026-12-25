//! The disk image parsers against synthetic images.

use relift_diskimg::synth;
use relift_diskimg::{
    D88Disk, D88MediaType, FloppyFormat, FloppyImage, HddFormat, HddImage, ImageKind, NfdRevision,
    SectorDefect, detect_floppy_format, detect_image, load_floppy_image, load_floppy_images,
    load_hdd_image, load_image,
};
use relift_diskimg::{d88, error::FloppyError};

fn floppy_samples() -> Vec<(&'static str, FloppyFormat, Vec<u8>)> {
    let mut v = vec![
        ("d88", FloppyFormat::D88, synth::d88_small()),
        ("d77", FloppyFormat::D77, synth::d88_media(0x20, true)),
        ("hdm", FloppyFormat::Hdm, synth::hdm()),
        ("2d", FloppyFormat::TwoD, synth::two_d()),
        ("xdf", FloppyFormat::Xdf, synth::hdm()),
        ("fdi", FloppyFormat::Fdi, synth::fdi_2hd()),
        ("dim", FloppyFormat::Dim, synth::dim(0, &[0, 1, 5])),
        ("nfd", FloppyFormat::NfdR0, synth::nfd_r0()),
        ("nfd", FloppyFormat::NfdR1, synth::nfd_r1()),
        ("st", FloppyFormat::St, synth::st(80, 2, 9)),
        ("st", FloppyFormat::St, synth::st(82, 1, 10)),
        ("msa", FloppyFormat::Msa, synth::msa(2, 9, 0, 79)),
        ("msa", FloppyFormat::Msa, synth::msa(1, 10, 2, 5)),
        ("stx", FloppyFormat::Stx, synth::stx_protected()),
    ];
    for len in synth::IMG_SIZES {
        v.push(("img", FloppyFormat::Img, synth::img(len)));
    }
    v
}

fn hdd_samples() -> Vec<(&'static str, HddFormat, Vec<u8>)> {
    vec![
        ("hdi", HddFormat::Hdi, synth::hdi(10, 4, 33, 256)),
        ("nhd", HddFormat::Nhd, synth::nhd(6, 4, 17, 512)),
        ("thd", HddFormat::Thd, synth::thd(3)),
        ("h0", HddFormat::Raw, synth::raw_flat(2)),
        ("hdd", HddFormat::AtFlat, synth::at_flat(2)),
    ]
}

#[test]
fn every_floppy_round_trips() {
    for (ext, format, bytes) in floppy_samples() {
        let image = load_floppy_image(&bytes, Some(ext)).unwrap();
        assert_eq!(image.format, format, "{ext} {}", bytes.len());
        assert_eq!(image.to_bytes(), bytes, "{ext} {}", bytes.len());
        assert!(image.lossless_reemit_error().is_none());
    }
}

#[test]
fn every_hard_disk_round_trips() {
    for (ext, format, bytes) in hdd_samples() {
        let image = load_hdd_image(Some(ext), &bytes).unwrap();
        assert_eq!(image.format, format, "{ext}");
        assert_eq!(image.to_bytes(), bytes, "{ext}");
    }
}

#[test]
fn d88_sector_model() {
    let disk = D88Disk::from_bytes(&synth::d88_small()).unwrap();
    assert_eq!(disk.name, "SYNTH DISK");
    assert!(!disk.write_protected);
    assert_eq!(disk.media_type, D88MediaType::Disk2D);
    assert_eq!(disk.track_slot_count(), 4);
    assert_eq!(disk.sector_count(1), 4);
    let first = disk.sector_at_index(1, 0).unwrap();
    assert!(!first.recorded_in_mfm());
    assert_eq!(
        (first.cylinder, first.head, first.record, first.size_code),
        (0, 1, 1, 1)
    );
    assert_eq!(first.sector_count, 4);
    assert_eq!(first.data, synth::pattern(256, 9));
    let deleted = disk.sector_at_index(1, 1).unwrap();
    assert!(deleted.has_deleted_mark());
    assert_eq!(deleted.status, 0x10);
    assert_eq!(deleted.defect(), SectorDefect::None);
    let crc = disk.sector_at_index(1, 2).unwrap();
    assert_eq!(crc.defect(), SectorDefect::DataCrcError);
    let found = disk.find_sector(1, 1, 3, 1).unwrap();
    assert_eq!(found.record, 3);
    assert!(disk.find_sector(0, 0, 9, 1).is_none());
    assert_eq!(disk.track_sectors(3).len(), 4);
    assert!(disk.track_sectors(40).is_empty());
}

#[test]
fn d88_media_and_protect() {
    for (byte, media) in [
        (0x00, D88MediaType::Disk2D),
        (0x10, D88MediaType::Disk2DD),
        (0x20, D88MediaType::Disk2HD),
        (0x30, D88MediaType::Disk144),
    ] {
        for protect in [false, true] {
            let bytes = synth::d88_media(byte, protect);
            let disk = D88Disk::from_bytes(&bytes).unwrap();
            assert_eq!(disk.media_type, media);
            assert_eq!(disk.write_protected, protect);
            assert_eq!(disk.to_bytes(), bytes);
        }
    }
    let mut bad = synth::d88_media(0x20, false);
    bad[0x1B] = 0x70;
    assert!(matches!(
        D88Disk::from_bytes(&bad),
        Err(d88::D88Error::UnknownMediaType(0x70))
    ));
}

#[test]
fn d88_multi_disk() {
    let bytes = synth::d88_multi();
    let disks = d88::parse_multi(&bytes).unwrap();
    assert_eq!(disks.len(), 2);
    assert_eq!(disks[0].name, "SYNTH DISK");
    assert!(disks[1].write_protected);
    assert_eq!(d88::to_bytes_multi(&disks), bytes);
    let images = load_floppy_images(&bytes, Some("d88")).unwrap();
    assert_eq!(images.len(), 2);
    let first = load_floppy_image(&bytes, Some("d88")).unwrap();
    assert_eq!(first.to_bytes(), synth::d88_small());
}

#[test]
fn raw_floppy_sizes_pick_a_geometry() {
    let expected = [
        (327_680, D88MediaType::Disk2D, 40, 8),
        (368_640, D88MediaType::Disk2D, 40, 9),
        (655_360, D88MediaType::Disk2DD, 80, 8),
        (737_280, D88MediaType::Disk2DD, 80, 9),
        (1_228_800, D88MediaType::Disk2HD, 80, 15),
        (1_261_568, D88MediaType::Disk2HD, 77, 8),
        (1_474_560, D88MediaType::Disk2HD, 80, 18),
    ];
    for (len, media, cylinders, sectors) in expected {
        let image = FloppyImage::from_img_bytes(&synth::img(len)).unwrap();
        assert_eq!(image.media_type, media, "{len}");
        let g = image.physical_geometry().unwrap();
        assert_eq!(
            (g.cylinders, g.heads, g.sectors_per_track),
            (cylinders, 2, sectors)
        );
        assert_eq!(image.to_bytes(), synth::img(len));
    }
}

#[test]
fn hdm_two_d_and_xdf_layouts() {
    let hdm = FloppyImage::from_hdm_bytes(&synth::hdm()).unwrap();
    let g = hdm.physical_geometry().unwrap();
    assert_eq!(
        (g.cylinders, g.heads, g.sectors_per_track, g.sector_size),
        (77, 2, 8, 1024)
    );
    assert_eq!(hdm.disk().sector_at_index(3, 2).unwrap().record, 3);
    let two_d = FloppyImage::from_2d_bytes(&synth::two_d()).unwrap();
    let g = two_d.physical_geometry().unwrap();
    assert_eq!(
        (g.cylinders, g.sectors_per_track, g.sector_size),
        (40, 16, 256)
    );
    let xdf = FloppyImage::from_xdf_bytes(&synth::hdm()).unwrap();
    assert_eq!(xdf.format, FloppyFormat::Xdf);
    assert_eq!(xdf.to_bytes(), synth::hdm());
}

#[test]
fn fdi_media_codes_and_geometry() {
    for (code, media, cylinders, sectors, size) in [
        (0x90, D88MediaType::Disk2HD, 77, 8, 1024),
        (0x30, D88MediaType::Disk2HD, 80, 18, 512),
        (0x10, D88MediaType::Disk2DD, 80, 16, 256),
        (0x70, D88MediaType::Disk2DD, 80, 9, 512),
        (0x50, D88MediaType::Disk2D, 40, 16, 256),
    ] {
        let bytes = synth::fdi(code, cylinders, sectors, size);
        let image = FloppyImage::from_fdi_bytes(&bytes).unwrap();
        assert_eq!(image.media_type, media);
        let g = image.physical_geometry().unwrap();
        assert_eq!(u32::from(g.cylinders), cylinders);
        assert_eq!(u32::from(g.sectors_per_track), sectors);
        assert_eq!(u32::from(g.sector_size), size);
        assert_eq!(image.to_bytes(), bytes);
    }
}

#[test]
fn dim_tracks_and_media() {
    for media in [0u8, 1, 2, 3, 9] {
        let bytes = synth::dim(media, &[0, 2, 3]);
        let image = FloppyImage::from_dim_bytes(&bytes).unwrap();
        assert_eq!(image.format, FloppyFormat::Dim);
        assert_eq!(image.to_bytes(), bytes, "media {media}");
    }
    let bytes = synth::dim(0, &[0, 1]);
    let image = FloppyImage::from_dim_bytes(&bytes).unwrap();
    assert_eq!(
        image.disk().sector_at_index(0, 0).unwrap().data,
        synth::pattern(1024, 20)
    );
    assert_eq!(
        image.disk().sector_at_index(4, 0).unwrap().data,
        vec![0xE5; 1024]
    );
}

#[test]
fn nfd_r0_and_r1_metadata() {
    let r0 = FloppyImage::from_nfd_bytes(&synth::nfd_r0()).unwrap();
    assert_eq!(r0.format, FloppyFormat::NfdR0);
    assert_eq!(r0.nfd_extra().unwrap().revision(), NfdRevision::R0);
    assert_eq!(r0.disk().sector_count(1), 8);
    assert!(!r0.disk().sector_at_index(1, 0).unwrap().recorded_in_mfm());
    assert!(r0.disk().sector_at_index(1, 1).unwrap().has_deleted_mark());
    assert_eq!(r0.disk().media_type, D88MediaType::Disk2DD);

    let r1 = FloppyImage::from_nfd_bytes(&synth::nfd_r1()).unwrap();
    assert_eq!(r1.format, FloppyFormat::NfdR1);
    assert!(r1.disk().write_protected);
    assert_eq!(r1.disk().media_type, D88MediaType::Disk2HD);
    assert_eq!(r1.disk().sector_count(0), 4);
    let extra = r1.nfd_extra().unwrap();
    assert_eq!(extra.revision(), NfdRevision::R1);
    assert!(r1.lossless_reemit_error().is_none());
}

#[test]
fn hdd_geometry_and_sector_reads() {
    let hdi = HddImage::from_hdi(&synth::hdi(10, 4, 33, 256)).unwrap();
    assert_eq!(
        (
            hdi.geometry.cylinders,
            hdi.geometry.heads,
            hdi.geometry.sectors_per_track
        ),
        (10, 4, 33)
    );
    assert_eq!(hdi.geometry.total_sectors(), 1320);
    assert_eq!(
        hdi.read_sector(0).unwrap(),
        &synth::pattern(256 * 1320, 11)[..256]
    );
    assert!(hdi.read_sector(1320).is_none());
    let nhd = HddImage::from_nhd(&synth::nhd(6, 4, 17, 512)).unwrap();
    assert_eq!(nhd.geometry.sector_size, 512);
    assert_eq!(nhd.geometry.total_bytes(), 6 * 4 * 17 * 512);
    let thd = HddImage::from_thd(&synth::thd(3)).unwrap();
    assert_eq!(
        (thd.geometry.heads, thd.geometry.sectors_per_track),
        (8, 33)
    );
    let raw = HddImage::from_raw_flat(synth::raw_flat(2)).unwrap();
    assert_eq!(raw.geometry.cylinders, 2);
    let at = HddImage::from_at_flat(synth::at_flat(2)).unwrap();
    assert_eq!((at.geometry.heads, at.geometry.sectors_per_track), (16, 63));
    let mut copy = hdi.clone();
    assert!(copy.write_sector(5, &[0xAA; 256]));
    assert!(!copy.write_sector(5, &[0xAA; 10]));
    assert_eq!(copy.read_sector(5).unwrap(), &[0xAA; 256][..]);
    assert_ne!(copy.to_bytes(), hdi.to_bytes());
}

#[test]
fn detection_by_content_and_extension() {
    assert_eq!(
        detect_floppy_format(&synth::d88_small(), None),
        Ok(FloppyFormat::D88)
    );
    assert_eq!(
        detect_floppy_format(&synth::d88_multi(), None),
        Ok(FloppyFormat::D88)
    );
    assert_eq!(
        detect_floppy_format(&synth::nfd_r0(), None),
        Ok(FloppyFormat::NfdR0)
    );
    assert_eq!(
        detect_floppy_format(&synth::nfd_r1(), Some("img")),
        Ok(FloppyFormat::NfdR1)
    );
    assert_eq!(
        detect_floppy_format(&synth::fdi_2hd(), None),
        Ok(FloppyFormat::Fdi)
    );
    assert_eq!(
        detect_floppy_format(&synth::dim(0, &[0]), None),
        Ok(FloppyFormat::Dim)
    );
    assert_eq!(
        detect_floppy_format(&synth::hdm(), None),
        Ok(FloppyFormat::Hdm)
    );
    assert_eq!(
        detect_floppy_format(&synth::hdm(), Some("XDF")),
        Ok(FloppyFormat::Xdf)
    );
    assert_eq!(
        detect_floppy_format(&synth::hdm(), Some("tfd")),
        Ok(FloppyFormat::Hdm)
    );
    assert_eq!(
        detect_floppy_format(&synth::two_d(), None),
        Ok(FloppyFormat::TwoD)
    );
    assert_eq!(
        detect_floppy_format(&synth::two_d(), Some("img")),
        Ok(FloppyFormat::Img)
    );
    assert_eq!(
        detect_floppy_format(&synth::img(1_474_560), None),
        Ok(FloppyFormat::Img)
    );
    for ext in ["d88", "d98", "88d", "98d", "d68"] {
        assert_eq!(detect_floppy_format(&[], Some(ext)), Ok(FloppyFormat::D88));
    }
    assert_eq!(
        detect_floppy_format(&[1, 2, 3], None),
        Err(FloppyError::UnrecognizedFormat)
    );
    assert_eq!(
        detect_image(&synth::nhd(2, 2, 2, 256), None),
        Ok(ImageKind::Hdd(HddFormat::Nhd))
    );
    assert_eq!(
        detect_image(&synth::hdi(2, 2, 2, 256), None),
        Ok(ImageKind::Hdd(HddFormat::Hdi))
    );
    assert_eq!(
        detect_image(&synth::thd(2), Some("thd")),
        Ok(ImageKind::Hdd(HddFormat::Thd))
    );
    assert!(load_image(&synth::hdm(), None).is_ok());
}

#[test]
fn wrong_sizes_are_errors() {
    assert!(FloppyImage::from_hdm_bytes(&synth::hdm()[1..]).is_err());
    assert!(FloppyImage::from_2d_bytes(&[0; 10]).is_err());
    assert!(FloppyImage::from_xdf_bytes(&[]).is_err());
    assert!(FloppyImage::from_img_bytes(&[0; 100]).is_err());
    assert!(HddImage::from_nhd(&synth::hdi(2, 2, 2, 256)).is_err());
    assert!(HddImage::from_raw_flat(vec![0; 1000]).is_err());
    assert!(HddImage::from_at_flat(Vec::new()).is_err());
    assert!(load_hdd_image(Some("zip"), &[0; 4]).is_err());
}

fn parse_everything(bytes: &[u8]) {
    for ext in [
        None,
        Some("d88"),
        Some("hdm"),
        Some("nfd"),
        Some("fdi"),
        Some("dim"),
        Some("img"),
        Some("hdi"),
        Some("nhd"),
        Some("thd"),
        Some("hdd"),
    ] {
        let _ = load_image(bytes, ext);
    }
    let _ = load_floppy_images(bytes, Some("d88"));
    for format in [
        FloppyFormat::D88,
        FloppyFormat::D77,
        FloppyFormat::Hdm,
        FloppyFormat::NfdR0,
        FloppyFormat::NfdR1,
        FloppyFormat::TwoD,
        FloppyFormat::Dim,
        FloppyFormat::Xdf,
        FloppyFormat::Img,
        FloppyFormat::Fdi,
        FloppyFormat::St,
        FloppyFormat::Msa,
        FloppyFormat::Stx,
    ] {
        if let Ok(image) = FloppyImage::parse_as(format, bytes) {
            let _ = image.to_bytes();
            let _ = image.physical_geometry();
        }
    }
}

fn truncation_points(len: usize) -> Vec<usize> {
    let mut points: Vec<usize> = (0..len.min(300)).collect();
    let mut at = 300;
    while at < len {
        points.push(at);
        at += (len / 23).max(1);
    }
    points.push(len.saturating_sub(1));
    points
}

#[test]
fn truncations_of_every_image_never_panic() {
    let mut all: Vec<Vec<u8>> = floppy_samples().into_iter().map(|s| s.2).collect();
    all.extend(hdd_samples().into_iter().map(|s| s.2));
    all.push(synth::d88_multi());
    for bytes in &all {
        for cut in truncation_points(bytes.len()) {
            parse_everything(&bytes[..cut]);
        }
    }
}

#[test]
fn corrupted_headers_never_panic() {
    let mut all: Vec<Vec<u8>> = floppy_samples().into_iter().map(|s| s.2).collect();
    all.extend(hdd_samples().into_iter().map(|s| s.2));
    all.push(synth::d88_multi());
    for bytes in &all {
        let head = bytes.len().min(0x130);
        let mut tail_start = 0usize;
        for at in (0..head)
            .step_by(3)
            .chain(0x2B0.min(bytes.len())..(0x2B0 + 48).min(bytes.len()))
        {
            for value in [0x00u8, 0x80, 0xFF] {
                let mut copy = bytes.clone();
                copy[at] = value;
                parse_everything(&copy);
                tail_start += 1;
            }
        }
        assert!(tail_start > 0);
    }
}

#[test]
fn garbage_never_panics() {
    let mut state = 0x1234_5678u32;
    let mut next = || {
        state = state.wrapping_mul(1_664_525).wrapping_add(1_013_904_223);
        (state >> 24) as u8
    };
    for len in [
        0usize, 1, 15, 31, 32, 255, 256, 512, 0x2B0, 0x120, 4096, 5000, 70_000,
    ] {
        for _ in 0..4 {
            let garbage: Vec<u8> = (0..len).map(|_| next()).collect();
            parse_everything(&garbage);
        }
        parse_everything(&vec![0u8; len]);
        parse_everything(&vec![0xFFu8; len]);
    }
}

#[test]
fn dsk_and_edsk_round_trip() {
    use relift_diskimg::edsk::{self, Edsk};
    for bytes in [
        synth::dsk(40, 0xC1),
        synth::dsk(40, 0x41),
        synth::dsk(40, 0x01),
        synth::edsk_protected(),
    ] {
        assert!(edsk::has_magic(&bytes));
        let disk = Edsk::from_bytes(&bytes).unwrap();
        assert_eq!(disk.to_bytes(), bytes);
        assert!(disk.reemit_error().is_none());
    }
}

#[test]
fn dsk_sector_model() {
    use relift_diskimg::edsk::Edsk;
    let disk = Edsk::from_bytes(&synth::dsk(40, 0x41)).unwrap();
    assert!(!disk.extended);
    assert_eq!((disk.tracks_per_side, disk.sides), (40, 1));
    assert_eq!(disk.creator(), "relift synth");
    let t = disk.track(3, 0).unwrap();
    assert_eq!(
        (t.track_number(), t.size_code(), t.gap3(), t.filler()),
        (Some(3), Some(2), Some(0x52), Some(0xE5))
    );
    assert_eq!(t.sectors.len(), 9);
    assert_eq!(
        (t.sectors[0].c, t.sectors[0].r, t.sectors[0].n),
        (3, 0x41, 2)
    );
    assert_eq!(t.sectors[4].data, synth::pattern(512, 31));
    assert!(disk.track(40, 0).is_none());
    assert!(disk.track(0, 1).is_none());
}

#[test]
fn edsk_keeps_protection_details() {
    use relift_diskimg::edsk::Edsk;
    let disk = Edsk::from_bytes(&synth::edsk_protected()).unwrap();
    assert!(disk.extended);
    let t = disk.track(1, 0).unwrap();
    let ids: Vec<(u8, u8, u8)> = t.sectors.iter().map(|s| (s.c, s.h, s.r)).collect();
    assert_eq!(
        ids,
        [
            (1, 0, 0xC1),
            (1, 0, 0xC1),
            (39, 1, 0xC5),
            (1, 0, 0xC2),
            (1, 0, 0xC3),
            (1, 0, 0xC4)
        ]
    );
    assert_eq!(t.sectors[1].data, synth::pattern(512, 31));
    let weak = &t.sectors[3];
    assert_eq!(weak.copies(), 3);
    assert_eq!(weak.copy(2).unwrap(), synth::pattern(512, 43).as_slice());
    assert!(weak.copy(3).is_none());
    assert!(weak.data_crc_error() && !weak.id_crc_error());
    assert!(t.sectors[4].deleted());
    let short = &t.sectors[5];
    assert_eq!(
        (short.nominal_size(), short.data.len(), short.copies()),
        (8192, 6144, 1)
    );
    let blank = disk.track(2, 0).unwrap();
    assert!(blank.is_blank());
    let unformatted = disk.track(3, 0).unwrap();
    assert!(unformatted.header.is_none() && !unformatted.is_blank());
}

#[test]
fn edsk_writes_changes_back() {
    use relift_diskimg::edsk::Edsk;
    let mut disk = Edsk::from_bytes(&synth::edsk_protected()).unwrap();
    let t = &mut disk.tracks[0];
    t.sectors[0].data = synth::pattern(512, 99);
    t.sectors.push(relift_diskimg::edsk::EdskSector {
        c: 0,
        h: 0,
        r: 0xCA,
        n: 3,
        st1: 0,
        st2: 0,
        length_field: 0,
        data: synth::pattern(1024, 98),
    });
    assert!(disk.reemit_error().is_none());
    let again = Edsk::from_bytes(&disk.to_bytes()).unwrap();
    assert_eq!(again.tracks[0].sectors.len(), 10);
    assert_eq!(again.tracks[0].sectors[0].data, synth::pattern(512, 99));
    assert_eq!(again.tracks[0].sectors[9].data, synth::pattern(1024, 98));
    assert_eq!(again.tracks[1], disk.tracks[1]);
    let mut standard = Edsk::from_bytes(&synth::dsk(2, 0xC1)).unwrap();
    standard.tracks[1].sectors[0].data.push(0);
    assert!(standard.reemit_error().is_some());
}

#[test]
fn malformed_dsk_is_an_error() {
    use relift_diskimg::edsk::{Edsk, EdskError};
    assert_eq!(Edsk::from_bytes(b"MV - CPC"), Err(EdskError::TooSmall));
    let mut bytes = synth::dsk(2, 0xC1);
    assert!(Edsk::from_bytes(&bytes[..bytes.len() - 1]).is_err());
    bytes[0x31] = 3;
    assert!(matches!(
        Edsk::from_bytes(&bytes),
        Err(EdskError::BadGeometry { .. })
    ));
    let mut e = synth::edsk_protected();
    e[256 + 0x15] = 30;
    assert!(matches!(
        Edsk::from_bytes(&e),
        Err(EdskError::TooManySectors { .. })
    ));
    let mut e = synth::edsk_protected();
    e[256] = b'X';
    assert!(matches!(
        Edsk::from_bytes(&e),
        Err(EdskError::BadTrackSignature { .. })
    ));
    let full = synth::edsk_protected();
    for cut in (0..full.len()).step_by(97) {
        let _ = Edsk::from_bytes(&full[..cut]);
    }
    for i in (0..512).step_by(3) {
        let mut m = full.clone();
        m[i] ^= 0xA5;
        let _ = Edsk::from_bytes(&m).map(|d| d.to_bytes());
    }
}

#[test]
fn dsk_joins_the_floppy_model() {
    use relift_diskimg::tracks::{FLAG_DATA_CRC, FLAG_DELETED, Track};
    use relift_diskimg::{Tracks, edsk};
    let bytes = synth::edsk_protected();
    assert_eq!(
        detect_floppy_format(&bytes, None).unwrap(),
        FloppyFormat::Dsk
    );
    assert_eq!(
        detect_floppy_format(&synth::dsk(2, 0xC1), Some("img")).unwrap(),
        FloppyFormat::Dsk
    );
    let image = load_floppy_image(&bytes, None).unwrap();
    assert_eq!(image.format, FloppyFormat::Dsk);
    assert_eq!(image.to_bytes(), bytes);
    assert!(image.lossless_reemit_error().is_none());
    let weak = image
        .track_sectors(2)
        .iter()
        .find(|s| s.record == 0xC2)
        .unwrap();
    let extra = weak.extra.as_deref().unwrap();
    assert_eq!(extra.weak_copies.len(), 2);
    assert_eq!(extra.st1, Some(edsk::ST1_DE));
    assert_eq!(weak.defect(), SectorDefect::DataCrcError);
    assert_eq!(image.track_sectors(2).len(), 6);
    assert!(image.track_extra(4).is_some());
    assert_eq!(image.sector_count(6), 0);
    let tracks = Tracks::from_floppy(&image).unwrap();
    assert_eq!(tracks.tracks.len(), 4);
    assert_eq!(tracks.tracks[3], Track::Unformatted);
    let Track::Sectors(t) = &tracks.tracks[1] else {
        panic!("sector track")
    };
    assert_eq!(t.sectors[3].copies.len(), 3);
    assert_eq!(t.sectors[3].flags & FLAG_DATA_CRC, FLAG_DATA_CRC);
    assert_eq!(t.sectors[4].flags & FLAG_DELETED, FLAG_DELETED);
    assert_eq!(t.sectors[5].copies[0].len(), 6144);
    assert_eq!(t.sectors[2].id, [39, 1, 0xC5, 2]);
    let Track::Sectors(blank) = &tracks.tracks[2] else {
        panic!("blank track")
    };
    assert!(blank.sectors.is_empty());
}

#[test]
fn dsk_writes_model_changes_back() {
    let bytes = synth::edsk_protected();
    let mut image = load_floppy_image(&bytes, Some("dsk")).unwrap();
    image
        .find_sector_on_track_index_mut(0, 0, 0, 0xC1, 2)
        .unwrap()
        .data[0] ^= 0xFF;
    let changed = image.to_bytes();
    assert_ne!(changed, bytes);
    let again = load_floppy_image(&changed, None).unwrap();
    assert_eq!(
        again.track_sectors(0)[0].data[0],
        image.track_sectors(0)[0].data[0]
    );
    assert_eq!(again.to_bytes(), changed);
}

#[test]
fn every_floppy_becomes_rlfloppy_and_back() {
    use relift_diskimg::Tracks;
    let mut all = floppy_samples();
    all.push(("dsk", FloppyFormat::Dsk, synth::edsk_protected()));
    all.push(("dsk", FloppyFormat::Dsk, synth::dsk(40, 0xC1)));
    for (ext, _, bytes) in all {
        let image = load_floppy_image(&bytes, Some(ext)).unwrap();
        let tracks = Tracks::from_floppy(&image).unwrap();
        let file = tracks.to_bytes().unwrap();
        assert_eq!(&file[..8], b"RLFLOPPY");
        let back = Tracks::from_bytes(&file).unwrap();
        assert_eq!(back, tracks, "{ext}");
        assert_eq!(back.to_bytes().unwrap(), file, "{ext}");
        let disk = back.to_d88("").unwrap();
        for i in 0..image.track_slot_count() {
            let a = image.track_sectors(i);
            let b = disk.track_sectors(i);
            assert_eq!(a.len(), b.len(), "{ext} track {i}");
            for (x, y) in a.iter().zip(b) {
                assert_eq!(
                    (x.cylinder, x.head, x.record, x.size_code),
                    (y.cylinder, y.head, y.record, y.size_code),
                    "{ext} track {i}"
                );
                assert_eq!(x.data, y.data, "{ext} track {i}");
                assert_eq!(x.recorded_in_mfm(), y.recorded_in_mfm(), "{ext} track {i}");
                assert_eq!(x.defect(), y.defect(), "{ext} track {i}");
                assert_eq!(
                    x.has_deleted_mark(),
                    y.has_deleted_mark(),
                    "{ext} track {i}"
                );
            }
        }
    }
}

#[test]
fn rlfloppy_media_speed_and_cells() {
    use relift_diskimg::Tracks;
    use relift_diskimg::tracks::{CELL_MFM_HD_360, FLAG_FM, Form, Sector, SectorTrack, Track};
    let image = load_floppy_image(&synth::hdm(), Some("hdm")).unwrap();
    let tracks = Tracks::from_floppy(&image).unwrap();
    assert_eq!((tracks.cylinders, tracks.heads, tracks.rpm), (77, 2, 360));
    assert_eq!(tracks.form, Form::Inch525);
    let Track::Sectors(t) = &tracks.tracks[0] else {
        panic!("sector track")
    };
    assert_eq!(t.cell, CELL_MFM_HD_360);
    let fm = load_floppy_image(&synth::d88_small(), None).unwrap();
    let ft = Tracks::from_floppy(&fm).unwrap();
    assert_eq!((ft.heads, ft.rpm, ft.form), (2, 300, Form::Inch525));
    let Track::Sectors(t1) = &ft.tracks[1] else {
        panic!("sector track")
    };
    assert!(t1.mfm);
    assert_eq!(t1.sectors[0].flags & FLAG_FM, FLAG_FM);
    assert_eq!(t1.sectors[1].flags & FLAG_FM, 0);
    let custom = Tracks {
        cylinders: 1,
        heads: 1,
        form: Form::Inch35,
        write_protected: true,
        rpm: 300,
        tracks: vec![Track::Sectors(SectorTrack {
            mfm: true,
            cell: 2000,
            gaps: [80, 50, 22, 84],
            filler: 0x4E,
            sectors: vec![Sector {
                id: [5, 0, 1, 2],
                flags: FLAG_FM,
                copies: vec![vec![1; 512], vec![2; 512]],
                fuzzy: Some(vec![0x0F; 512]),
                position: Some(1234),
                read_time: 17000,
                st1: 0x20,
                st2: 0x20,
            }],
            raw: Some((vec![0x4E; 6250], 146)),
        })],
    };
    let file = custom.to_bytes().unwrap();
    let back = Tracks::from_bytes(&file).unwrap();
    assert_eq!(back, custom);
    let disk = back.to_d88("x").unwrap();
    let again = Tracks::from_d88(&disk).unwrap();
    let (Track::Sectors(a), Track::Sectors(b)) = (&custom.tracks[0], &again.tracks[0]) else {
        panic!("sector tracks")
    };
    assert_eq!(a.sectors[0].copies, b.sectors[0].copies);
    assert_eq!(a.sectors[0].fuzzy, b.sectors[0].fuzzy);
    assert_eq!(a.sectors[0].position, b.sectors[0].position);
    assert_eq!(a.sectors[0].read_time, b.sectors[0].read_time);
    assert_eq!(
        (a.sectors[0].st1, a.sectors[0].st2),
        (b.sectors[0].st1, b.sectors[0].st2)
    );
    assert_eq!(a.raw, b.raw);
    let cells = Tracks {
        tracks: vec![Track::Cells {
            cells: vec![10, 20, 0x1000_0030, 0x3000_0040],
            splice: 5,
        }],
        ..custom.clone()
    };
    let file = cells.to_bytes().unwrap();
    assert_eq!(Tracks::from_bytes(&file).unwrap(), cells);
    assert!(cells.to_d88("").is_err());
    let unsorted = Tracks {
        tracks: vec![Track::Cells {
            cells: vec![20, 10],
            splice: 0,
        }],
        ..custom
    };
    assert!(unsorted.to_bytes().is_err());
}

#[test]
fn rlfloppy_malformed_never_panics() {
    use relift_diskimg::Tracks;
    let image = load_floppy_image(&synth::edsk_protected(), None).unwrap();
    let file = Tracks::from_floppy(&image).unwrap().to_bytes().unwrap();
    for cut in truncation_points(file.len()) {
        let _ = Tracks::from_bytes(&file[..cut]);
    }
    for at in (0..file.len().min(600)).step_by(2) {
        for value in [0x00u8, 0x7F, 0xFF] {
            let mut copy = file.clone();
            copy[at] = value;
            let _ = Tracks::from_bytes(&copy);
        }
    }
    let mut bad = file.clone();
    bad[8] = 2;
    assert!(Tracks::from_bytes(&bad).is_err());
    assert!(Tracks::from_bytes(b"RLFLOPP").is_err());
}
