//! Bitmaps and fonts against the published Palm OS layouts, over synthetic
//! bitmaps and fonts only.

use relift_palm_formats::bitmap::{
    self, BitmapFlags, Compression, DENSITIES, Entry, PixelFormat, compress, decompress,
    default_palette, rgb565,
};
use relift_palm_formats::font::{CharInfo, EXTENDED_MASK};
use relift_palm_formats::{App, Bitmap, Database, Error, Family, Font, PqaHeader, app, synth};

const ALL: [Compression; 4] = [
    Compression::None,
    Compression::ScanLine,
    Compression::Rle,
    Compression::PackBits,
];

#[test]
fn every_version_depth_and_compression_round_trips() {
    let mut n = 0;
    for version in 0..=3u8 {
        for depth in [1u8, 2, 4, 8, 16] {
            for c in ALL {
                let p = synth::pattern(19, 7, depth, 5);
                let Ok(b) = Bitmap::build(&p, version, c) else {
                    assert!(
                        (version == 0 && depth != 1)
                            || (version < 2
                                && !matches!(c, Compression::None | Compression::ScanLine))
                            || (version < 2 && depth == 16),
                        "v{version} {depth} bpp {c:?} builds"
                    );
                    continue;
                };
                let bytes = b.to_bytes();
                let (back, used) = Bitmap::parse(&bytes).expect("parses");
                assert_eq!(used, bytes.len());
                assert_eq!(back, b, "v{version} {depth} bpp {c:?}");
                assert_eq!(back.compression().expect("known"), c);
                assert_eq!(back.depth().expect("depth"), depth);
                assert_eq!(
                    back.pixels().expect("decodes"),
                    p,
                    "v{version} {depth} bpp {c:?}"
                );
                n += 1;
            }
        }
    }
    assert_eq!(n, 50);
}

#[test]
fn header_fields_land_at_their_offsets() {
    let mut b = synth::bitmap(2, 8, Compression::Rle, 10, 3);
    b.flags.0 |= BitmapFlags::HAS_TRANSPARENCY;
    b.transparent = 0x2A;
    let v = b.to_bytes();
    assert_eq!(&v[0..2], &10u16.to_be_bytes());
    assert_eq!(&v[2..4], &3u16.to_be_bytes());
    assert_eq!(&v[4..6], &10u16.to_be_bytes());
    assert_eq!(v[6], 0xA0);
    assert_eq!(v[8], 8);
    assert_eq!(v[9], 2);
    assert_eq!(v[12], 0x2A);
    assert_eq!(v[13], 1);
    assert_eq!(
        usize::from(u16::from_be_bytes([v[16], v[17]])),
        v.len() - 16
    );
    assert_eq!(b.transparent_pixel(), Some(0x2A));

    let mut b = synth::bitmap_v3(16, Compression::PackBits, 144);
    b.flags.0 |= BitmapFlags::HAS_TRANSPARENCY;
    b.transparent = 0xF800;
    let v = b.to_bytes();
    assert_eq!(v[9], 3);
    assert_eq!(v[10], 24);
    assert_eq!(v[11], 1);
    assert_eq!(v[13], 2);
    assert_eq!(&v[14..16], &144u16.to_be_bytes());
    assert_eq!(&v[16..20], &0xF800u32.to_be_bytes());
    assert_eq!(
        u32::from_be_bytes([v[24], v[25], v[26], v[27]]) as usize,
        v.len() - 24
    );
    assert_eq!(b.format(), PixelFormat::Rgb565);
    assert_eq!(b.transparent_pixel(), Some(0xF800));
    let px = b.rgba().expect("rgba");
    let p = b.pixels().expect("pixels");
    for (i, &v) in p.data.iter().enumerate() {
        assert_eq!(px[i * 4 + 3], if v == 0xF800 { 0 } else { 255 });
    }
}

