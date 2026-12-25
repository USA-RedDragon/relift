//! The RLFLOPPY writer against the runtime's C reader (a fixture this test
//! writes, which `runtime/chips/floppy/tests/rust_fixture_test.c` loads and
//! saves back byte for byte), [`SectorTrack::standard`] and
//! [`decode_cells`] on hand-built FM and MFM flux.

use std::path::PathBuf;

use relift_diskimg::tracks::{
    DecodedSector, FLAG_DATA_CRC, FLAG_DELETED, FLAG_ID_CRC, FLAG_NO_DAM, Form, Sector,
    SectorTrack, Track, Tracks, decode_cells,
};

fn pattern(t: u32, s: u32, copy: u32, len: usize) -> Vec<u8> {
    (0..len as u32)
        .map(|i| (t * 97 + s * 31 + copy * 0x40 + i * 7) as u8)
        .collect()
}

fn sector(id: [u8; 4], data: Vec<u8>) -> Sector {
    Sector {
        id,
        flags: 0,
        copies: vec![data],
        fuzzy: None,
        position: None,
        read_time: 0,
        st1: 0,
        st2: 0,
    }
}

fn fixture() -> Tracks {
    let mut s1 = sector([0, 0, 2, 0], pattern(0, 1, 0, 128));
    s1.flags = FLAG_DATA_CRC | FLAG_DELETED;
    s1.copies.push(pattern(0, 1, 1, 128));
    s1.copies.push(pattern(0, 1, 2, 128));
    s1.read_time = 16400;
    s1.position = Some(1234);
    s1.fuzzy = Some((0..128u32).map(|i| (i * 13) as u8).collect());
    s1.st1 = 0x20;
    s1.st2 = 0x20;
    let mut s2 = sector([40, 1, 0xF0, 6], Vec::new());
    s2.flags = FLAG_NO_DAM;
    let mut fm = sector([0, 1, 1, 0], pattern(1, 0, 0, 125));
    fm.flags = FLAG_ID_CRC;
    let mut t1 = SectorTrack::standard(false, 4000, vec![fm]);
    t1.raw = Some(((0..300u32).map(|i| (i * 5 + 3) as u8).collect(), 7));
    Tracks {
        cylinders: 2,
        heads: 2,
        form: Form::Inch525,
        write_protected: true,
        rpm: 360,
        tracks: vec![
            Track::Sectors(SectorTrack::standard(
                true,
                1200,
                vec![sector([0, 0, 1, 1], pattern(0, 0, 0, 256)), s1, s2],
            )),
            Track::Sectors(t1),
            Track::Cells {
                cells: vec![100, 2100, (1 << 28) | 5000, (3 << 28) | 9000, 199_999_999],
                splice: 4242,
            },
            Track::Unformatted,
        ],
    }
}

fn c_array(bytes: &[u8]) -> String {
    let mut s = String::from(
        "/** @file fixture_bytes.h\n * @brief fixture.rlfloppy as a C array, written by core/diskimg/tests/tracks_c.rs with RELIFT_BLESS=1. */\nstatic const unsigned char rust_fixture[] = {\n",
    );
    for line in bytes.chunks(12) {
        s.push_str("   ");
        for b in line {
            s.push_str(&format!(" 0x{b:02x},"));
        }
        s.push('\n');
    }
    s.push_str("};\n");
    s
}

#[test]
fn fixture_matches_the_committed_c_fixture() {
    let bytes = fixture().to_bytes().expect("the fixture writes");
    let dir = PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../../runtime/chips/floppy/tests");
    let header = c_array(&bytes);
    if std::env::var_os("RELIFT_BLESS").is_some() {
        relift_cache::write_if_changed(&dir.join("fixture.rlfloppy"), &bytes).expect("blessed");
        relift_cache::write_if_changed(&dir.join("fixture_bytes.h"), header.as_bytes())
            .expect("blessed");
    }
    assert_eq!(
        std::fs::read(dir.join("fixture.rlfloppy")).expect("fixture"),
        bytes
    );
    assert_eq!(
        std::fs::read_to_string(dir.join("fixture_bytes.h")).expect("fixture header"),
        header
    );
}

