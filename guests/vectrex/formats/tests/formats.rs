//! The Vectrex reader against synthetic images.

use relift_vectrex_formats::{Banking, Cartridge, Error, Header, SystemRom, synth};

#[test]
fn header_decodes() {
    let mut img = synth::header(
        "1983",
        0xFD0D,
        &[
            (-8, 0x50, 0x20, -0x40, "DEMO"),
            (-6, 0x40, 0x10, -0x30, "TWO"),
        ],
    );
    let len = img.len();
    img.extend([0x20, 0xFE]);
    let h = Header::parse(&img).expect("a header");
    assert_eq!(h.copyright, b"g GCE 1983");
    assert_eq!(h.year, Some(1983));
    assert_eq!(h.music, 0xFD0D);
    assert_eq!(h.lines.len(), 2);
    assert_eq!(h.lines[0].height, -8);
    assert_eq!(h.lines[0].width, 0x50);
    assert_eq!(h.lines[0].y, 0x20);
    assert_eq!(h.lines[0].x, -0x40);
    assert_eq!(h.lines[0].text_lossy(), "DEMO");
    assert_eq!(h.lines[1].text_lossy(), "TWO");
    assert_eq!(usize::from(h.code_start), len);
}

#[test]
fn year_is_optional() {
    let mut img = b"g GCE".to_vec();
    img.extend([0x80, 0x12, 0x34, 0x00]);
    let h = Header::parse(&img).expect("a header");
    assert_eq!(h.year, None);
    assert_eq!(h.music, 0x1234);
    assert!(h.lines.is_empty());
    assert_eq!(h.code_start, 9);
}

#[test]
fn missing_magic_is_unsupported() {
    let e = Header::parse(&[0x20, 0xFE, 0, 0]).expect_err("no header");
    assert!(matches!(e, Error::Unsupported(_)), "{e}");
    assert!(e.to_string().contains("g GCE"));
}

#[test]
fn truncated_header_is_reported() {
    let img = synth::header("2026", 0, &[(-8, 0x50, 0, 0, "LONG TITLE")]);
    for cut in [8, 11, 12, 15, img.len() - 3, img.len() - 1] {
        let e = Header::parse(&img[..cut]).expect_err("truncated");
        assert!(matches!(e, Error::Truncated(_)), "cut {cut}: {e}");
    }
}

#[test]
fn unterminated_text_is_unsupported() {
    let mut img = synth::header("2026", 0, &[]);
    img.pop();
    img.extend([0xF8, 0x50, 0, 0]);
    img.extend(std::iter::repeat_n(b'A', 100));
    let e = Header::parse(&img).expect_err("too long");
    assert!(matches!(e, Error::Unsupported(_)), "{e}");
}

#[test]
fn plain_cart_reads() {
    let c = Cartridge::parse(&synth::cart(0x2000, "PLAIN")).expect("a cart");
    assert_eq!(c.len, 0x2000);
    assert_eq!(c.banking, Banking::Plain);
    assert_eq!(c.headers.len(), 1);
    assert_eq!(c.headers[0].lines[0].text_lossy(), "PLAIN");
}

#[test]
fn full_window_is_plain() {
    let c = Cartridge::parse(&synth::cart(0x8000, "FULL")).expect("a cart");
    assert_eq!(c.banking, Banking::Plain);
}

#[test]
fn sixty_four_k_is_two_pb6_banks() {
    let c = Cartridge::parse(&synth::banked("ONE", "TWO")).expect("a cart");
    assert_eq!(c.banking, Banking::Pb6);
    assert_eq!(c.headers.len(), 2);
    assert_eq!(c.headers[1].lines[0].text_lossy(), "TWO");
    assert_eq!(c.banking.name(), "pb6");
}

#[test]
fn odd_sizes_are_unsupported() {
    for n in [0x8001, 0xC000, 0x20000] {
        let mut img = synth::cart(0x8000, "X");
        img.resize(n, 0);
        let e = Cartridge::parse(&img).expect_err("odd size");
        assert!(matches!(e, Error::Unsupported(_)), "{n}: {e}");
    }
    assert_eq!(Cartridge::parse(&[]), Err(Error::Empty));
}

#[test]
fn system_rom_shape_checks() {
    let r = SystemRom::parse(&synth::system_rom(0xF000)).expect("a rom");
    assert_eq!(r.vectors[6], 0xF000);
    assert_eq!(r.vectors[0], 0xE000);
    let e = SystemRom::parse(&synth::system_rom(0x1000)).expect_err("bad reset");
    assert!(e.to_string().contains("RESET"), "{e}");
    let e = SystemRom::parse(&[0; 0x1000]).expect_err("bad size");
    assert!(e.to_string().contains("8192"), "{e}");
}
