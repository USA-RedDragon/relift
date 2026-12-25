//! The TRS-80 readers against synthetic files.

use relift_trs80_formats::cas::{Content, Speed};
use relift_trs80_formats::synth::{self, DmkShape, Jv3Sector};
use relift_trs80_formats::{Cas, Cmd, Dam, Dmk, Error, File, Jv1, Jv3, Kind, Machine, crc, jv3};

#[test]
fn cmd_blocks_transfer_and_name() {
    let img = synth::cmd(
        Some("DEMO"),
        &[
            (0x5200, synth::pattern(256, 1)),
            (0x5300, synth::pattern(254, 2)),
            (0x5400, synth::pattern(10, 3)),
        ],
        Some(0x5210),
    );
    let c = Cmd::parse(&img).expect("a module");
    assert_eq!(c.name.as_deref(), Some("DEMO"));
    assert_eq!(c.copyright, vec!["TEST".to_string()]);
    assert_eq!(c.transfer, Some(0x5210));
    let lens: Vec<usize> = c.blocks.iter().map(|b| b.data.len()).collect();
    assert_eq!(lens, vec![256, 254, 10]);
    assert_eq!(c.span(), Some((0x5200, 0x5409)));
    let m = c.memory(0xEE);
    assert_eq!(m[0x5200], 1);
    assert_eq!(m[0x5300], 2);
    assert_eq!(m[0x5409], 12);
    assert_eq!(m[0x540A], 0xEE);
    assert_eq!(c.trailing, 0);
}

#[test]
fn cmd_length_one_is_255_bytes() {
    let mut img = vec![0x01, 0x01, 0x00, 0x60];
    img.extend(synth::pattern(255, 0));
    img.extend([0x02, 0x02, 0x00, 0x60]);
    let c = Cmd::parse(&img).expect("a module");
    assert_eq!(c.blocks[0].data.len(), 255);
}

#[test]
fn cmd_skips_comment_records_and_flags_truncation() {
    let mut img = vec![0x20, 3, 1, 2, 3];
    img.extend(synth::cmd(None, &[(0x7000, vec![1, 2])], Some(0x7000)));
    let c = Cmd::parse(&img).expect("a module");
    assert_eq!(c.records[0].kind, 0x20);
    assert_eq!(c.blocks.len(), 1);
    let mut cut = synth::cmd(None, &[(0x7000, synth::pattern(20, 0))], None);
    cut.truncate(cut.len() - 5);
    assert_eq!(Cmd::parse(&cut), Err(Error::Truncated("CMD load block")));
}

#[test]
fn cas_system_500_baud() {
    let body = synth::system_body(
        "PROG",
        &[(0x7000, synth::pattern(256, 0)), (0x7100, vec![9, 8, 7])],
        0x7000,
        None,
    );
    let c = Cas::parse(&synth::tape(false, &body, 0)).expect("a tape");
    assert_eq!(c.speed, Speed::Low);
    assert_eq!(c.content, Content::System);
    assert_eq!(c.name.as_deref(), Some("PROG"));
    assert_eq!(c.blocks.len(), 2);
    assert_eq!(c.blocks[0].data.len(), 256);
    assert_eq!(c.entry, Some(0x7000));
    assert!(c.checksums_ok());
}

#[test]
fn cas_system_1500_baud_and_bad_checksum() {
    let body = synth::system_body("FAST", &[(0x8000, vec![1, 2, 3])], 0x8001, Some(0));
    let c = Cas::parse(&synth::tape(true, &body, 0)).expect("a tape");
    assert_eq!(c.speed, Speed::High);
    assert_eq!(c.entry, Some(0x8001));
    assert!(!c.blocks[0].checksum_ok);
    assert!(!c.checksums_ok());
    let f = File::parse(&synth::tape(true, &body, 0), Some("cas")).expect("a file");
    assert_eq!(f.machine(), Machine::Model3);
}

#[test]
fn cas_unaligned_bits_are_found() {
    let body = synth::system_body("SHIFT", &[(0x6000, vec![5; 4])], 0x6000, None);
    for shift in 1..8 {
        for high in [false, true] {
            let c = Cas::parse(&synth::tape(high, &body, shift)).expect("a tape");
            assert_eq!(c.entry, Some(0x6000), "shift {shift} high {high}");
            assert!(c.checksums_ok());
        }
    }
}

