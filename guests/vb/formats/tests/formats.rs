//! The cartridge reader against synthetic images.

use relift_vb_formats::header::{Layout, VECTORS};
use relift_vb_formats::synth::{self, Spec};
use relift_vb_formats::{Error, Header};

#[test]
fn header_decodes() {
    let rom = synth::rom(&Spec::default());
    let h = Header::parse(&rom).expect("a valid image");
    assert_eq!(h.title, "SYNTH TEST");
    assert_eq!(h.maker, "ZZ");
    assert_eq!(h.game_code, "VSYN");
    assert_eq!(h.version, 0);
    assert!(h.reserved_zero);
    assert_eq!(h.layout.bytes, 64 * 1024);
    assert_eq!(h.layout.mirrors, 256);
}

#[test]
fn shift_jis_title() {
    let rom = synth::rom(&Spec {
        title: vec![0x83, 0x65, 0x83, 0x58, 0x83, 0x67],
        ..Spec::default()
    });
    assert_eq!(
        Header::parse(&rom).expect("valid").title,
        "\u{30c6}\u{30b9}\u{30c8}"
    );
}

#[test]
fn sizes_and_mirrors() {
    let mib = 1024 * 1024;
    for (len, mbit, mirrors) in [
        (mib / 2, 4, 32),
        (mib, 8, 16),
        (2 * mib, 16, 8),
        (16 * mib, 128, 1),
    ] {
        let l = Layout::of(len).expect("a ROM size");
        assert_eq!((l.mbit, l.mirrors), (mbit, mirrors));
    }
    let l = Layout::of(mib).expect("a ROM size");
    assert_eq!(l.offset(0xFFFF_FFF0), mib - 0x10);
    assert_eq!(l.offset(0x0700_0000), 0);
    assert_eq!(l.offset(0x0710_0004), 4);
}

#[test]
fn bad_sizes_are_refused() {
    for len in [3 * 1024 * 1024, 32 * 1024 * 1024, 1024 * 1024 + 2] {
        let rom = synth::rom(&Spec {
            len,
            ..Spec::default()
        });
        assert_eq!(Header::parse(&rom), Err(Error::BadSize(len)));
    }
    assert_eq!(Header::parse(&[0; 100]), Err(Error::TooShort(100)));
}

#[test]
fn vectors_hold_a_jump_to_the_rom_start() {
    let rom = synth::rom(&Spec::default());
    for v in &VECTORS {
        let s = Header::slot(&rom, v);
        let start = (0x1_0000_0000u64 - rom.len() as u64) as u32;
        assert_eq!(s[..4], synth::jr(v.address, start));
    }
    let reset = Header::slot(&rom, &VECTORS[12]);
    assert_eq!(reset[1] >> 2, 0x2A);
}
