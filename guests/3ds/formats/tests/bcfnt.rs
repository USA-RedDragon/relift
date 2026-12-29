use relift_3ds_formats::Error;
use relift_3ds_formats::bcfnt::{CharMap, CharWidth, Font, Mapping, Sheets, WidthBlock};
use relift_3ds_formats::sysfont;

fn standalone_font_v4(big: bool) -> Vec<u8> {
    let mut b = vec![0; 0xA8];
    for (at, tag) in [
        (0, b"FFNT"),
        (0x14, b"FINF"),
        (0x34, b"TGLP"),
        (0x54, b"CWDH"),
        (0x68, b"CMAP"),
    ] {
        b[at..at + 4].copy_from_slice(tag);
    }
    for (at, value) in [
        (4, 0xFEFFu16),
        (6, 0x14),
        (0x10, 4),
        (0x20, 0x134),
        (0x22, 0x125),
        (0x44, 0x103),
        (0x46, 12),
        (0x48, 2),
        (0x4A, 3),
        (0x4C, 32),
        (0x4E, 64),
        (0x5C, 0x125),
        (0x5E, 0x125),
        (0x70, 0x41),
        (0x72, 0x42),
        (0x74, 1),
        (0x7C, 0x125),
        (0x7E, 0x126),
    ] {
        let bytes = if big {
            value.to_be_bytes()
        } else {
            value.to_le_bytes()
        };
        b[at..at + 2].copy_from_slice(&bytes);
    }
    for (at, value) in [
        (8, 0x0400_0000u32),
        (12, 0xA8),
        (0x18, 0x20),
        (0x28, 0x3C),
        (0x2C, 0x5C),
        (0x30, 0x70),
        (0x38, 0x20),
        (0x40, 4),
        (0x50, 0xA0),
        (0x58, 0x14),
        (0x6C, 0x18),
    ] {
        let bytes = if big {
            value.to_be_bytes()
        } else {
            value.to_le_bytes()
        };
        b[at..at + 4].copy_from_slice(&bytes);
    }
    b[0x1C..0x20].copy_from_slice(&[1, 17, 13, 11]);
    b[0x24..0x28].copy_from_slice(&[0xFE, 4, 6, 1]);
    b[0x3C..0x40].copy_from_slice(&[7, 9, 2, 6]);
    b[0x64..0x67].copy_from_slice(&[0xFD, 4, 7]);
    b[0xA0..].copy_from_slice(b"ABCDEFGH");
    b
}

#[test]
fn version_four_fonts_read_both_byte_orders() -> Result<(), Error> {
    for big in [false, true] {
        let bytes = standalone_font_v4(big);
        let f = Font::parse_standalone(&bytes)?;
        assert_eq!(
            (u32::from(f.line_feed), u32::from(f.sheets.baseline)),
            (0x134, 0x103)
        );
        assert_eq!((f.height, f.width, f.ascent), (17, 13, 11));
        assert_eq!(f.default_width, cw(-2, 4, 6));
        assert_eq!(f.char_width(0x125), cw(-3, 4, 7));
        assert_eq!(f.glyph_index(0x42), Some(0x126));
        assert_eq!(f.glyph_index(0x43), Some(0x125));
        assert_eq!(f.sheets.format, 12);
        assert_eq!(f.sheets.data, [b"ABCD".to_vec(), b"EFGH".to_vec()]);
        assert!(Font::parse_standalone(&bytes[..bytes.len() - 1]).is_err());
    }
    Ok(())
}

fn cw(left: i8, glyph_width: u8, char_width: u8) -> CharWidth {
    CharWidth {
        left,
        glyph_width,
        char_width,
    }
}