#[test]
fn cas_basic_and_level_one() {
    let c = Cas::parse(&synth::tape(
        false,
        &synth::basic_body(b'A', &[0x80, 0, 0]),
        0,
    ))
    .expect("a tape");
    assert_eq!(c.content, Content::Basic);
    assert_eq!(c.name.as_deref(), Some("A"));
    assert_eq!(c.payload, vec![0x80, 0, 0]);
    let l = synth::tape(
        false,
        &synth::level_one_body(0x4200, &synth::pattern(40, 3)),
        0,
    );
    let c = Cas::parse(&l).expect("a tape");
    assert_eq!(c.content, Content::LevelOne);
    let one = c.level_one.as_ref().expect("a program");
    assert_eq!((one.start, one.data.len()), (0x4200, 40));
    assert_eq!(
        File::parse(&l, Some("cas")).expect("a file").machine(),
        Machine::Model1
    );
}

#[test]
fn cas_without_sync_is_unsupported() {
    assert!(matches!(
        Cas::parse(&[0x12, 0x34, 0x56]),
        Err(Error::Unsupported(_))
    ));
}

#[test]
fn jv1_geometry_and_lookup() {
    for tracks in [35, 40, 80] {
        let d = Jv1::parse(&synth::jv1(tracks)).expect("a disk");
        assert_eq!(d.tracks, tracks);
        assert!(d.standard_tracks());
        assert_eq!(d.sectors.len(), tracks * 10);
    }
    let f = File::parse(&synth::jv1(35), None).expect("a file");
    assert_eq!(f.kind(), Kind::Jv1);
    let s = f.sector(17, 0, 3).expect("a sector");
    assert_eq!((s.data[0], s.data[1]), (17, 3));
    assert_eq!(s.dam, Dam::Deleted);
    assert_eq!(f.machine(), Machine::Model1);
    assert!(matches!(Jv1::parse(&[0; 300]), Err(Error::Unsupported(_))));
}

fn jv3_sectors() -> Vec<Jv3Sector> {
    let mut v = Vec::new();
    for track in 0..3u8 {
        for side in 0..2u8 {
            for sector in 0..18u8 {
                v.push(Jv3Sector {
                    track,
                    side,
                    sector,
                    flags: jv3::FLAG_DENSITY,
                    size_code: 1,
                });
            }
        }
    }
    v.push(Jv3Sector {
        track: 3,
        side: 0,
        sector: 0,
        flags: 0x60 | jv3::FLAG_CRC_ERROR,
        size_code: 0,
    });
    v.push(Jv3Sector {
        track: 3,
        side: 0,
        sector: 1,
        flags: 0,
        size_code: 2,
    });
    v
}

#[test]
fn jv3_sizes_flags_and_lookup() {
    let img = synth::jv3(&jv3_sectors(), 0xFF);
    let d = Jv3::parse(&img).expect("a disk");
    assert_eq!(d.sectors.len(), 3 * 2 * 18 + 2);
    assert!(!d.write_protected());
    let f = File::parse(&img, Some("dsk")).expect("a file");
    assert_eq!(f.kind(), Kind::Jv3);
    let s = f.sector(2, 1, 17).expect("a sector");
    assert_eq!(s.data.len(), 256);
    assert_eq!(&s.data[..3], &[2, 1, 17]);
    assert!(s.double_density);
    let s = f.sector(3, 0, 0).expect("a sector");
    assert_eq!(s.data.len(), 128);
    assert_eq!(s.dam, Dam::Deleted);
    assert!(!s.data_crc_ok);
    assert_eq!(f.sector(3, 0, 1).expect("a sector").data.len(), 512);
    assert_eq!(f.machine(), Machine::Model3);
}

#[test]
fn jv3_size_codes_are_inverted() {
    assert_eq!(jv3::sector_len(1, false), 128);
    assert_eq!(jv3::sector_len(0, false), 256);
    assert_eq!(jv3::sector_len(3, false), 512);
    assert_eq!(jv3::sector_len(2, false), 1024);
    assert_eq!(jv3::sector_len(2, true), 128);
    assert_eq!(jv3::sector_len(3, true), 256);
}

