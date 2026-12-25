//! The NES readers against synthetic images.

use relift_nes_formats::fds::{Container, FDS_SIDE, QD_SIDE};
use relift_nes_formats::ines::{Console, Mirroring, Timing, Variant};
use relift_nes_formats::mapper::{MAPPERS, lookup, resolve};
use relift_nes_formats::synth::{
    DiskFile, HeaderSpec, fds, fds_headerless, header, nes2, pattern, side, unif, unif_chunk,
};
use relift_nes_formats::unif::UnifMirroring;
use relift_nes_formats::{Error, Fds, FileKind, Image, Ines, Kind, Unif};

fn ines1(prg: u8, chr: u8, f6: u8, f7: u8, tail: &[u8]) -> Vec<u8> {
    let mut v = header(&HeaderSpec {
        prg,
        chr,
        flags6: f6,
        flags7: f7,
        ..HeaderSpec::default()
    });
    v.extend(pattern(
        usize::from(prg) * 16384 + usize::from(chr) * 8192,
        3,
    ));
    v.extend_from_slice(tail);
    v
}

#[test]
fn ines1_basic_fields() {
    let img = ines1(2, 1, 0x41, 0x10, &[]);
    let c = Ines::parse(&img).expect("valid");
    assert_eq!(c.variant, Variant::Ines1);
    assert_eq!(c.mapper, 0x14);
    assert_eq!((c.prg_rom, c.chr_rom), (32768, 8192));
    assert_eq!(c.mirroring, Mirroring::Vertical);
    assert!(!c.battery);
    assert_eq!(c.prg.of(&img), &img[16..16 + 32768]);
    assert_eq!(c.chr.of(&img), &img[16 + 32768..]);
    assert_eq!(c.trailing.len, 0);
    assert_eq!(c.console, Console::Nes);
    assert_eq!(c.timing, Timing::Ntsc);
    assert!(c.prg_ram_inferred);
    assert_eq!(c.prg_ram, 8192);
    assert_eq!(c.chr_ram, 0);
}

#[test]
fn ines1_chr_ram_battery_and_four_screen() {
    let img = ines1(1, 0, 0x0A, 0, &[]);
    let c = Ines::parse(&img).expect("valid");
    assert_eq!(c.mirroring, Mirroring::FourScreen);
    assert!(c.battery);
    assert_eq!(c.prg_nvram, 8192);
    assert_eq!(c.prg_ram, 0);
    assert_eq!(c.chr_ram, 8192);
    assert_eq!(c.chr.len, 0);
}

#[test]
fn ines1_ram_units_and_pal_flag() {
    let mut img = ines1(1, 1, 0, 0, &[]);
    img[8] = 4;
    img[9] = 1;
    let c = Ines::parse(&img).expect("valid");
    assert_eq!(c.prg_ram, 4 * 8192);
    assert!(!c.prg_ram_inferred);
    assert_eq!(c.timing, Timing::Pal);
}

#[test]
fn ines1_console_bits() {
    for (f7, console) in [
        (0, Console::Nes),
        (1, Console::VsSystem),
        (2, Console::PlayChoice10),
    ] {
        let c = Ines::parse(&ines1(1, 1, 0, f7, &[])).expect("valid");
        assert_eq!(c.console, console);
    }
}

#[test]
fn ines1_trainer_moves_the_rom() {
    let mut img = header(&HeaderSpec {
        prg: 1,
        chr: 1,
        flags6: 0x04,
        ..HeaderSpec::default()
    });
    img.extend(pattern(512, 9));
    img.extend(pattern(16384 + 8192, 4));
    let c = Ines::parse(&img).expect("valid");
    let t = c.trainer.expect("trainer");
    assert_eq!((t.offset, t.len), (16, 512));
    assert_eq!(c.prg.offset, 16 + 512);
    assert_eq!(c.chr.offset, 16 + 512 + 16384);
}

#[test]
fn archaic_garbage_ignores_the_high_mapper_nibble() {
    let mut img = ines1(1, 1, 0x10, 0x40, &[]);
    img[8..16].copy_from_slice(b"DiskDude");
    let c = Ines::parse(&img).expect("valid");
    assert_eq!(c.variant, Variant::Archaic);
    assert_eq!(c.mapper, 1);
    assert_eq!(c.console, Console::Nes);
}