fn small() -> Font {
    Font {
        font_type: 1,
        line_feed: 10,
        alter_char: 2,
        default_width: cw(0, 4, 5),
        encoding: 1,
        height: 8,
        width: 6,
        ascent: 7,
        sheets: Sheets {
            cell_width: 6,
            cell_height: 8,
            baseline: 7,
            max_char_width: 6,
            format: 0xB,
            per_row: 3,
            rows: 2,
            width: 32,
            height: 32,
            data: vec![(0..512).map(|i| (i * 7) as u8).collect(), vec![0x5A; 512]],
        },
        widths: vec![
            WidthBlock {
                first: 0,
                widths: vec![cw(0, 3, 4), cw(-1, 5, 6), cw(1, 2, 3)],
            },
            WidthBlock {
                first: 3,
                widths: vec![cw(0, 6, 7)],
            },
        ],
        maps: vec![
            CharMap {
                first: 0x41,
                last: 0x42,
                mapping: Mapping::Direct(0),
            },
            CharMap {
                first: 0x61,
                last: 0x63,
                mapping: Mapping::Table(vec![3, 0xFFFF, 1]),
            },
            CharMap {
                first: 0x100,
                last: 0x2000,
                mapping: Mapping::Scan(vec![(0x100, 2), (0x1FFF, 3)]),
            },
        ],
    }
}

#[test]
fn a_font_round_trips() {
    let f = small();
    let b = f.to_bytes();
    assert_eq!(&b[..4], b"CFNT");
    assert_eq!(u16::from_le_bytes([b[4], b[5]]), 0xFEFF);
    assert_eq!(u16::from_le_bytes([b[6], b[7]]), 0x14);
    assert_eq!(
        u32::from_le_bytes(b[12..16].try_into().unwrap()) as usize,
        b.len()
    );
    assert_eq!(
        u32::from_le_bytes(b[16..20].try_into().unwrap()),
        1 + 1 + 2 + 3
    );
    assert_eq!(&b[0x14..0x18], b"FINF");
    let tglp = u32::from_le_bytes(b[0x24..0x28].try_into().unwrap()) as usize;
    assert_eq!(&b[tglp - 8..tglp - 4], b"TGLP");
    let sheet = u32::from_le_bytes(b[tglp + 0x14..tglp + 0x18].try_into().unwrap()) as usize;
    assert_eq!(sheet % 0x80, 0);
    assert_eq!(b[sheet + 1], 7);
    assert_eq!(Font::parse(&b).unwrap(), f);
}

#[test]
fn glyph_lookup_follows_libctru() {
    let f = small();
    assert_eq!(f.glyph_index(0x41), Some(0));
    assert_eq!(f.glyph_index(0x42), Some(1));
    assert_eq!(f.glyph_index(0x61), Some(3));
    assert_eq!(f.glyph_index(0x62), Some(2));
    assert_eq!(f.glyph_index(0x1FFF), Some(3));
    assert_eq!(f.glyph_index(0x1000), Some(2));
    assert_eq!(f.glyph_index(0x10000), Some(2));
    assert_eq!(f.char_width(1), cw(-1, 5, 6));
    assert_eq!(f.char_width(3), cw(0, 6, 7));
    assert_eq!(f.char_width(9), cw(0, 4, 5));
    let none = Font {
        alter_char: 0xFFFF,
        ..small()
    };
    assert_eq!(none.glyph_index(0x7000), None);
}

#[test]
fn bad_fonts_are_refused() {
    let mut b = small().to_bytes();
    assert!(Font::parse(&b[..0x20]).is_err());
    b[0] = b'X';
    assert_eq!(Font::parse(&b), Err(Error::BadMagic("CFNT")));
    let mut b = small().to_bytes();
    b[0x24] = 0xF0;
    b[0x25] = 0xFF;
    assert!(Font::parse(&b).is_err());
}

fn font() -> Font {
    sysfont::build(sysfont::GLYPHS).expect("the glyph source builds")
}

#[test]
fn the_system_font_covers_ascii_and_latin1() {
    let f = font();
    let mut seen = std::collections::BTreeSet::new();
    for code in (0x20..0x7F).chain(0xA0..0x100) {
        let g = f.glyph_index(code).expect("a glyph");
        assert_ne!(g, f.alter_char, "U+{code:04X} is drawn");
        assert!(seen.insert(g), "U+{code:04X} has a glyph of its own");
    }
    for code in [0x2026, 0x20AC, 0x2019, 0x0131] {
        assert_ne!(f.glyph_index(code), Some(f.alter_char), "U+{code:04X}");
    }
    assert_eq!(f.glyph_index(0xFFFD), Some(f.alter_char));
    assert_eq!(f.glyph_index(0x3042), Some(f.alter_char));
    assert_eq!(sysfont::glyph_count(&f), 202);
}

