//! Multi-bitmap files: hand-built stores in the layout of ngage-toolchain's
//! `png2mbm.py`, round trips through [`MbmBuilder`], every display mode
//! and compression, and every malformed case the reader names.

use relift_symbian_formats::mbm::{
    BitmapHeader, Compression, DisplayMode, Mbm, MbmBuilder, MbmError, UID_MBM, UID_STORE,
};
use relift_symbian_formats::uid_checksum;

fn header(data_len: usize, w: i32, h: i32, bpp: i32, color: u32, comp: u32) -> Vec<u8> {
    let mut v = Vec::new();
    for x in [
        (40 + data_len) as i32,
        40,
        w,
        h,
        w.wrapping_mul(2),
        h.wrapping_mul(2),
        bpp,
        color as i32,
        0,
        comp as i32,
    ] {
        v.extend_from_slice(&x.to_le_bytes());
    }
    v
}

fn bitmap(w: i32, h: i32, bpp: i32, color: u32, comp: u32, data: &[u8]) -> Vec<u8> {
    let mut v = header(data.len(), w, h, bpp, color, comp);
    v.extend_from_slice(data);
    v
}

fn store(bitmaps: &[Vec<u8>]) -> Vec<u8> {
    let mut body = Vec::new();
    let mut offsets = Vec::new();
    for b in bitmaps {
        offsets.push(20 + body.len() as u32);
        body.extend_from_slice(b);
    }
    let mut v = Vec::new();
    for x in [
        0x1000_0037u32,
        0x1000_0042,
        0,
        0x4739_6439,
        20 + body.len() as u32,
    ] {
        v.extend_from_slice(&x.to_le_bytes());
    }
    v.extend_from_slice(&body);
    v.extend_from_slice(&(bitmaps.len() as u32).to_le_bytes());
    for o in offsets {
        v.extend_from_slice(&o.to_le_bytes());
    }
    v
}

fn bgr_3x2() -> Vec<u8> {
    let mut d = vec![0xFFu8; 24];
    let px: [[u8; 3]; 6] = [
        [1, 2, 3],
        [4, 5, 6],
        [7, 8, 9],
        [10, 11, 12],
        [13, 14, 15],
        [16, 17, 18],
    ];
    for (i, p) in px.iter().enumerate() {
        let at = (i / 3) * 12 + (i % 3) * 3;
        d[at..at + 3].copy_from_slice(p);
    }
    d
}

#[test]
fn the_store_uids_are_the_checked_multi_bitmap_uids() {
    assert_eq!(UID_STORE, 0x1000_0037);
    assert_eq!(UID_MBM, 0x1000_0042);
    assert_eq!(uid_checksum(UID_STORE, UID_MBM, 0), 0x4739_6439);
}

#[test]
fn a_store_lists_each_bitmap_and_its_header() {
    let file = store(&[
        bitmap(3, 2, 24, 1, 0, &bgr_3x2()),
        bitmap(3, 2, 8, 0, 0, &[0u8; 8]),
    ]);
    let mbm = Mbm::parse(&file).expect("parses");
    assert_eq!(mbm.uids, [UID_STORE, UID_MBM, 0]);
    assert_eq!(mbm.trailer, 20 + 40 + 24 + 40 + 8);
    assert_eq!(mbm.bitmaps.len(), 2);
    let a = &mbm.bitmaps[0];
    assert_eq!(a.offset, 20);
    assert_eq!(
        a.header,
        BitmapHeader {
            bitmap_size: 64,
            struct_size: 40,
            width: 3,
            height: 2,
            twips_width: 6,
            twips_height: 4,
            bpp: 24,
            color: 1,
            palette_entries: 0,
            compression: 0,
        }
    );
    assert_eq!(a.mode, DisplayMode::Color16M);
    assert_eq!(a.compression, Compression::None);
    assert_eq!(a.stride(), 12);
    let b = &mbm.bitmaps[1];
    assert_eq!(b.offset, 84);
    assert_eq!(b.mode, DisplayMode::Gray256);
    assert_eq!(b.stride(), 4);
}

#[test]
fn uncompressed_colour16m_rows_are_bgr_padded_to_twelve_bytes() {
    let file = store(&[bitmap(3, 2, 24, 1, 0, &bgr_3x2())]);
    let mbm = Mbm::parse(&file).expect("parses");
    let rgba = mbm.bitmaps[0].rgba().expect("decodes");
    assert_eq!(
        rgba,
        vec![
            3, 2, 1, 255, 6, 5, 4, 255, 9, 8, 7, 255, 12, 11, 10, 255, 15, 14, 13, 255, 18, 17, 16,
            255
        ]
    );
}