#[test]
fn version_0_reads_pixel_size_0_as_1_bit() {
    let b = synth::bitmap(0, 1, Compression::None, 8, 2);
    let v = b.to_bytes();
    assert_eq!(&v[8..16], &[0; 8]);
    let (back, _) = Bitmap::parse(&v).expect("parses");
    assert_eq!(back.depth().expect("depth"), 1);
    let mut c = synth::bitmap(0, 1, Compression::ScanLine, 8, 2).to_bytes();
    assert_eq!(c[6], 0x80);
    let (back, _) = Bitmap::parse(&c).expect("parses");
    assert_eq!(back.compression().expect("known"), Compression::ScanLine);
    c[9] = 7;
    assert_eq!(Bitmap::parse(&c), Err(Error::BitmapVersion(7)));
}

#[test]
fn version_2_direct_colour_info() {
    let mut b = synth::bitmap(2, 16, Compression::None, 4, 2);
    b.flags.0 |= BitmapFlags::HAS_TRANSPARENCY;
    let d = b.direct.as_mut().expect("direct info");
    d.transparent.r = 0xFF;
    let v = b.to_bytes();
    assert_eq!(&v[16..24], &[5, 6, 5, 0, 0, 0xFF, 0, 0]);
    let (back, _) = Bitmap::parse(&v).expect("parses");
    assert_eq!(back.transparent_pixel(), Some(0xF800));
    assert_eq!(back.format(), PixelFormat::Rgb565);
}

#[test]
fn colour_tables_feed_rgba() {
    let b = synth::bitmap_with_colors();
    let v = b.to_bytes();
    assert_eq!(&v[16..18], &4u16.to_be_bytes());
    assert_eq!(&v[18..22], &[0, 255, 0, 0]);
    let (back, _) = Bitmap::parse(&v).expect("parses");
    assert_eq!(back, b);
    let px = back.pixels().expect("pixels");
    let rgba = back.rgba().expect("rgba");
    let t = b.color_table.as_ref().expect("table");
    for (i, &v) in px.data.iter().enumerate() {
        let c = t[usize::from(v)];
        assert_eq!(&rgba[i * 4..i * 4 + 4], &[c.r, c.g, c.b, 255]);
    }
}

#[test]
fn system_palettes() {
    assert_eq!(default_palette(1), [[255; 3], [0; 3]]);
    assert_eq!(default_palette(2), [[255; 3], [192; 3], [128; 3], [0; 3]]);
    let p4 = default_palette(4);
    assert_eq!(p4.len(), 16);
    assert_eq!(p4[1], [238; 3]);
    assert_eq!(p4[15], [0; 3]);
    let p8 = default_palette(8);
    assert_eq!(p8.len(), 256);
    assert_eq!(p8[0], [255, 255, 255]);
    assert_eq!(p8[1], [255, 204, 255]);
    assert_eq!(p8[6], [255, 255, 204]);
    assert_eq!(p8[18], [204, 255, 255]);
    assert_eq!(p8[108], [255, 255, 102]);
    assert_eq!(p8[125], [255, 0, 0]);
    assert_eq!(p8[214], [0, 51, 0]);
    assert_eq!(p8[215], [17, 17, 17]);
    assert_eq!(p8[225], [192, 192, 192]);
    assert_eq!(p8[226], [128, 0, 0]);
    assert_eq!(p8[229], [0, 128, 128]);
    assert_eq!(p8[230], [0, 0, 0]);
    assert_eq!(p8[255], [0, 0, 0]);
    assert!(default_palette(16).is_empty());
    assert_eq!(rgb565(0xFFFF), [255, 255, 255]);
    assert_eq!(rgb565(0xF800), [255, 0, 0]);
    assert_eq!(rgb565(0x07E0), [0, 255, 0]);
}