#[test]
fn trailing_bytes_are_reported() {
    let img = ines1(1, 1, 0, 0, &[1, 2, 3]);
    let c = Ines::parse(&img).expect("valid");
    assert_eq!(c.trailing.len, 3);
    assert_eq!(c.trailing.of(&img), &[1, 2, 3]);
}

#[test]
fn nes2_fields() {
    let spec = HeaderSpec {
        prg: 2,
        chr: 1,
        flags6: 0x20 | 0x02 | 0x01,
        flags7: 0x30 | 0x01,
        byte8: 0x25,
        byte9: 0,
        byte10: 0x71,
        byte11: 0x92,
        byte12: 0x02,
        byte13: 0x4B,
        byte14: 0x02,
        byte15: 0x2A,
    };
    let img = nes2(&spec, 32768, 8192);
    let c = Ines::parse(&img).expect("valid");
    assert!(c.is_nes2());
    assert_eq!(c.mapper, 0x0532);
    assert_eq!(c.submapper, 2);
    assert_eq!((c.prg_rom, c.chr_rom), (32768, 8192));
    assert_eq!(c.prg_ram, 128);
    assert_eq!(c.prg_nvram, 8192);
    assert_eq!(c.chr_ram, 256);
    assert_eq!(c.chr_nvram, 32768);
    assert!(c.battery);
    assert_eq!(c.mirroring, Mirroring::Vertical);
    assert_eq!(c.console, Console::VsSystem);
    assert_eq!((c.vs_ppu, c.vs_hardware), (Some(0xB), Some(4)));
    assert_eq!(c.timing, Timing::Multiple);
    assert_eq!(c.misc_roms, 2);
    assert_eq!(c.expansion_device, Some(0x2A));
    assert_eq!(c.trailing.len, 0);
}

#[test]
fn nes2_extended_console_and_dendy() {
    let spec = HeaderSpec {
        prg: 1,
        flags7: 0x03,
        byte12: 3,
        byte13: 0x09,
        ..HeaderSpec::default()
    };
    let c = Ines::parse(&nes2(&spec, 16384, 0)).expect("valid");
    assert_eq!(c.console, Console::Extended);
    assert_eq!(c.extended_console, Some(9));
    assert_eq!(c.timing, Timing::Dendy);
}

#[test]
fn nes2_large_sizes_use_the_high_nibbles() {
    let spec = HeaderSpec {
        prg: 0x01,
        chr: 0x02,
        byte9: 0x11,
        ..HeaderSpec::default()
    };
    let c = Ines::parse(&nes2(&spec, 0x101 * 16384, 0x102 * 8192)).expect("valid");
    assert_eq!(c.prg_rom, 0x101 * 16384);
    assert_eq!(c.chr_rom, 0x102 * 8192);
}

#[test]
fn nes2_exponent_form() {
    let spec = HeaderSpec {
        prg: (14 << 2) | 1,
        chr: (13 << 2) | 2,
        byte9: 0xFF,
        ..HeaderSpec::default()
    };
    let prg = (1usize << 14) * 3;
    let chr = (1usize << 13) * 5;
    let c = Ines::parse(&nes2(&spec, prg, chr)).expect("valid");
    assert_eq!(c.prg_rom, prg as u64);
    assert_eq!(c.chr_rom, chr as u64);
}

#[test]
fn nes2_flag_with_sizes_that_do_not_fit_reads_as_ines1() {
    let mut img = ines1(1, 1, 0, 0x08, &[]);
    img[9] = 0x01;
    let c = Ines::parse(&img).expect("valid");
    assert_eq!(c.variant, Variant::Ines1);
}