#[test]
fn the_system_font_metrics_are_what_citro2d_reads() {
    let f = font();
    let s = &f.sheets;
    assert_eq!((s.cell_width, s.cell_height, s.baseline), (7, 12, 10));
    assert_eq!((f.width, f.height, f.ascent, f.line_feed), (7, 12, 10, 14));
    assert_eq!(s.format, 0xB);
    assert_eq!((s.width, s.height), (128, 256));
    assert_eq!((s.per_row, s.rows), (15, 19));
    assert_eq!(s.data.len(), 1);
    assert_eq!(s.data[0].len(), 128 * 256 / 2);
    assert!(u32::from(s.per_row) * u32::from(s.cell_width + 1) < u32::from(s.width));
    assert!(u32::from(s.rows) * u32::from(s.cell_height + 1) < u32::from(s.height));
    let space = f.char_width(f.glyph_index(0x20).unwrap());
    assert_eq!(space, cw(0, 0, 4));
    let a = f.char_width(f.glyph_index(0x41).unwrap());
    assert_eq!(a, cw(0, 5, 6));
    let i = f.char_width(f.glyph_index(0x69).unwrap());
    assert_eq!(i, cw(0, 3, 4));
    let max = (0..202).map(|g| f.char_width(g).char_width).max().unwrap();
    assert_eq!(s.max_char_width, max);
}

fn cell(f: &Font, code: u32) -> Vec<String> {
    let s = &f.sheets;
    let g = u32::from(f.glyph_index(code).unwrap());
    let tiles_x = u32::from(s.width) / 8;
    let lit = |x: u32, y: u32| {
        let mut m = 0;
        for b in 0..3 {
            m |= ((x & 7) >> b & 1) << (2 * b) | ((y & 7) >> b & 1) << (2 * b + 1);
        }
        let n = ((y / 8) * tiles_x + x / 8) * 64 + m;
        s.data[0][(n / 2) as usize] >> (4 * (n & 1)) & 0xF == 0xF
    };
    let w = f.char_width(g as u16).glyph_width as u32;
    let line = g / u32::from(s.per_row);
    let col = g % u32::from(s.per_row);
    let x0 = col * u32::from(s.cell_width + 1) + 1;
    let y0 = line * u32::from(s.cell_height + 1) + 1;
    (0..u32::from(s.cell_height))
        .map(|y| {
            (0..w)
                .map(|x| if lit(x0 + x, y0 + y) { '#' } else { '.' })
                .collect()
        })
        .collect()
}

#[test]
fn glyphs_sit_in_their_cells_top_row_first() {
    let f = font();
    let a = cell(&f, 0x41);
    assert_eq!(
        a,
        [
            ".....", ".....", ".....", ".###.", "#...#", "#...#", "#####", "#...#", "#...#",
            "#...#", ".....", "....."
        ]
    );
    let e = cell(&f, 0xC9);
    assert_eq!(&e[..4], ["...#.", "..#..", ".....", "#####"].as_slice());
    assert_eq!(e[3 + 6], "#####");
    let c = cell(&f, 0xE7);
    assert_eq!(&c[10..], ["...#.", "..##."].as_slice());
    let g = cell(&f, 0x67);
    assert_eq!(&g[9..], [".####", "....#", ".###."].as_slice());
}

#[test]
fn the_generated_c_asset_is_current() {
    let bytes = font().to_bytes();
    let c = sysfont::c_source(&font());
    let committed = include_str!("../../../../runtime/guests/3ds/sysfont.c");
    assert!(
        c == committed,
        "runtime/guests/3ds/sysfont.c is stale: run cargo run -p relift-3ds-formats --example sysfont > runtime/guests/3ds/sysfont.c"
    );
    assert_eq!(Font::parse(&bytes).unwrap(), font());
}

#[test]
fn a_bad_glyph_source_is_refused() {
    assert!(sysfont::build("U+0041\n#\n").is_err());
    assert!(sysfont::build("U+0041\n#x\n").is_err());
    assert!(sysfont::build("nonsense\n#\n").is_err());
}