#[test]
fn compressors_match_the_published_codes() {
    let rows = [1u8, 1, 1, 2, 3, 3, 3, 3, 1, 1, 1, 2, 3, 3, 3, 9];
    assert_eq!(
        compress(Compression::Rle, &rows[..8], 8, 8),
        [3, 1, 1, 2, 4, 3]
    );
    assert_eq!(
        compress(Compression::ScanLine, &rows, 8, 8),
        [0xFF, 1, 1, 1, 2, 3, 3, 3, 3, 0x01, 9]
    );
    assert_eq!(
        compress(Compression::PackBits, &rows[..8], 8, 8),
        [0xFE, 1, 0, 2, 0xFD, 3]
    );
    let words = [0u8, 7, 0, 7, 0, 7, 1, 2];
    assert_eq!(
        compress(Compression::PackBits, &words, 8, 16),
        [0xFE, 0, 7, 0, 1, 2]
    );
    for c in ALL {
        for depth in [8u8, 16] {
            let enc = compress(c, &rows, 8, depth);
            assert_eq!(decompress(c, &enc, 8, 2, depth).expect("decodes"), rows);
        }
    }
    let long = vec![5u8; 600];
    for c in ALL {
        let enc = compress(c, &long, 300, 8);
        assert_eq!(decompress(c, &enc, 300, 2, 8).expect("decodes"), long);
    }
    let mixed: Vec<u8> = (0..400u32).map(|i| (i * 7 % 251) as u8).collect();
    for c in ALL {
        let enc = compress(c, &mixed, 200, 8);
        assert_eq!(decompress(c, &enc, 200, 2, 8).expect("decodes"), mixed);
    }
    assert_eq!(
        decompress(Compression::PackBits, &[0x80, 0xFF, 4], 2, 1, 8).expect("no-op 0x80"),
        [4, 4]
    );
}

#[test]
fn decompressors_name_overruns() {
    assert_eq!(
        decompress(Compression::Rle, &[3, 1], 2, 1, 8),
        Err(Error::Overrun {
            compression: "rle",
            row: 0
        })
    );
    assert_eq!(
        decompress(Compression::Rle, &[2, 1, 0, 1], 2, 2, 8),
        Err(Error::ZeroRun { row: 1 })
    );
    assert_eq!(
        decompress(Compression::Rle, &[2, 1, 1], 2, 2, 8),
        Err(Error::Underrun {
            compression: "rle",
            row: 1
        })
    );
    assert_eq!(
        decompress(Compression::PackBits, &[0xFC, 1], 2, 1, 8),
        Err(Error::Overrun {
            compression: "packbits",
            row: 0
        })
    );
    assert_eq!(
        decompress(Compression::PackBits, &[0x01, 1, 2, 3, 4], 2, 1, 16),
        Err(Error::Overrun {
            compression: "packbits",
            row: 0
        })
    );
    assert_eq!(
        decompress(Compression::PackBits, &[0x02, 1], 4, 1, 8),
        Err(Error::Underrun {
            compression: "packbits",
            row: 0
        })
    );
    assert_eq!(
        decompress(Compression::ScanLine, &[0xFF, 1], 2, 1, 8),
        Err(Error::Underrun {
            compression: "scanline",
            row: 0
        })
    );
    assert_eq!(
        decompress(Compression::None, &[1], 2, 1, 8),
        Err(Error::Underrun {
            compression: "none",
            row: 0
        })
    );
}