#[test]
fn a_file_that_is_not_a_multi_bitmap_store_is_refused() {
    let mut file = store(&[bitmap(3, 2, 24, 1, 0, &bgr_3x2())]);
    file[4] = 0x43;
    assert!(matches!(Mbm::parse(&file), Err(MbmError::NotMbm { .. })));
}

fn decode_one(w: i32, h: i32, bpp: i32, color: u32, data: &[u8]) -> Vec<u8> {
    let file = store(&[bitmap(w, h, bpp, color, 0, data)]);
    let mbm = Mbm::parse(&file).expect("parses");
    mbm.bitmaps[0].rgba().expect("decodes")
}

fn rgb(px: &[u8]) -> Vec<[u8; 3]> {
    px.as_chunks::<4>()
        .0
        .iter()
        .map(|p| {
            assert_eq!(p[3], 255);
            [p[0], p[1], p[2]]
        })
        .collect()
}

#[test]
fn rows_are_padded_to_32_bits_and_24_bit_rows_to_12_bytes() {
    use relift_symbian_formats::mbm::scanline_bytes;
    assert_eq!(scanline_bytes(33, DisplayMode::Gray2), 8);
    assert_eq!(scanline_bytes(16, DisplayMode::Gray4), 4);
    assert_eq!(scanline_bytes(9, DisplayMode::Color16), 8);
    assert_eq!(scanline_bytes(5, DisplayMode::Gray256), 8);
    assert_eq!(scanline_bytes(3, DisplayMode::Color4K), 8);
    assert_eq!(scanline_bytes(5, DisplayMode::Color4K), 12);
    assert_eq!(scanline_bytes(2, DisplayMode::Color64K), 4);
    assert_eq!(scanline_bytes(1, DisplayMode::Color16M), 12);
    assert_eq!(scanline_bytes(5, DisplayMode::Color16M), 24);
}

#[test]
fn grey_modes_expand_low_pixels_first() {
    assert_eq!(
        rgb(&decode_one(5, 1, 1, 0, &[0b1_0110, 0, 0, 0])),
        vec![[0; 3], [255; 3], [255; 3], [0; 3], [255; 3]]
    );
    assert_eq!(
        rgb(&decode_one(3, 1, 2, 0, &[0b0011_1001, 0, 0, 0])),
        vec![[0x55; 3], [0xAA; 3], [0xFF; 3]]
    );
    assert_eq!(
        rgb(&decode_one(3, 1, 4, 0, &[0x21, 0x0F, 0, 0])),
        vec![[0x11; 3], [0x22; 3], [0xFF; 3]]
    );
    assert_eq!(
        rgb(&decode_one(
            2,
            2,
            8,
            0,
            &[0x12, 0xFE, 9, 9, 0x00, 0x80, 9, 9]
        )),
        vec![[0x12; 3], [0xFE; 3], [0; 3], [0x80; 3]]
    );
}

#[test]
fn colour16_uses_the_standard_sixteen_colours() {
    assert_eq!(
        rgb(&decode_one(4, 1, 4, 1, &[0x92, 0xED, 0, 0])),
        vec![
            [0x80, 0, 0],
            [0, 0, 0xFF],
            [0, 0x80, 0x80],
            [0xAA, 0xAA, 0xAA]
        ]
    );
}

#[test]
fn colour256_uses_the_standard_symbian_palette() {
    let idx = [0u8, 1, 6, 36, 108, 113, 128, 148, 215, 255, 0, 0];
    assert_eq!(
        rgb(&decode_one(10, 1, 8, 1, &idx)),
        vec![
            [0, 0, 0],
            [0x33, 0, 0],
            [0, 0x33, 0],
            [0, 0, 0x33],
            [0x11, 0x11, 0x11],
            [0x11, 0, 0],
            [0, 0, 0x88],
            [0, 0, 0x99],
            [0x33, 0xFF, 0xCC],
            [0xFF, 0xFF, 0xFF],
        ]
    );
}

