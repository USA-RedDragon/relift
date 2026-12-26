//! The disc to RLFLOPPY converter against synthetic discs, and the fixture
//! the runtime's 1770 test reads through the full path.

use relift_bbc_formats::synth::{DiscFile, dsd, side};
use relift_bbc_formats::{Boot, Disc, Sides, from_rlfloppy, to_rlfloppy};

fn pattern(sectors: usize, seed: u8) -> Vec<u8> {
    let mut v = side(
        "SYNTHETIC D1",
        Boot::Run,
        sectors as u32,
        &[DiscFile {
            dir: '$',
            name: "!BOOT",
            load: 0x1900,
            exec: 0x1900,
            locked: false,
            data: b"*RUN CODE\r",
        }],
    );
    for (i, b) in v.iter_mut().enumerate().skip(1024) {
        *b = (i as u8).wrapping_mul(7).wrapping_add(seed);
    }
    v
}

#[test]
fn an_ssd_round_trips_through_the_floppy_layout() {
    let ssd = pattern(40, 0);
    let disc = Disc::parse(&ssd, Some(Sides::Single)).unwrap();
    let file = to_rlfloppy(&disc).unwrap();
    assert_eq!(&file[..8], b"RLFLOPPY");
    assert_eq!(u16::from_le_bytes([file[12], file[13]]), 4);
    assert_eq!(file[14], 1);
    assert_eq!(file[15], 1);
    let sides = from_rlfloppy(&file).unwrap();
    assert_eq!(sides.len(), 1);
    assert_eq!(sides[0], ssd);
}

#[test]
fn a_dsd_keeps_each_side_on_its_own_head() {
    let (a, b) = (pattern(30, 1), pattern(30, 9));
    let image = dsd(&a, &b);
    let disc = Disc::parse(&image, Some(Sides::Double)).unwrap();
    let file = to_rlfloppy(&disc).unwrap();
    assert_eq!(file[14], 2);
    let sides = from_rlfloppy(&file).unwrap();
    assert_eq!(sides, vec![a, b]);
}

#[test]
fn sector_ids_are_track_side_sector_and_n_one() {
    let disc = Disc::parse(&pattern(20, 0), Some(Sides::Single)).unwrap();
    let f = to_rlfloppy(&disc).unwrap();
    let table = u32::from_le_bytes([f[20], f[21], f[22], f[23]]) as usize;
    let e = table + 32;
    assert_eq!(f[e], 2);
    assert_eq!(f[e + 1], 0);
    assert_eq!(u16::from_le_bytes([f[e + 2], f[e + 3]]), 10);
    assert_eq!(
        u32::from_le_bytes([f[e + 4], f[e + 5], f[e + 6], f[e + 7]]),
        4000
    );
    let tab = u32::from_le_bytes([f[e + 8], f[e + 9], f[e + 10], f[e + 11]]) as usize;
    for r in 0..10 {
        let s = tab + r * 28;
        assert_eq!(&f[s..s + 4], &[1, 0, r as u8, 1]);
    }
}

#[test]
fn a_short_ssd_pads_to_whole_tracks_and_bad_files_are_refused() {
    let ssd = pattern(12, 0);
    let disc = Disc::parse(&ssd, Some(Sides::Single)).unwrap();
    let sides = from_rlfloppy(&to_rlfloppy(&disc).unwrap()).unwrap();
    assert_eq!(sides[0].len(), 5120);
    assert_eq!(&sides[0][..ssd.len()], &ssd[..]);
    assert!(from_rlfloppy(b"nope").is_err());
    let mut f = to_rlfloppy(&disc).unwrap();
    f[32] = 1;
    assert!(from_rlfloppy(&f).is_err());
}

#[test]
fn the_runtime_fixture_is_the_converted_two_track_disc() {
    let disc = Disc::parse(&pattern(20, 3), Some(Sides::Single)).unwrap();
    let file = to_rlfloppy(&disc).unwrap();
    let mut text = String::from(
        "/** @file fixture_bytes.h\n * @brief A synthetic two track SSD as relift-bbc-formats' converter writes it; checked by guests/bbc/formats/tests/rlfloppy.rs. */\nstatic const unsigned char bbc_disc[] = {\n",
    );
    for chunk in file.chunks(12) {
        text.push_str("   ");
        for b in chunk {
            text.push_str(&format!(" 0x{b:02x},"));
        }
        text.push('\n');
    }
    text.push_str("};\n");
    let path = concat!(
        env!("CARGO_MANIFEST_DIR"),
        "/../../../runtime/guests/bbc/tests/fixture_bytes.h"
    );
    assert_eq!(
        std::fs::read_to_string(path).unwrap(),
        text,
        "fixture_bytes.h is stale"
    );
}