#[test]
fn fixture_round_trips() {
    let d = fixture();
    let back = Tracks::from_bytes(&d.to_bytes().expect("writes")).expect("reads");
    assert_eq!(back, d);
}

#[test]
fn standard_gaps() {
    let m = SectorTrack::standard(true, 2000, Vec::new());
    assert_eq!((m.gaps, m.filler, m.raw), ([80, 50, 22, 84], 0x4E, None));
    let f = SectorTrack::standard(false, 4000, Vec::new());
    assert_eq!((f.gaps, f.filler), ([40, 26, 11, 27], 0xFF));
}

struct Flux {
    bits: Vec<bool>,
    last: bool,
}

impl Flux {
    fn new() -> Flux {
        Flux {
            bits: Vec::new(),
            last: false,
        }
    }

    fn mfm(&mut self, v: u8) {
        for i in (0..8).rev() {
            let d = v >> i & 1 != 0;
            self.bits.push(!self.last && !d);
            self.bits.push(d);
            self.last = d;
        }
    }

    fn raw16(&mut self, w: u16) {
        for i in (0..16).rev() {
            self.bits.push(w >> i & 1 != 0);
        }
        self.last = w & 1 != 0;
    }

    fn fm_clocked(&mut self, clock: u8, v: u8) {
        for i in (0..8).rev() {
            self.bits.push(clock >> i & 1 != 0);
            self.bits.push(v >> i & 1 != 0);
        }
    }

    fn fm(&mut self, v: u8) {
        self.fm_clocked(0xFF, v);
    }

    fn cells(&self, cell: u32) -> Vec<u32> {
        self.bits
            .iter()
            .enumerate()
            .filter(|(_, b)| **b)
            .map(|(i, _)| (i as u32 + 1) * cell)
            .collect()
    }
}

fn crc(bytes: &[u8]) -> u16 {
    let mut c = 0xFFFFu16;
    for &b in bytes {
        c ^= u16::from(b) << 8;
        for _ in 0..8 {
            c = if c & 0x8000 != 0 {
                (c << 1) ^ 0x1021
            } else {
                c << 1
            };
        }
    }
    c
}

struct Field<'a> {
    id: [u8; 4],
    id_crc_ok: bool,
    mark: Option<u8>,
    data: &'a [u8],
    data_crc_ok: bool,
}

fn mfm_track(fields: &[Field]) -> Vec<u32> {
    let mut f = Flux::new();
    for _ in 0..40 {
        f.mfm(0x4E);
    }
    for x in fields {
        for _ in 0..12 {
            f.mfm(0);
        }
        let mut idf = vec![0xA1, 0xA1, 0xA1, 0xFE];
        idf.extend_from_slice(&x.id);
        let c = crc(&idf) ^ if x.id_crc_ok { 0 } else { 1 };
        for _ in 0..3 {
            f.raw16(0x4489);
        }
        for &b in &idf[3..] {
            f.mfm(b);
        }
        f.mfm((c >> 8) as u8);
        f.mfm(c as u8);
        for _ in 0..22 {
            f.mfm(0x4E);
        }
        if let Some(m) = x.mark {
            for _ in 0..12 {
                f.mfm(0);
            }
            let mut df = vec![0xA1, 0xA1, 0xA1, m];
            df.extend_from_slice(x.data);
            let c = crc(&df) ^ if x.data_crc_ok { 0 } else { 0x100 };
            for _ in 0..3 {
                f.raw16(0x4489);
            }
            for &b in &df[3..] {
                f.mfm(b);
            }
            f.mfm((c >> 8) as u8);
            f.mfm(c as u8);
        }
        for _ in 0..54 {
            f.mfm(0x4E);
        }
    }
    f.cells(2000)
}