#[test]
fn the_palettes_match_the_reference_tables() {
    use relift_symbian_formats::mbm::{color16, color256};
    let grey = [0x11u8, 0x22, 0x44, 0x55, 0x77];
    let high = [0x88u8, 0xAA, 0xBB, 0xDD, 0xEE];
    for (k, &v) in grey.iter().enumerate() {
        assert_eq!(color256(108 + k as u8), [v, v, v]);
        assert_eq!(color256(113 + k as u8), [v, 0, 0]);
        assert_eq!(color256(118 + k as u8), [0, v, 0]);
        assert_eq!(color256(123 + k as u8), [0, 0, v]);
    }
    for (k, &v) in high.iter().enumerate() {
        assert_eq!(color256(128 + k as u8), [0, 0, v]);
        assert_eq!(color256(133 + k as u8), [0, v, 0]);
        assert_eq!(color256(138 + k as u8), [v, 0, 0]);
        assert_eq!(color256(143 + k as u8), [v, v, v]);
    }
    for i in (0..108u8).chain(148..=255) {
        let c = if i < 108 { i } else { i - 40 };
        assert_eq!(
            color256(i),
            [(c % 6) * 0x33, ((c / 6) % 6) * 0x33, (c / 36) * 0x33],
            "{i}"
        );
    }
    assert_eq!(color16(0), [0, 0, 0]);
    assert_eq!(color16(1), [0x55, 0x55, 0x55]);
    assert_eq!(color16(5), [0xFF, 0, 0]);
    assert_eq!(color16(6), [0xFF, 0xFF, 0]);
    assert_eq!(color16(7), [0, 0xFF, 0]);
    assert_eq!(color16(8), [0xFF, 0, 0xFF]);
    assert_eq!(color16(10), [0, 0xFF, 0xFF]);
    assert_eq!(color16(11), [0x80, 0, 0x80]);
    assert_eq!(color16(12), [0, 0, 0x80]);
    assert_eq!(color16(15), [0xFF, 0xFF, 0xFF]);
}

#[test]
fn colour4k_and_colour64k_expand_like_trgb() {
    assert_eq!(
        rgb(&decode_one(2, 1, 12, 1, &[0xBC, 0xFA, 0x00, 0x0F])),
        vec![[0xAA, 0xBB, 0xCC], [0xFF, 0, 0]]
    );
    assert_eq!(
        rgb(&decode_one(
            3,
            1,
            16,
            1,
            &[0x10, 0x84, 0x00, 0xF8, 0x1F, 0x00, 0, 0]
        )),
        vec![[0x84, 0x82, 0x84], [0xFF, 0, 0], [0, 0, 0xFF]]
    );
}

fn decode_packed(w: i32, h: i32, bpp: i32, color: u32, comp: u32, data: &[u8]) -> Vec<u8> {
    let file = store(&[bitmap(w, h, bpp, color, comp, data)]);
    let mbm = Mbm::parse(&file).expect("parses");
    mbm.bitmaps[0].rgba().expect("decodes")
}

#[test]
fn byte_rle_repeats_and_copies_bytes() {
    let packed = [0x02, 0x40, 0xFB, 1, 2, 3, 4, 5];
    assert_eq!(
        rgb(&decode_packed(4, 2, 8, 0, 1, &packed)),
        vec![
            [0x40; 3], [0x40; 3], [0x40; 3], [1; 3], [2; 3], [3; 3], [4; 3], [5; 3]
        ]
    );
}

#[test]
fn byte_rle_applies_to_every_mode_below_twelve_bits() {
    assert_eq!(
        rgb(&decode_packed(32, 1, 1, 0, 1, &[0x03, 0xFF])),
        vec![[255; 3]; 32]
    );
    assert_eq!(
        rgb(&decode_packed(2, 1, 8, 1, 1, &[0x03, 0x05])),
        vec![[0xFF, 0, 0]; 2]
    );
}

#[test]
fn twelve_bit_rle_repeats_the_low_twelve_bits() {
    let packed = [0xBC, 0x1A, 0x00, 0x0F, 0x00, 0x00];
    assert_eq!(
        rgb(&decode_packed(3, 1, 12, 1, 2, &packed)),
        vec![[0xAA, 0xBB, 0xCC], [0xAA, 0xBB, 0xCC], [0xFF, 0, 0]]
    );
}

#[test]
fn sixteen_bit_rle_repeats_and_copies_pixels() {
    let packed = [0x00, 0x00, 0xF8, 0xFF, 0x1F, 0x00];
    assert_eq!(
        rgb(&decode_packed(2, 1, 16, 1, 3, &packed)),
        vec![[0xFF, 0, 0], [0, 0, 0xFF]]
    );
}