#[test]
fn refusals() {
    assert_eq!(Ines::parse(&[]), Err(Error::Empty));
    assert!(matches!(
        Ines::parse(b"NES\x1A"),
        Err(Error::TooShort { .. })
    ));
    let mut bad = ines1(1, 1, 0, 0, &[]);
    bad[0] = b'X';
    assert!(matches!(Ines::parse(&bad), Err(Error::BadMagic(_))));
    let mut short = ines1(2, 1, 0, 0, &[]);
    short.truncate(short.len() - 1);
    assert!(matches!(Ines::parse(&short), Err(Error::Truncated { .. })));
    let mut notrainer = header(&HeaderSpec {
        flags6: 4,
        ..HeaderSpec::default()
    });
    notrainer.extend([0u8; 100]);
    assert!(matches!(
        Ines::parse(&notrainer),
        Err(Error::Truncated { .. })
    ));
    let spec = HeaderSpec {
        prg: 0x40,
        byte9: 0x0F,
        ..HeaderSpec::default()
    };
    let mut nes2_short = nes2(&spec, 0, 0);
    nes2_short.extend([0u8; 10]);
    assert!(matches!(
        Ines::parse(&nes2_short),
        Err(Error::Truncated { .. })
    ));
    let exp = HeaderSpec {
        prg: 0xFF,
        byte9: 0x0F,
        flags7: 0x08,
        ..HeaderSpec::default()
    };
    let huge = header(&exp);
    assert!(matches!(Ines::parse(&huge), Err(Error::Truncated { .. })));
}

fn unif_image() -> Vec<u8> {
    unif(
        7,
        &[
            unif_chunk(b"MAPR", b"SYNTH-BOARD\0"),
            unif_chunk(b"NAME", b"synthetic\0"),
            unif_chunk(b"PRG0", &pattern(100, 1)),
            unif_chunk(b"PRG1", &pattern(60, 2)),
            unif_chunk(b"CHR0", &pattern(50, 3)),
            unif_chunk(b"MIRR", &[1]),
            unif_chunk(b"BATR", &[1]),
            unif_chunk(b"TVCI", &[1]),
            unif_chunk(b"XXXX", &[9, 9]),
        ],
    )
}

#[test]
fn unif_fields() {
    let img = unif_image();
    let u = Unif::parse(&img).expect("valid");
    assert_eq!(u.revision, 7);
    assert_eq!(u.board, "SYNTH-BOARD");
    assert_eq!(u.name.as_deref(), Some("synthetic"));
    assert_eq!(u.mirroring, Some(UnifMirroring::Fixed(Mirroring::Vertical)));
    assert!(u.battery);
    assert_eq!(u.timing, Some(Timing::Pal));
    assert_eq!(u.prg_len(), 160);
    assert_eq!(u.chr_len(), 50);
    assert_eq!(u.prg[1].expect("prg1").of(&img), &pattern(60, 2)[..]);
    assert!(u.prg[2].is_none());
    assert_eq!(u.chunks.len(), 9);
    assert_eq!(u.chunks[8].id, "XXXX");
}

#[test]
fn unif_refusals() {
    assert_eq!(Unif::parse(&[]), Err(Error::Empty));
    assert!(matches!(Unif::parse(b"UNIF"), Err(Error::TooShort { .. })));
    let mut bad = unif_image();
    bad[0] = b'V';
    assert!(matches!(Unif::parse(&bad), Err(Error::BadMagic(_))));
    let mut cut = unif_image();
    cut.truncate(cut.len() - 1);
    assert!(matches!(Unif::parse(&cut), Err(Error::Truncated { .. })));
    let nomapr = unif(1, &[unif_chunk(b"PRG0", &[1])]);
    assert_eq!(Unif::parse(&nomapr), Err(Error::MissingChunk("MAPR")));
    let twice = unif(
        1,
        &[
            unif_chunk(b"MAPR", b"X"),
            unif_chunk(b"PRG0", &[1]),
            unif_chunk(b"PRG0", &[2]),
        ],
    );
    assert!(matches!(Unif::parse(&twice), Err(Error::Malformed { .. })));
    let mut stub = unif(1, &[unif_chunk(b"MAPR", b"X")]);
    stub.extend([1, 2, 3]);
    assert!(matches!(Unif::parse(&stub), Err(Error::Malformed { .. })));
}