fn fm_track(fields: &[Field]) -> Vec<u32> {
    let mut f = Flux::new();
    for _ in 0..16 {
        f.fm(0xFF);
    }
    for x in fields {
        for _ in 0..6 {
            f.fm(0);
        }
        let mut idf = vec![0xFE];
        idf.extend_from_slice(&x.id);
        let c = crc(&idf) ^ if x.id_crc_ok { 0 } else { 1 };
        f.fm_clocked(0xC7, 0xFE);
        for &b in &idf[1..] {
            f.fm(b);
        }
        f.fm((c >> 8) as u8);
        f.fm(c as u8);
        for _ in 0..11 {
            f.fm(0xFF);
        }
        if let Some(m) = x.mark {
            for _ in 0..6 {
                f.fm(0);
            }
            let mut df = vec![m];
            df.extend_from_slice(x.data);
            let c = crc(&df) ^ if x.data_crc_ok { 0 } else { 0x100 };
            f.fm_clocked(0xC7, m);
            for &b in x.data {
                f.fm(b);
            }
            f.fm((c >> 8) as u8);
            f.fm(c as u8);
        }
        for _ in 0..27 {
            f.fm(0xFF);
        }
    }
    f.cells(4000)
}

fn fields<'a>(a: &'a [u8], b: &'a [u8]) -> Vec<Field<'a>> {
    vec![
        Field {
            id: [3, 1, 1, 1],
            id_crc_ok: true,
            mark: Some(0xFB),
            data: a,
            data_crc_ok: true,
        },
        Field {
            id: [3, 1, 2, 0],
            id_crc_ok: true,
            mark: Some(0xFB),
            data: b,
            data_crc_ok: false,
        },
        Field {
            id: [3, 1, 3, 0],
            id_crc_ok: true,
            mark: Some(0xF8),
            data: b,
            data_crc_ok: true,
        },
        Field {
            id: [77, 0, 4, 0],
            id_crc_ok: false,
            mark: Some(0xFB),
            data: b,
            data_crc_ok: true,
        },
        Field {
            id: [3, 1, 5, 0],
            id_crc_ok: true,
            mark: None,
            data: b,
            data_crc_ok: true,
        },
        Field {
            id: [3, 1, 6, 0],
            id_crc_ok: true,
            mark: Some(0xF9),
            data: b,
            data_crc_ok: true,
        },
    ]
}

fn check_decoded(got: &[DecodedSector], a: &[u8], b: &[u8]) {
    assert_eq!(got.len(), 6);
    assert_eq!(got[0].id, [3, 1, 1, 1]);
    assert_eq!(got[0].flags, 0);
    assert_eq!(got[0].data, a);
    assert_eq!(got[1].flags, FLAG_DATA_CRC);
    assert_eq!(got[1].data, b);
    assert_eq!(got[2].flags, FLAG_DELETED);
    assert_eq!(got[2].data, b);
    assert_eq!((got[3].id[0], got[3].flags), (77, FLAG_ID_CRC));
    assert_eq!(got[3].data, b);
    assert_eq!(got[4].id[2], 5);
    assert_eq!(got[4].flags, FLAG_NO_DAM);
    assert!(got[4].data.is_empty());
    assert_eq!(got[5].flags, FLAG_DELETED);
}

#[test]
fn decodes_hand_built_mfm_flux() {
    let a = pattern(2, 0, 0, 256);
    let b = pattern(2, 1, 0, 128);
    let cells = mfm_track(&fields(&a, &b));
    check_decoded(&decode_cells(&cells, true, 2000), &a, &b);
    assert!(decode_cells(&cells, false, 4000).is_empty());
}

#[test]
fn decodes_hand_built_fm_flux() {
    let a = pattern(3, 0, 0, 256);
    let b = pattern(3, 1, 0, 128);
    let cells = fm_track(&fields(&a, &b));
    check_decoded(&decode_cells(&cells, false, 4000), &a, &b);
}

#[test]
fn decoder_skips_zone_cells_and_degenerate_input() {
    let a = pattern(4, 0, 0, 256);
    let b = pattern(4, 1, 0, 128);
    let mut cells = mfm_track(&fields(&a, &b));
    let at = cells.len() / 2;
    let p = cells[at];
    cells.insert(at, (1 << 28) | p);
    cells.insert(at + 1, (3 << 28) | p);
    let mut fixed = cells.clone();
    fixed.retain(|c| c & 0xF000_0000 == 0);
    assert_eq!(
        decode_cells(&cells, true, 2000),
        decode_cells(&fixed, true, 2000)
    );
    assert!(decode_cells(&[], true, 2000).is_empty());
    assert!(decode_cells(&fixed, true, 0).is_empty());
}