#[test]
fn twenty_four_bit_rle_matches_the_ngage_toolchain_writer() {
    let packed = [
        0x02, 3, 2, 1, 0xFE, 0xFF, 0xFF, 0xFF, 9, 8, 7, 0x02, 0xFF, 0xFF, 0xFF,
    ];
    assert_eq!(
        rgb(&decode_packed(3, 2, 24, 1, 4, &packed)),
        vec![
            [1, 2, 3],
            [1, 2, 3],
            [1, 2, 3],
            [7, 8, 9],
            [255; 3],
            [255; 3]
        ]
    );
}

#[test]
fn a_run_past_the_end_of_the_rows_is_cut_at_the_end() {
    assert_eq!(
        rgb(&decode_packed(4, 1, 8, 0, 1, &[0x7F, 0x22])),
        vec![[0x22; 3]; 4]
    );
}

#[test]
fn compressed_data_that_ends_early_is_refused() {
    let file = store(&[bitmap(4, 2, 8, 0, 1, &[0x02, 0x40, 0xFB, 1, 2])]);
    let mbm = Mbm::parse(&file).expect("parses");
    assert!(matches!(
        mbm.bitmaps[0].rgba(),
        Err(MbmError::Rle { index: 0, .. })
    ));
    let file = store(&[bitmap(4, 2, 8, 0, 1, &[0x02])]);
    let mbm = Mbm::parse(&file).expect("parses");
    assert!(matches!(
        mbm.bitmaps[0].rgba(),
        Err(MbmError::Rle { index: 0, .. })
    ));
}

fn first_error(file: &[u8]) -> MbmError {
    Mbm::parse(file).expect_err("refused")
}

fn with_field(field: usize, value: u32) -> Vec<u8> {
    let mut file = store(&[bitmap(3, 2, 24, 1, 0, &bgr_3x2())]);
    let at = 20 + field * 4;
    file[at..at + 4].copy_from_slice(&value.to_le_bytes());
    file
}

#[test]
fn malformed_stores_are_refused_by_name() {
    assert_eq!(first_error(&[0; 12]), MbmError::TooShort { len: 12 });
    let mut rom = store(&[]);
    rom[0..4].copy_from_slice(&0x1000_0041u32.to_le_bytes());
    assert_eq!(first_error(&rom), MbmError::RomImage);
    let mut bad = store(&[]);
    bad[12] ^= 1;
    assert!(matches!(first_error(&bad), MbmError::UidChecksum { .. }));
    let mut past = store(&[bitmap(3, 2, 24, 1, 0, &bgr_3x2())]);
    past[16..20].copy_from_slice(&0xFFFF_FFF0u32.to_le_bytes());
    assert!(matches!(first_error(&past), MbmError::Trailer { .. }));
    let mut many = store(&[]);
    many[20..24].copy_from_slice(&0x4000_0000u32.to_le_bytes());
    assert!(matches!(first_error(&many), MbmError::Trailer { .. }));
    let mut off = store(&[bitmap(3, 2, 24, 1, 0, &bgr_3x2())]);
    let n = off.len();
    off[n - 4..].copy_from_slice(&0xFFFF_FFFFu32.to_le_bytes());
    assert_eq!(
        first_error(&off),
        MbmError::BitmapOutOfBounds {
            index: 0,
            offset: 0xFFFF_FFFF
        }
    );
}

#[test]
fn malformed_bitmap_headers_are_refused_by_name() {
    assert_eq!(
        first_error(&with_field(0, 0x7FFF_FFFF)),
        MbmError::BitmapOutOfBounds {
            index: 0,
            offset: 20
        }
    );
    assert_eq!(
        first_error(&with_field(0, 39)),
        MbmError::BitmapSize { index: 0, size: 39 }
    );
    assert_eq!(
        first_error(&with_field(1, 44)),
        MbmError::StructSize { index: 0, size: 44 }
    );
    assert_eq!(
        first_error(&with_field(2, 0)),
        MbmError::Dimensions {
            index: 0,
            width: 0,
            height: 2
        }
    );
    assert_eq!(
        first_error(&with_field(3, 0x8000_0000)),
        MbmError::Dimensions {
            index: 0,
            width: 3,
            height: 0x8000_0000
        }
    );
    assert_eq!(
        first_error(&with_field(6, 32)),
        MbmError::UnsupportedMode {
            index: 0,
            bpp: 32,
            color: 1
        }
    );
    assert_eq!(
        first_error(&with_field(8, 16)),
        MbmError::Palette {
            index: 0,
            entries: 16
        }
    );
    assert_eq!(
        first_error(&with_field(9, 5)),
        MbmError::UnknownCompression { index: 0, raw: 5 }
    );
    assert_eq!(
        first_error(&with_field(9, 1)),
        MbmError::CompressionMode {
            index: 0,
            compression: Compression::ByteRle,
            bpp: 24
        }
    );
}