#[test]
fn jv3_bad_write_protect_and_truncation() {
    let mut img = synth::jv3(&jv3_sectors(), 0);
    let d = Jv3::parse(&img).expect("a disk");
    assert!(d.write_protected());
    img[jv3::WRITE_PROTECT] = 7;
    assert!(matches!(Jv3::parse(&img), Err(Error::Malformed(_))));
    let mut cut = synth::jv3(&jv3_sectors(), 0xFF);
    cut.truncate(cut.len() - 1);
    assert_eq!(Jv3::parse(&cut), Err(Error::Truncated("JV3 sector data")));
}

#[test]
fn crc_ccitt_known_values() {
    assert_eq!(crc::update(crc::PRESET, *b"123456789"), 0x29B1);
    assert_eq!(crc::update(crc::PRESET, [0xA1, 0xA1, 0xA1]), 0xCDB4);
}

fn shape(dd: bool) -> DmkShape {
    DmkShape {
        tracks: 3,
        sides: 2,
        sectors: if dd { 18 } else { 10 },
        first_sector: if dd { 1 } else { 0 },
        size_code: 1,
        double_density: dd,
        single_bytes: false,
        bad_crc: false,
    }
}

#[test]
fn dmk_double_density() {
    let img = synth::dmk(&shape(true));
    let d = Dmk::parse(&img).expect("a disk");
    assert_eq!(d.header.tracks, 3);
    assert_eq!(d.header.sides(), 2);
    assert_eq!(d.bad_pointers, 0);
    assert_eq!(d.sectors.len(), 3 * 2 * 18);
    assert!(d.sectors.iter().all(|s| s.id_crc_ok && s.data_crc_ok));
    let f = File::parse(&img, None).expect("a file");
    assert_eq!(f.kind(), Kind::Dmk);
    let s = f.sector(2, 1, 18).expect("a sector");
    assert_eq!(&s.data[..3], &[2, 1, 18]);
    assert_eq!(s.data.len(), 256);
    assert_eq!(f.machine(), Machine::Model3);
}

#[test]
fn dmk_single_density_doubled_and_single() {
    for single in [false, true] {
        let mut sh = shape(false);
        sh.single_bytes = single;
        sh.sides = 1;
        let img = synth::dmk(&sh);
        let d = Dmk::parse(&img).expect("a disk");
        assert_eq!(d.sectors.len(), 30, "single bytes {single}");
        assert!(d.sectors.iter().all(|s| s.data_crc_ok && !s.double_density));
        let f = File::parse(&img, Some("dmk")).expect("a file");
        assert_eq!(f.sector(1, 0, 9).expect("a sector").data[2], 9);
        assert_eq!(f.machine(), Machine::Model1);
    }
}

#[test]
fn dmk_crc_errors_are_reported() {
    let mut sh = shape(true);
    sh.bad_crc = true;
    let d = Dmk::parse(&synth::dmk(&sh)).expect("a disk");
    let bad: Vec<_> = d.sectors.iter().filter(|s| !s.data_crc_ok).collect();
    assert_eq!(bad.len(), 1);
    assert_eq!((bad[0].track, bad[0].side, bad[0].sector), (0, 0, 1));
}

#[test]
fn dmk_real_disk_and_truncation() {
    let mut img = synth::dmk(&shape(true));
    let n = img.len();
    let mut cut = img.clone();
    cut.truncate(n - 1);
    assert_eq!(Dmk::parse(&cut), Err(Error::Truncated("DMK tracks")));
    img[12..16].copy_from_slice(&0x1234_5678u32.to_le_bytes());
    assert!(matches!(Dmk::parse(&img), Err(Error::Unsupported(_))));
}

#[test]
fn sniffing_tells_the_kinds_apart() {
    let cmd = synth::cmd(Some("X"), &[(0x5200, vec![0; 8])], Some(0x5200));
    assert_eq!(File::parse(&cmd, None).expect("cmd").kind(), Kind::Cmd);
    let tape = synth::tape(false, &synth::basic_body(b'B', &[1]), 0);
    assert_eq!(File::parse(&tape, None).expect("cas").kind(), Kind::Cas);
    assert_eq!(File::parse(&[], None), Err(Error::Empty));
    assert!(matches!(
        File::parse(&[0x99; 100], None),
        Err(Error::Unsupported(_))
    ));
    let low = synth::cmd(None, &[(0x3000, vec![0; 4])], Some(0x3000));
    assert_eq!(
        File::parse(&low, Some("cmd")).expect("cmd").machine(),
        Machine::Model4
    );
}