#[test]
fn malformed_bitmaps() {
    assert_eq!(
        Bitmap::parse(&[0; 4]),
        Err(Error::BitmapTruncated("BitmapType"))
    );
    let good = synth::bitmap(2, 8, Compression::Rle, 4, 4).to_bytes();
    let mut b = good.clone();
    b[8] = 3;
    assert_eq!(Bitmap::parse(&b), Err(Error::PixelSize(3)));
    let mut b = good.clone();
    b[13] = 9;
    assert_eq!(Bitmap::parse(&b), Err(Error::CompressionType(9)));
    let mut b = good.clone();
    b[5] = 2;
    assert_eq!(
        Bitmap::parse(&b),
        Err(Error::RowBytes {
            row_bytes: 2,
            width: 4,
            depth: 8
        })
    );
    let mut b = good.clone();
    b[6] |= 0x10;
    assert_eq!(Bitmap::parse(&b), Err(Error::Indirect("bits")));
    assert_eq!(
        Bitmap::parse(&good[..good.len() - 1]),
        Err(Error::BitmapTruncated("bits"))
    );
    let mut v3 = synth::bitmap_v3(8, Compression::None, 108).to_bytes();
    v3[15] = 100;
    assert_eq!(Bitmap::parse(&v3), Err(Error::Density(100)));
    let mut v3 = synth::bitmap_v3(8, Compression::None, 108).to_bytes();
    v3[11] = 9;
    assert_eq!(Bitmap::parse(&v3), Err(Error::PixelFormat(9)));
    assert!(Bitmap::build(&synth::pattern(2, 2, 2, 0), 0, Compression::None).is_err());
    assert!(Bitmap::build(&synth::pattern(2, 2, 1, 0), 1, Compression::Rle).is_err());
    assert!(Bitmap::build(&synth::pattern(2, 2, 16, 0), 1, Compression::None).is_err());
    assert_eq!(
        Error::Overrun {
            compression: "rle",
            row: 3
        }
        .to_string(),
        "malformed: rle run overruns row 3"
    );
}

#[test]
fn every_density_reads() {
    for d in DENSITIES {
        let b = synth::bitmap_v3(4, Compression::Rle, d);
        let (back, _) = Bitmap::parse(&b.to_bytes()).expect("parses");
        assert_eq!(back.density, d);
        assert_eq!(usize::from(back.width), 16 * usize::from(d) / 72);
    }
}

#[test]
fn families_chain_through_the_dummy() {
    let f = synth::family();
    let bytes = f.to_bytes();
    let back = Family::parse(&bytes).expect("parses");
    assert_eq!(back, f);
    assert_eq!(back.entries.len(), 7);
    assert!(matches!(back.entries[4], Entry::Dummy { .. }));
    let first = match &back.entries[0] {
        Entry::Bitmap(b) => b.clone(),
        Entry::Dummy { .. } => panic!("dummy first"),
    };
    assert_eq!(first.version, 1);
    let depths: Vec<(u8, u16)> = back
        .bitmaps()
        .map(|b| (b.depth().expect("depth"), b.density))
        .collect();
    assert_eq!(
        depths,
        [(1, 72), (2, 72), (4, 72), (8, 72), (8, 144), (16, 144)]
    );
    let next = usize::from(u16::from_be_bytes([bytes[10], bytes[11]])) * 4;
    assert_eq!(next, first.to_bytes().len().next_multiple_of(4));
    assert_eq!(bytes[next + 8], 2);
    for b in back.bitmaps() {
        assert!(b.pixels().is_ok());
    }
    let only_high = Family::new(vec![synth::bitmap_v3(8, Compression::None, 144)]);
    let back = Family::parse(&only_high.to_bytes()).expect("parses");
    assert!(matches!(back.entries[0], Entry::Dummy { next: 4 }));
    let mut cut = bytes.clone();
    cut.truncate(40);
    assert!(Family::parse(&cut).is_err());
}

