use relift_intv_formats::cfg::Cfg;
use relift_intv_formats::crc::{crc32_4, dowcrc, icart16, ieee32};
use relift_intv_formats::map::{BANKSW, NARROW, PFE, READ, WRITE};
use relift_intv_formats::{Cartridge, Compat, Error, Format, Range, luigi, rom, synth};

const V1: [u8; 16] = [
    0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F,
];
const V2: [u8; 4] = [0x4A, 0x5A, 0x6A, 0x7A];

#[test]
fn luigi_checksums_match_the_spec_vectors() {
    assert_eq!(ieee32(&V1), 0xCECE_E288);
    assert_eq!(ieee32(&V2), 0x9B04_D72C);
    assert_eq!(ieee32(&[0; 8]), 0x6522_DF69);
    assert_eq!(ieee32(&[0xFF; 8]), 0x2144_DF1C);
    assert_eq!(dowcrc(&V1), 0x00);
    assert_eq!(dowcrc(&V2), 0xB8);
    assert_eq!(dowcrc(&[0; 8]), 0x00);
    assert_eq!(dowcrc(&[0xFF; 8]), 0x84);
    assert_eq!(crc32_4(&V1), 0x9BB9_9201);
    assert_eq!(crc32_4(&V2), 0x02CB_247E);
    assert_eq!(crc32_4(&[0; 8]), 0);
    assert_eq!(crc32_4(&[0xFF; 8]), 0xC44F_F94D);
}

#[test]
fn intellicart_crc_is_ccitt_false() {
    assert_eq!(icart16(b"123456789"), 0x29B1);
    assert_eq!(icart16(&[]), 0xFFFF);
}

#[test]
fn bin_without_cfg_takes_the_default_map() {
    let w = synth::decles(0x3000, 5);
    let c = Cartridge::parse(&synth::bin(&w), None).unwrap();
    assert_eq!(c.format, Format::Bin);
    assert_eq!(
        c.layout.readable(),
        vec![
            Range {
                lo: 0x5000,
                hi: 0x6FFF
            },
            Range {
                lo: 0xD000,
                hi: 0xDFFF
            }
        ]
    );
    assert_eq!(c.layout.read(0x5000), Some(w[0]));
    assert_eq!(c.layout.read(0xD000), Some(w[0x2000]));
    assert_eq!(c.layout.read(0x7000), None);
    assert!(c.notes[0].contains("default map"));
}

#[test]
fn bin_errors() {
    assert_eq!(Cartridge::parse(&[], None).unwrap_err(), Error::Empty);
    assert_eq!(
        Cartridge::parse(&[1, 2, 3], None).unwrap_err(),
        Error::OddLength(3)
    );
    let big = synth::bin(&vec![0; 0x4001]);
    assert_eq!(
        Cartridge::parse(&big, None).unwrap_err(),
        Error::NeedsCfg(0x4001)
    );
    let small = synth::bin(&[1, 2]);
    let e = Cartridge::parse(&small, Some("[mapping]\n$0000 - $0003 = $5000\n")).unwrap_err();
    assert!(matches!(e, Error::MappingPastEnd { .. }));
}

#[test]
fn cfg_sections_and_vars() {
    let text = "; header\n[mapping]\n$0000 - $0FFF = $5000\n$1000 - $1FFF = $E000 PAGE 0 ; first\n\
                $2000 - $2FFF = $E000 PAGE 1\n[memattr]\n$D000 - $D7FF = RAM 8\n$8040 - $9F7F = RAM 16\n\
                [bankswitch]\n$6000 - $6100\n[keys]\nfoo = bar\n[vars]\nname = \"Test; Cart\"\necs = 1\nvoice = 1\njlp = 1\njlp_flash = 2\n";
    let cfg = Cfg::parse(text).unwrap();
    assert_eq!(cfg.mapping.len(), 3);
    assert_eq!(cfg.mapping[1].page, Some(0));
    assert_eq!(cfg.var("name"), Some("Test; Cart"));
    assert_eq!(cfg.skipped, vec!["keys".to_string()]);
    let w = synth::decles(0x3000, 9);
    let c = Cartridge::parse(&synth::bin(&w), Some(text)).unwrap();
    assert_eq!(c.format, Format::BinCfg);
    assert_eq!(c.title.as_deref(), Some("Test; Cart"));
    assert_eq!(c.features.ecs, Compat::Requires);
    assert_eq!(c.features.voice, Compat::Enhanced);
    assert_eq!(c.features.jlp_accel, 3);
    assert_eq!(c.features.jlp_flash, 2);
    assert_eq!(c.layout.read(0xE000), Some(w[0x1000]));
    assert_eq!(c.layout.paged(), vec![(0xE, vec![0, 1])]);
    assert!(c.layout.flip[0xE1] & PFE != 0);
    let page1 = u32::from(c.layout.flip[0xE1] & 0xFFF0) << 8;
    assert_eq!(c.layout.words[&page1], w[0x2000]);
    assert_eq!(c.layout.perm[0xD0], READ | WRITE | NARROW);
    assert_eq!(c.layout.perm[0x80] & NARROW, 0);
    assert_eq!(
        c.layout.bankswitched(),
        vec![Range {
            lo: 0x6000,
            hi: 0x67FF
        }]
    );
    assert!(c.layout.perm[0x60] & BANKSW != 0);
}

