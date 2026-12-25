//! The user shared font reader: every dump form, built from fonts relift's
//! own BCFNT writer makes (no console font is involved), comes back as the
//! same BCFNT and pointer list, and a file that is not a font is refused.

use relift_3ds_formats::Error;
use relift_3ds_formats::bcfnt::Font;
use relift_3ds_formats::shared_font::{CONSOLE_BASE, Form, MAX_FONT, lz_decompress, prepare};
use relift_3ds_formats::synth::{lz_literal, shared_font_block};
use relift_3ds_formats::sysfont;

/// A font unlike relift's own: other metrics and replacement glyph, so a
/// test can tell which one it got.
fn user_font() -> Font {
    let mut f = sysfont::build(sysfont::GLYPHS).expect("the glyph source builds");
    f.line_feed = 21;
    f.ascent = 17;
    f.alter_char = 1;
    f.widths[0].widths[0].char_width = 9;
    f
}

#[test]
fn every_dump_form_reads_back_as_the_same_font() {
    let font = user_font();
    let (bytes, ptrs) = font.layout();
    let block = shared_font_block(&bytes, &ptrs, 2, CONSOLE_BASE);
    let elsewhere = shared_font_block(&bytes, &ptrs, 3, 0x0800_0000);
    let mut bare = block[0x80..].to_vec();
    bare.truncate(bytes.len());
    let cases: Vec<(&str, Vec<u8>, Form, u32, bool)> = vec![
        ("bcfnt", bytes.clone(), Form::Bcfnt, 1, false),
        ("block", block.clone(), Form::Block, 2, false),
        ("block mapped elsewhere", elsewhere, Form::Block, 3, false),
        (
            "relocated font",
            bare,
            Form::Relocated(CONSOLE_BASE + 0x80),
            1,
            false,
        ),
        ("lz10 block", lz_literal(0x10, &block), Form::Block, 2, true),
        ("lz11 bcfnt", lz_literal(0x11, &bytes), Form::Bcfnt, 1, true),
    ];
    for (name, dump, form, region, compressed) in cases {
        let s = prepare(&dump).unwrap_or_else(|e| panic!("{name}: {e}"));
        assert_eq!(s.bytes, bytes, "{name}");
        assert_eq!(s.pointers, ptrs, "{name}");
        assert_eq!(s.form, form, "{name}");
        assert_eq!(s.region, region, "{name}");
        assert_eq!(s.compressed, compressed, "{name}");
        assert_eq!(Font::parse(&s.bytes).expect(name), font, "{name}");
    }
}

#[test]
fn a_block_with_trailing_space_keeps_only_the_font() {
    let (bytes, ptrs) = user_font().layout();
    let mut block = shared_font_block(&bytes, &ptrs, 1, CONSOLE_BASE);
    block.resize(0x33_2000, 0);
    assert_eq!(prepare(&block).expect("the block reads").bytes, bytes);
}

#[test]
fn lz11_back_references_decode() {
    let stream = [
        0x11,
        9,
        0,
        0,
        0b0001_0000,
        b'a',
        b'b',
        b'c',
        0x50,
        0x02,
        0,
        0,
        0,
    ];
    assert_eq!(lz_decompress(&stream).expect("decodes"), b"abcabcabc");
    let lz10 = [0x10, 6, 0, 0, 0b0100_0000, b'x', 0x20, 0x00];
    assert_eq!(lz_decompress(&lz10).expect("decodes"), b"xxxxxx");
}

#[test]
fn files_that_are_not_a_font_are_refused() {
    let (bytes, ptrs) = user_font().layout();
    assert_eq!(
        prepare(b"not a font at all, just text"),
        Err(Error::BadMagic("CFNT"))
    );
    assert!(matches!(
        prepare(&bytes[..0x30]),
        Err(Error::TooShort { .. })
    ));
    let mut big_endian = bytes.clone();
    big_endian[4..6].copy_from_slice(&[0xFE, 0xFF]);
    assert_eq!(
        prepare(&big_endian),
        Err(Error::Unsupported("a big-endian BCFNT"))
    );
    let mut no_finf = bytes.clone();
    no_finf[0x14..0x18].copy_from_slice(b"XXXX");
    assert_eq!(prepare(&no_finf), Err(Error::BadMagic("FINF")));
    let mut wild = bytes.clone();
    wild[0x28..0x2C].copy_from_slice(&0x00F0_0000u32.to_le_bytes());
    assert_eq!(
        prepare(&wild),
        Err(Error::Malformed("a font pointer lies outside the font"))
    );
    let mut moved = shared_font_block(&bytes, &ptrs, 1, CONSOLE_BASE);
    moved[0x80 + 0x24..0x80 + 0x28].copy_from_slice(&0x10u32.to_le_bytes());
    assert!(prepare(&moved).is_err());
    let mut huge = bytes.clone();
    huge.resize(MAX_FONT as usize + 1, 0);
    assert_eq!(
        prepare(&huge),
        Err(Error::Unsupported(
            "a font larger than the shared font block"
        ))
    );
    assert!(prepare(&[0x11, 0xFF, 0xFF, 0xFF, 0]).is_err());
    assert!(prepare(&lz_literal(0x11, b"short and no font")).is_err());
}