#[test]
fn best_member_follows_the_high_density_order() {
    let f = synth::family();
    let pick = |depth, density| {
        let b = f.best(depth, density).expect("a member");
        (b.depth().expect("depth"), b.density)
    };
    assert_eq!(pick(1, 72), (1, 72));
    assert_eq!(pick(2, 72), (2, 72));
    assert_eq!(pick(4, 72), (4, 72));
    assert_eq!(pick(8, 72), (8, 72));
    assert_eq!(pick(16, 72), (8, 72));
    assert_eq!(pick(8, 144), (8, 144));
    assert_eq!(pick(16, 144), (16, 144));
    assert_eq!(pick(4, 144), (4, 72));
    assert_eq!(pick(2, 144), (2, 72));
    let colour_only_high = Family::new(vec![
        synth::bitmap(1, 1, Compression::None, 4, 4),
        synth::bitmap_v3(16, Compression::None, 144),
    ]);
    let b = colour_only_high.best(8, 144).expect("member");
    assert_eq!((b.depth().expect("d"), b.density), (16, 144));
    let b = colour_only_high.best(8, 72).expect("member");
    assert_eq!((b.depth().expect("d"), b.density), (1, 72));
}

#[test]
fn pqa_icons_decode() {
    let icon = Family::new(vec![synth::bitmap(1, 1, Compression::None, 32, 32)]).to_bytes();
    let small = Family::new(vec![synth::bitmap(2, 1, Compression::ScanLine, 15, 9)]).to_bytes();
    let h = PqaHeader::new("1.0", "Clip", &icon, &small);
    let (back, _) = PqaHeader::parse(&h.to_bytes()).expect("parses");
    let (big, sm) = back.icons().expect("icons decode");
    let big = big.expect("large icon");
    let sm = sm.expect("small icon");
    assert_eq!(big.bitmaps().next().expect("one").width, 32);
    let s = sm.bitmaps().next().expect("one");
    assert_eq!((s.width, s.height), (15, 9));
    assert_eq!(s.pixels().expect("pixels"), synth::pattern(15, 9, 1, 4));
    let empty = PqaHeader::new("1.0", "Clip", &[], &[]);
    assert_eq!(empty.icons().expect("empty"), (None, None));
    let bad = PqaHeader::new("1.0", "Clip", &[1, 2], &[]);
    assert!(bad.icons().is_err());
}

fn font_round_trip(f: &Font) -> Font {
    let bytes = f.to_bytes();
    let back = Font::parse(&bytes).expect("parses");
    assert_eq!(&back, f);
    assert_eq!(back.to_bytes(), bytes);
    back
}

#[test]
fn nfnt_layout_and_glyphs() {
    let f = synth::font(32, 20, 11, &[]);
    let b = f.to_bytes();
    assert_eq!(&b[0..2], &0x9000u16.to_be_bytes());
    assert_eq!(&b[2..4], &32i16.to_be_bytes());
    assert_eq!(&b[4..6], &51i16.to_be_bytes());
    assert_eq!(&b[14..16], &11i16.to_be_bytes());
    assert_eq!(&b[18..20], &9i16.to_be_bytes());
    assert_eq!(&b[20..22], &2i16.to_be_bytes());
    let row_words = usize::from(u16::from_be_bytes([b[24], b[25]]));
    let ow = 16 + usize::from(u16::from_be_bytes([b[16], b[17]])) * 2;
    assert_eq!(ow, 26 + row_words * 2 * 11 + 22 * 2);
    assert_eq!(&b[b.len() - 2..], &[0xFF, 0xFF]);
    let back = font_round_trip(&f);
    assert!(!back.extended());
    assert_eq!(back.count(), 20);
    assert_eq!(back.widths[4], CharInfo::MISSING);
    assert_eq!(
        back.widths
            .iter()
            .filter(|w| **w == CharInfo::MISSING)
            .count(),
        4
    );
    assert_eq!(back.locations[4], back.locations[5]);
    for i in 0..20u8 {
        let g = back.glyph(32 + i16::from(i), 72).expect("glyph");
        if i % 5 == 4 {
            assert!(g.missing);
            assert_eq!(g.pixels, synth::glyph(0xFF, 5, 11));
        } else {
            assert!(!g.missing);
            assert_eq!(i64::from(g.width), 3 + i64::from(i % 5));
            assert_eq!(g.pixels, synth::glyph(32 + i, 3 + u16::from(i % 5), 11));
        }
    }
    let out = back.glyph(200, 72).expect("missing glyph");
    assert!(out.missing);
    assert_eq!(back.glyph(31, 72).expect("missing").width, 5);
}

