//! The Odyssey 2 cartridge and BIOS readers against synthetic images.

use relift_odyssey2_formats::synth::image;
use relift_odyssey2_formats::{Bios, Board, Cartridge, Charset, Error, Source};

#[test]
fn standard_sizes() {
    for (len, pages) in [(0x400, 1), (0x800, 1), (0x1000, 2), (0x2000, 4)] {
        let d = Cartridge::parse(&image(len), None).expect("valid").decision;
        assert_eq!(
            (d.board, d.pages, d.source),
            (Board::Standard, pages, Source::Detected),
            "{len}"
        );
    }
}

#[test]
fn four_k_is_ambiguous_with_the_p2_board() {
    let d = Cartridge::parse(&image(0x1000), None)
        .expect("valid")
        .decision;
    assert!(d.ambiguous);
    assert_eq!(d.alternatives, vec![Board::P2Data]);
    let d = Cartridge::parse(&image(0x1000), Some("p2data"))
        .expect("valid")
        .decision;
    assert_eq!(
        (d.board, d.source, d.ambiguous),
        (Board::P2Data, Source::Override, false)
    );
}

#[test]
fn large_boards_by_size() {
    let d = Cartridge::parse(&image(0x3000), None)
        .expect("valid")
        .decision;
    assert_eq!((d.board, d.pages), (Board::Page3k, 4));
    let d = Cartridge::parse(&image(0x4000), None)
        .expect("valid")
        .decision;
    assert_eq!((d.board, d.pages, d.ambiguous), (Board::Latch16k, 8, false));
}

#[test]
fn errors() {
    assert_eq!(Cartridge::parse(&[], None), Err(Error::Empty));
    assert_eq!(
        Cartridge::parse(&image(0x1800), None),
        Err(Error::UnknownSize(0x1800))
    );
    assert_eq!(
        Cartridge::parse(&image(0x800), Some("latch16k")),
        Err(Error::SizeMismatch {
            board: Board::Latch16k,
            len: 0x800
        })
    );
    assert_eq!(
        Cartridge::parse(&image(0x800), Some("nope")),
        Err(Error::UnknownBoard("nope".into()))
    );
}

#[test]
fn bios_is_one_kib() {
    assert_eq!(Bios::check(&image(0x400)).expect("valid").len, 0x400);
    assert_eq!(Bios::check(&image(0x800)), Err(Error::BiosSize(0x800)));
}

#[test]
fn charset_is_512_bytes() {
    assert_eq!(Charset::check(&image(0x200)).expect("valid").len, 0x200);
    assert_eq!(
        Charset::check(&image(0x400)),
        Err(Error::CharsetSize(0x400))
    );
    assert!(
        Charset::check(&[])
            .unwrap_err()
            .to_string()
            .starts_with("malformed:")
    );
}

#[test]
fn names_round_trip() {
    for b in Board::ALL {
        assert_eq!(Board::parse(b.name()), Ok(b));
    }
}