#[test]
fn short_or_huge_pixel_data_is_refused() {
    let file = store(&[bitmap(3, 2, 24, 1, 0, &bgr_3x2()[..20])]);
    let mbm = Mbm::parse(&file).expect("parses");
    assert_eq!(
        mbm.bitmaps[0].rgba(),
        Err(MbmError::PixelData {
            index: 0,
            need: 24,
            have: 20
        })
    );
    let file = store(&[bitmap(0x7FFF_FFFF, 0x7FFF_FFFF, 24, 1, 4, &[0, 0, 0, 0])]);
    let mbm = Mbm::parse(&file).expect("parses");
    assert_eq!(mbm.bitmaps[0].rgba(), Err(MbmError::TooLarge { index: 0 }));
}

#[test]
fn the_builder_writes_the_ngage_toolchain_layout() {
    let mut b = MbmBuilder::new();
    b.push(3, 2, DisplayMode::Color16M, bgr_3x2());
    b.push(3, 2, DisplayMode::Gray256, vec![0u8; 8]);
    let ours = b.build();
    let theirs = store(&[
        bitmap(3, 2, 24, 1, 0, &bgr_3x2()),
        bitmap(3, 2, 8, 0, 0, &[0u8; 8]),
    ]);
    assert_eq!(ours, theirs);
    let mbm = Mbm::parse(&ours).expect("parses");
    assert_eq!(mbm.bitmaps[1].index, 1);
}

#[test]
fn the_summaries_name_each_bitmap() {
    use relift_symbian_formats::report;
    let file = store(&[
        bitmap(3, 2, 24, 1, 0, &bgr_3x2()),
        bitmap(4, 1, 8, 0, 1, &[0x7F, 0x22]),
    ]);
    let mbm = Mbm::parse(&file).expect("parses");
    let text = report::mbm_text(&mbm);
    assert!(text.contains("multi-bitmap file: 2 bitmaps"), "{text}");
    assert!(
        text.contains("  0: 3x2 Color16M None at 0x14 (6x4 twips)"),
        "{text}"
    );
    assert!(text.contains("  1: 4x1 Gray256 ByteRle at 0x54"), "{text}");
    let json = report::mbm_json(&mbm);
    assert_eq!(
        json,
        "{\"format\":\"mbm\",\"bitmaps\":[{\"offset\":20,\"width\":3,\"height\":2,\"bpp\":24,\"color\":1,\"mode\":\"Color16M\",\"compression\":\"None\",\"decodes\":true},{\"offset\":84,\"width\":4,\"height\":1,\"bpp\":8,\"color\":0,\"mode\":\"Gray256\",\"compression\":\"ByteRle\",\"decodes\":true}]}\n"
    );
}

#[test]
fn no_truncation_or_byte_change_panics() {
    let file = store(&[
        bitmap(3, 2, 24, 1, 4, &[0x05, 1, 2, 3]),
        bitmap(5, 1, 12, 1, 2, &[0x00, 0x40]),
        bitmap(4, 1, 8, 1, 1, &[0xFC, 1, 2, 3, 4]),
        bitmap(2, 1, 16, 1, 3, &[0x01, 0x34, 0x12]),
    ]);
    let mut decoded = 0;
    for cut in 0..file.len() {
        if let Ok(m) = Mbm::parse(&file[..cut]) {
            decoded += m.bitmaps.iter().filter(|b| b.rgba().is_ok()).count();
        }
    }
    for at in 0..file.len() {
        for v in [0x00u8, 0x7F, 0x80, 0xFF] {
            let mut f = file.clone();
            f[at] = v;
            if let Ok(m) = Mbm::parse(&f) {
                decoded += m.bitmaps.iter().filter(|b| b.rgba().is_ok()).count();
            }
        }
    }
    assert!(decoded > 0);
}