#[test]
fn nfnt_extended_densities() {
    let f = synth::font(65, 8, 9, &[72, 108, 144]);
    let b = f.to_bytes();
    assert_eq!(
        u16::from_be_bytes([b[0], b[1]]) & EXTENDED_MASK,
        EXTENDED_MASK
    );
    assert_eq!(&b[26..28], &1i16.to_be_bytes());
    assert_eq!(&b[28..30], &3i16.to_be_bytes());
    assert_eq!(&b[30..32], &72u16.to_be_bytes());
    assert_eq!(&b[36..38], &108u16.to_be_bytes());
    let back = font_round_trip(&f);
    assert!(back.extended());
    assert_eq!(back.strikes.len(), 3);
    let low = back.glyph(65, 72).expect("glyph");
    let dbl = back.glyph(65, 144).expect("glyph");
    assert_eq!(dbl.width, low.width);
    assert_eq!(dbl.pixels.width, low.pixels.width * 2);
    assert_eq!(dbl.pixels.height, 18);
    for y in 0..18u16 {
        for x in 0..dbl.pixels.width {
            assert_eq!(dbl.pixels.at(x, y), low.pixels.at(x / 2, y / 2));
        }
    }
    let mid = back.glyph(66, 108).expect("glyph");
    assert_eq!(mid.pixels.height, 13);
    assert_eq!(back.glyph(65, 216).expect("falls back").pixels, low.pixels);
    let high_only = synth::font(65, 4, 9, &[144]);
    let back = font_round_trip(&high_only);
    assert_eq!(back.glyph(65, 72).expect("only strike").pixels.height, 18);
}

#[test]
fn malformed_fonts() {
    assert_eq!(Font::parse(&[0; 10]), Err(Error::FontTruncated("FontType")));
    let good = synth::font(32, 4, 8, &[]).to_bytes();
    let mut b = good.clone();
    b[5] = 0;
    assert_eq!(
        Font::parse(&b),
        Err(Error::FontChars { first: 32, last: 0 })
    );
    let mut b = good.clone();
    b[16] = 0;
    b[17] = 1;
    assert_eq!(Font::parse(&b), Err(Error::FontTables("location table")));
    let mut b = good.clone();
    b[25] += 1;
    assert_eq!(Font::parse(&b), Err(Error::FontTables("font image")));
    assert_eq!(
        Font::parse(&good[..good.len() - 4]),
        Err(Error::FontTruncated("offset/width table"))
    );
    let ext = synth::font(32, 4, 8, &[144]).to_bytes();
    assert_eq!(
        Font::parse(&ext[..ext.len() - 1]),
        Err(Error::FontTruncated("font image"))
    );
}

#[test]
fn art_database_lists_bitmaps_and_fonts() {
    let db = synth::art("Art", b"ArtT");
    let bytes = synth::database(&db);
    let db = Database::parse(&bytes).expect("parses");
    let fams = app::bitmaps(&db).expect("families");
    assert_eq!(fams.len(), 3);
    assert_eq!(fams[0].0.to_string(), "tAIB");
    assert_eq!(fams[1].2, synth::family());
    let fonts = app::fonts(&db).expect("fonts");
    assert_eq!(fonts.len(), 2);
    assert!(!fonts[0].2.extended());
    assert!(fonts[1].2.extended());
    let a = App::read(&db).expect("app");
    assert_eq!(a.fonts.len(), 2);
    let broken = synth::app("Broken", b"BrkT");
    let (k, id, _) = app::bitmaps(&broken).expect_err("empty bitmaps are malformed");
    assert_eq!((k.to_string().as_str(), id), ("tAIB", 1000));
    let _ = bitmap::HEADER_LEN;
}