fn files() -> Vec<DiskFile> {
    vec![
        DiskFile {
            id: 0,
            name: "BOOT",
            addr: 0x6000,
            kind: 0,
            data: pattern(100, 5),
        },
        DiskFile {
            id: 1,
            name: "TILES",
            addr: 0,
            kind: 1,
            data: pattern(64, 6),
        },
        DiskFile {
            id: 5,
            name: "MAP",
            addr: 0x2000,
            kind: 2,
            data: pattern(8, 7),
        },
    ]
}

fn check_side(d: &Fds, i: usize, img: &[u8]) {
    let s = &d.sides[i];
    let info = s.info.as_ref().expect("info");
    assert!(info.verified);
    assert_eq!(info.game_name, "SYN");
    assert_eq!(info.manufacturer, 1);
    assert_eq!(info.game_type, 0x20);
    assert_eq!(info.revision, 2);
    assert_eq!(info.boot_file, 1);
    assert_eq!(info.manufacturing_date, [0x62, 0x12, 0x25]);
    assert_eq!(info.country, 0x49);
    assert_eq!(s.file_count, Some(2));
    assert_eq!(s.files.len(), 3);
    assert!(s.problems.is_empty(), "{:?}", s.problems);
    let f = &s.files;
    assert_eq!(
        (f[0].id, f[0].name.as_str(), f[0].load_addr),
        (0, "BOOT", 0x6000)
    );
    assert_eq!(f[0].kind, FileKind::Prg);
    assert_eq!(f[1].kind, FileKind::Chr);
    assert_eq!(f[2].kind, FileKind::Nametable);
    assert!(!f[0].hidden && !f[1].hidden && f[2].hidden);
    assert_eq!(f[0].data.of(img), &pattern(100, 5)[..]);
    assert_eq!(f[1].data.of(img), &pattern(64, 6)[..]);
    assert_eq!(f[2].data.of(img), &pattern(8, 7)[..]);
    assert_eq!(f[2].size, 8);
}

#[test]
fn fds_with_header_two_sides() {
    let a = side(b"SYN", 0, 1, &files(), 2, false);
    let b = side(b"SYN", 1, 1, &files(), 2, false);
    let img = fds(&[a, b]);
    let d = Fds::parse(&img).expect("valid");
    assert_eq!(d.container, Container::FdsHeader);
    assert_eq!(d.sides.len(), 2);
    assert_eq!(d.sides[1].offset, 16 + FDS_SIDE);
    check_side(&d, 0, &img);
    check_side(&d, 1, &img);
    assert_eq!(d.file_count(), 6);
    assert_eq!(d.problem_count(), 0);
    assert_eq!(Image::detect(&img), Ok(Kind::Fds));
}

#[test]
fn fds_headerless_by_size() {
    let img = fds_headerless(&[side(b"SYN", 0, 1, &files(), 2, false)]);
    assert_eq!(img.len(), FDS_SIDE);
    let d = Fds::parse(&img).expect("valid");
    assert_eq!(d.container, Container::FdsHeaderless);
    check_side(&d, 0, &img);
}

#[test]
fn qd_skips_the_crcs() {
    let img = fds_headerless(&[side(b"SYN", 0, 1, &files(), 2, true)]);
    assert_eq!(img.len(), QD_SIDE);
    let d = Fds::parse(&img).expect("valid");
    assert_eq!(d.container, Container::Qd);
    check_side(&d, 0, &img);
    assert_eq!(Image::detect(&img), Ok(Kind::Qd));
    assert_eq!(Image::parse(&img).expect("valid").kind(), Kind::Qd);
}

#[test]
fn disk_without_files_and_with_zero_padding() {
    let img = fds_headerless(&[side(b"EMP", 0, 0, &[], 0, false)]);
    let d = Fds::parse(&img).expect("valid");
    assert!(d.sides[0].files.is_empty());
    assert_eq!(d.sides[0].file_count, Some(0));
    assert!(d.sides[0].problems.is_empty());
}