#[test]
fn cfg_errors_name_the_line() {
    let e = Cfg::parse("[mapping]\n$0000 = $5000\n").unwrap_err();
    assert!(matches!(e, Error::Cfg { line: 2, .. }));
    let e = Cfg::parse("[memattr]\n$D000 - $D7FF = RAM 12\n").unwrap_err();
    assert!(matches!(e, Error::Cfg { line: 2, .. }));
    let e = Cfg::parse("$0000 - $1 = $5000\n").unwrap_err();
    assert!(matches!(e, Error::Cfg { line: 1, .. }));
}

#[test]
fn cfg_numbers_follow_the_jzintv_rule() {
    use relift_intv_formats::cfg::number;
    assert_eq!(number("$1F").unwrap(), 0x1F);
    assert_eq!(number("10").unwrap(), 10);
    assert_eq!(number("1F").unwrap(), 0x1F);
    assert!(number("zz").is_err());
}

fn access_5000_d000() -> [u8; 16] {
    let mut a = [0u8; 16];
    a[5] = 0x11;
    a[0xD] = 0x03;
    a[0xE] = 0x99;
    a
}

#[test]
fn rom_segments_tables_and_tags() {
    let w = synth::decles(0x1000, 3);
    let mut fine = synth::fine_open();
    fine[0xD] = 0x03;
    let flags = [0b1100_0100u8, 0, 0, 0b1100_0000, 4];
    let img = synth::rom(
        rom::MAGIC,
        &[(0x50, &w)],
        &access_5000_d000(),
        &fine,
        &[(0x01, b"Synthetic"), (0x06, &flags)],
    );
    let c = Cartridge::parse(&img, None).unwrap();
    assert_eq!(c.format, Format::Rom);
    assert_eq!(c.title.as_deref(), Some("Synthetic"));
    assert_eq!(c.features.ecs, Compat::Incompatible);
    assert_eq!(c.features.voice, Compat::Enhanced);
    assert_eq!(c.features.jlp_accel, 3);
    assert_eq!(c.features.jlp_flash, 4);
    assert_eq!(c.layout.read(0x5000), Some(w[0]));
    assert_eq!(c.layout.read(0x5FFF), Some(w[0xFFF]));
    assert_eq!(
        c.layout.writable(),
        vec![(
            Range {
                lo: 0xD000,
                hi: 0xD3FF
            },
            16
        )]
    );
    assert_eq!(
        c.layout.bankswitched(),
        vec![Range {
            lo: 0xE000,
            hi: 0xEFFF
        }]
    );
    let cc3 = synth::rom(
        rom::MAGIC_CC3,
        &[(0x50, &w)],
        &access_5000_d000(),
        &fine,
        &[],
    );
    assert_eq!(Cartridge::parse(&cc3, None).unwrap().format, Format::RomCc3);
}

#[test]
fn rom_checks_its_crcs_and_header() {
    let w = synth::decles(256, 1);
    let img = synth::rom(
        rom::MAGIC,
        &[(0x50, &w)],
        &[0x11; 16],
        &synth::fine_open(),
        &[],
    );
    let mut bad = img.clone();
    bad[10] ^= 1;
    assert!(matches!(rom::parse(&bad), Err(Error::Checksum { .. })));
    let mut bad = img.clone();
    let n = bad.len();
    bad[n - 5] ^= 1;
    assert!(matches!(rom::parse(&bad), Err(Error::Checksum { .. })));
    assert!(matches!(rom::parse(&img[..100]), Err(Error::Truncated(_))));
    let mut bad = img.clone();
    bad[2] = 0;
    assert!(matches!(rom::parse(&bad), Err(Error::BadHeader(_))));
}