#[test]
fn malformed_blocks_are_reported_with_offsets() {
    let mut s = side(b"SYN", 0, 1, &files(), 2, false);
    s[0] = 9;
    let d = Fds::parse(&fds_headerless(&[s])).expect("valid");
    assert_eq!(d.sides[0].problems[0].offset, 0);
    assert!(d.sides[0].info.is_none());

    let mut s = side(b"SYN", 0, 1, &files(), 2, false);
    s[1] = b'X';
    let d = Fds::parse(&fds_headerless(&[s])).expect("valid");
    assert!(!d.sides[0].info.as_ref().expect("info").verified);
    assert_eq!(d.sides[0].problems[0].offset, 0);
    assert_eq!(d.sides[0].files.len(), 3);

    let mut s = side(b"SYN", 0, 1, &files(), 2, false);
    s[56] = 7;
    let d = Fds::parse(&fds_headerless(&[s])).expect("valid");
    assert_eq!(d.sides[0].problems[0].offset, 56);
    assert!(d.sides[0].files.is_empty());

    let mut s = side(b"SYN", 0, 1, &files(), 2, false);
    let second = 56 + 2 + 16 + 1 + 100;
    s[second + 16] = 8;
    let d = Fds::parse(&fds_headerless(&[s])).expect("valid");
    assert_eq!(d.sides[0].files.len(), 1);
    assert_eq!(d.sides[0].problems[0].offset, second + 16);

    let mut s = side(b"SYN", 0, 1, &files(), 2, false);
    s[58 + 13] = 0xFF;
    s[58 + 14] = 0xFF;
    let d = Fds::parse(&fds_headerless(&[s])).expect("valid");
    assert!(d.sides[0].files.is_empty());
    assert_eq!(d.sides[0].problems.len(), 1);
}

#[test]
fn fds_refusals() {
    assert_eq!(Fds::parse(&[]), Err(Error::Empty));
    assert!(matches!(
        Fds::parse(&[0u8; 1000]),
        Err(Error::BadDiskSize(1000))
    ));
    assert!(matches!(
        Fds::parse(b"FDS\x1A\x01"),
        Err(Error::TooShort { .. })
    ));
    let mut img = fds(&[side(b"SYN", 0, 1, &files(), 2, false)]);
    img[4] = 2;
    assert!(matches!(Fds::parse(&img), Err(Error::Truncated { .. })));
    img[4] = 0;
    assert!(matches!(Fds::parse(&img), Err(Error::Truncated { .. })));
}

#[test]
fn detection_by_content() {
    assert_eq!(Image::detect(&[]), Err(Error::Empty));
    assert_eq!(Image::detect(&[1, 2, 3]), Err(Error::UnknownFormat));
    assert_eq!(Image::detect(&ines1(1, 1, 0, 0, &[])), Ok(Kind::Ines));
    assert_eq!(Image::detect(&unif_image()), Ok(Kind::Unif));
    assert!(matches!(Image::parse(&unif_image()), Ok(Image::Unif(_))));
    assert!(matches!(
        Image::parse(&ines1(1, 1, 0, 0, &[])),
        Ok(Image::Ines(_))
    ));
}

#[test]
fn mapper_table_is_sorted_and_resolves_submappers() {
    assert!(MAPPERS.windows(2).all(|w| w[0].number < w[1].number));
    for m in MAPPERS {
        assert_eq!(m.support.name(), "planned");
        assert!(!m.name.is_empty() && !m.description.is_empty());
    }
    for n in [
        0u16, 1, 2, 3, 4, 5, 7, 9, 10, 11, 13, 16, 18, 19, 21, 22, 23, 24, 25, 26, 30, 34, 48, 64,
        66, 68, 69, 71, 73, 75, 85, 111, 206, 210,
    ] {
        assert!(lookup(n).is_some(), "mapper {n}");
    }
    assert!(lookup(1000).is_none());
    assert_eq!(resolve(4, 0).expect("row").name, "MMC3");
    assert_eq!(resolve(4, 1).expect("row").name, "MMC6");
    assert_eq!(resolve(34, 2).expect("row").name, "BNROM");
    assert_eq!(resolve(210, 2).expect("row").name, "Namco 340");
    assert!(resolve(1000, 0).is_none());
}