#[test]
fn rom_tag_with_bad_crc_is_a_note() {
    let w = synth::decles(256, 1);
    let mut img = synth::rom(
        rom::MAGIC,
        &[(0x50, &w)],
        &[0x11; 16],
        &synth::fine_open(),
        &[(0x01, b"x")],
    );
    let n = img.len();
    img[n - 2] ^= 1;
    let r = rom::parse(&img).unwrap();
    assert!(!r.tags[0].crc_ok);
    assert!(r.notes.iter().any(|n| n.contains("CRC-16")));
}

fn identity_tables() -> ([u16; 256], [u8; 256], [u16; 256]) {
    let mut mmap = [0u16; 256];
    for (i, m) in mmap.iter_mut().enumerate() {
        *m = i as u16;
    }
    let mut perm = [0u8; 256];
    for p in &mut perm[0x50..0x70] {
        *p = READ;
    }
    (mmap, perm, [0u16; 256])
}

fn luigi_image(flags: u128, extra: &[Vec<u8>]) -> Vec<u8> {
    let (m, p, f) = identity_tables();
    let mut img = synth::luigi_header(flags, 0x1122_3344_5566_7788);
    img.extend(synth::luigi_block(1, &synth::luigi_tables(&m, &p, &f)));
    for b in extra {
        img.extend_from_slice(b);
    }
    img.push(0xFF);
    img
}

#[test]
fn luigi_reads_tables_hunks_flags_and_meta() {
    let w = synth::decles(0x2000, 7);
    let flags: u128 = 0b11 | 0b10 << 2 | 1 << 16 | 5 << 22 | 1 << 32;
    let mut meta = vec![0u8, 4];
    meta.extend_from_slice(b"Demo");
    let img = luigi_image(
        flags,
        &[
            synth::luigi_block(2, &synth::luigi_hunk16(0x5000, &w)),
            synth::luigi_block(3, &meta),
        ],
    );
    let c = Cartridge::parse(&img, None).unwrap();
    assert_eq!(c.format, Format::Luigi);
    assert_eq!(c.title.as_deref(), Some("Demo"));
    assert_eq!(c.features.voice, Compat::Requires);
    assert_eq!(c.features.ecs, Compat::Enhanced);
    assert_eq!(c.features.jlp_accel, 1);
    assert_eq!(c.features.jlp_flash, 5);
    assert!(c.features.lto_mapper);
    assert_eq!(c.hunks, vec![(0x5000, 0x2000)]);
    assert_eq!(c.layout.read(0x6FFF), Some(w[0x1FFF]));
    let l = luigi::parse(&img).unwrap();
    assert_eq!(l.uid, Some(0x1122_3344_5566_7788));
}

#[test]
fn luigi_hunk_decodes_the_spec_example() {
    let enc: &[u8] = &[
        0x46, 0x92, 0x40, 0x00, 0x40, 0x40, 0x60, 0x01, 0xB8, 0x5F, 0x7A, 0x41, 0x80, 0x40, 0xFF,
        0x7F,
    ];
    let mut p = vec![0, 0x50, 0];
    p.extend_from_slice(enc);
    let (addr, w) = luigi::hunk(&p).unwrap();
    assert_eq!(addr, 0x5000);
    assert_eq!(
        w,
        vec![
            0x240, 0x100, 0x040, 0x240, 0x101, 0x2B8, 0x7A5F, 0x240, 0x7FFF
        ]
    );
    let mut p8 = vec![0, 0, 0, 0x03, b'h', b'i'];
    p8.extend_from_slice(&0x1234u16.to_le_bytes());
    assert_eq!(luigi::hunk(&p8).unwrap().1, vec![0x68, 0x69, 0x1234]);
    assert_eq!(
        luigi::hunk(&[0, 0, 0, 0xFE]).unwrap_err(),
        Error::ReservedHunk(0xFE)
    );
}

#[test]
fn luigi_refuses_encrypted_and_bad_checksums() {
    let img = luigi_image(0, &[synth::luigi_block(0, &[0; 16])]);
    assert_eq!(Cartridge::parse(&img, None).unwrap_err(), Error::Encrypted);
    let mut bad = luigi_image(0, &[]);
    bad[5] ^= 1;
    assert!(matches!(luigi::parse(&bad), Err(Error::Checksum { .. })));
    let mut bad = luigi_image(0, &[]);
    bad[40 + 100] ^= 1;
    assert!(matches!(luigi::parse(&bad), Err(Error::Checksum { .. })));
    let mut bad = luigi_image(0, &[]);
    bad[3] = 9;
    assert_eq!(luigi::parse(&bad).unwrap_err(), Error::UnknownVersion(9));
    let mut no_tables = synth::luigi_header(0, 0);
    no_tables.push(0xFF);
    assert!(matches!(luigi::parse(&no_tables), Err(Error::BadTables(_))));
}
