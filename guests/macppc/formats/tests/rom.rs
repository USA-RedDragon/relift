//! The ROM file readers against synthetic images; no real ROM is used.

use relift_macppc_formats::lzss;
use relift_macppc_formats::newworld::{self, BootInfo, Parcels, PayloadKind};
use relift_macppc_formats::oldworld::{self, OldWorldRom};
use relift_macppc_formats::synth;
use relift_macppc_formats::{Error, Kind};

#[test]
fn an_old_world_rom_is_identified_with_good_checksums() {
    let img = synth::oldworld(oldworld::ROM_SIZE, Some(0x30_0000));
    assert_eq!(Kind::detect(&img), Some(Kind::OldWorldRom));
    let r = OldWorldRom::parse(&img).expect("a ROM");
    assert!(r.size_ok);
    assert_eq!(r.version, 0x077D);
    assert_eq!(r.release, 0x10F2);
    assert_eq!(r.mac68k_size, 0x30_0000);
    assert_eq!(r.checksum_end, 0x30_0000);
    assert_eq!(r.checksum, r.computed_checksum);
    assert_eq!(r.lane_checksums, r.computed_lanes);
    assert!(r.checksum_ok());
    assert_eq!(r.configinfo.len(), 1);
    let ci = &r.configinfo[0];
    assert_eq!(ci.offset, 0x30_0000);
    assert_eq!(ci.rom_image_base_offset, -0x30_0000);
    assert_eq!(ci.rom_image_size, oldworld::ROM_SIZE as u32);
    assert_eq!(ci.mac68k_rom, (0, 0x30_0000));
    assert_eq!(ci.kernel_code, (0x31_0000, 0x8000));
    assert_eq!(ci.emulator_code, (0x32_0000, 0x4000));
    assert_eq!(ci.bootstrap_version, "Boot synthetic");
}

#[test]
fn a_changed_byte_breaks_the_old_world_checksums() {
    let mut img = synth::oldworld(oldworld::ROM_SIZE, Some(0x30_0000));
    img[0x1000] ^= 0xFF;
    let r = OldWorldRom::parse(&img).unwrap();
    assert!(!r.checksum_ok());
    assert!(r.configinfo.is_empty());
    let mut img = synth::oldworld(oldworld::ROM_SIZE, None);
    img[0x3F_0000] ^= 1;
    assert!(OldWorldRom::parse(&img).unwrap().checksum_ok());
}

#[test]
fn an_odd_old_world_image_still_reports() {
    let img = synth::oldworld(0x10_0000, None);
    let r = OldWorldRom::parse(&img).unwrap();
    assert!(!r.size_ok);
    assert!(r.checksum_ok());
    let mut img = synth::oldworld(0x1000, None);
    img[8] = 0x06;
    assert!(matches!(
        OldWorldRom::parse(&img),
        Err(Error::Unsupported(_))
    ));
    assert!(matches!(
        OldWorldRom::parse(&img[..0x20]),
        Err(Error::Truncated(_))
    ));
    assert_eq!(OldWorldRom::parse(&[]), Err(Error::Empty));
}

#[test]
fn the_configinfo_sums_cover_the_whole_image() {
    let img = synth::oldworld(0x2000, Some(0x1000));
    let sums = oldworld::configinfo_sums(&img, 0x1000);
    assert_eq!(&img[0x1000..0x1028], &sums);
    let sum64 = img
        .chunks(8)
        .enumerate()
        .filter(|(i, _)| !(0x200..0x205).contains(i))
        .map(|(_, c)| u64::from_be_bytes(c.try_into().unwrap()))
        .fold(0u64, u64::wrapping_add);
    assert_eq!(&sums[32..], &sum64.to_be_bytes());
}

#[test]
fn lzss_unpacks_literals_and_references() {
    assert_eq!(
        lzss::decompress(&synth::lzss_literals(b"hello"), 64).unwrap(),
        b"hello"
    );
    let packed = [0b0000_0011, b'a', b'b', 0xEE, 0xF3];
    assert_eq!(lzss::decompress(&packed, 64).unwrap(), b"abababab");
    let spaces = [0b0000_0000, 0x00, 0x00];
    assert_eq!(lzss::decompress(&spaces, 64).unwrap(), b"   ");
    assert!(matches!(
        lzss::decompress(&packed, 5),
        Err(Error::Malformed(_))
    ));
    assert_eq!(lzss::decompress(&[0x00, 0x01], 64).unwrap(), b"");
}

fn blob() -> Vec<u8> {
    synth::parcels(&[
        (
            *b"prop",
            0x0000_0009,
            "pci1",
            "pci",
            vec![
                (*b"cstr", 0, false, "name", b"demo\0".to_vec()),
                (
                    *b"ndrv",
                    4,
                    true,
                    "driver,AAPL,MacOS,PowerPC",
                    vec![7u8; 100],
                ),
            ],
        ),
        (
            *b"rom ",
            0,
            "",
            "",
            vec![(
                *b"rom ",
                4,
                true,
                "",
                (0..300u32).map(|i| i as u8).collect(),
            )],
        ),
    ])
}

#[test]
fn the_parcel_chain_decodes() {
    let b = blob();
    let p = Parcels::parse(&b).expect("parcels");
    assert_eq!((p.version, p.header_size), (0x0100_0000, 0x14));
    assert_eq!(p.parcels.len(), 2);
    let first = &p.parcels[0];
    assert_eq!(&first.ostype, b"prop");
    assert_eq!((first.a.as_str(), first.b.as_str()), ("pci1", "pci"));
    assert_eq!(first.flags, 9);
    assert_eq!(first.children.len(), 2);
    let name = &first.children[0];
    assert_eq!(name.name, "name");
    assert!(!name.lzss());
    assert_eq!(name.data(&b).unwrap(), b"demo\0");
    assert_eq!(name.checksum_ok(&b).unwrap(), None);
    let drv = &first.children[1];
    assert!(drv.lzss());
    assert_eq!(drv.unpacked_len, 100);
    assert_eq!(drv.data(&b).unwrap(), vec![7u8; 100]);
    assert_eq!(drv.checksum_ok(&b).unwrap(), Some(true));
    let rom = &p.parcels[1].children[0];
    assert_eq!(rom.data(&b).unwrap().len(), 300);
}

#[test]
fn a_bad_parcel_is_refused() {
    let mut b = blob();
    let p = Parcels::parse(&b).unwrap();
    let drv = p.parcels[0].children[1].clone();
    b[drv.ptr as usize + 1] ^= 1;
    assert_eq!(drv.checksum_ok(&b).unwrap(), Some(false));
    let mut b = blob();
    let n = b.len() as u32;
    b[12..16].copy_from_slice(&n.to_be_bytes());
    assert!(matches!(Parcels::parse(&b), Err(Error::Truncated(_))));
    let mut b = blob();
    let first = u32::from_be_bytes(b[12..16].try_into().unwrap()) as usize;
    b[first..first + 4].copy_from_slice(&(first as u32).to_be_bytes());
    assert!(matches!(Parcels::parse(&b), Err(Error::Malformed(_))));
    assert!(matches!(
        Parcels::parse(b"nope"),
        Err(Error::Unsupported(_))
    ));
    assert_eq!(newworld::crc32(b"123456789"), 0xCBF4_3926);
}

#[test]
fn a_new_world_rom_script_and_payload_decode() {
    let parcels = blob();
    let f = synth::newworld(&parcels, false);
    assert_eq!(Kind::detect(&f), Some(Kind::NewWorldRom));
    let i = BootInfo::parse(&f).expect("bootinfo");
    assert_eq!(i.compatible.as_deref(), Some("MacRISC MacRISC2 MacRISC3"));
    assert_eq!(i.description.as_deref(), Some("Synthetic Mac OS ROM"));
    assert!(i.boot_script.as_deref().unwrap().contains("find-package"));
    assert_eq!(i.badge_icons_len, Some(11));
    let names: Vec<_> = i.constants.iter().map(|c| c.name.as_str()).collect();
    assert_eq!(
        names,
        [
            "elf-offset",
            "elf-size",
            "parcels-offset",
            "parcels-size",
            "info-size"
        ]
    );
    let (eo, es) = i.elf.expect("an ELF range");
    assert!(f[eo..eo + es].starts_with(b"\x7fELF"));
    let (po, ps, kind) = i.payload.expect("a payload");
    assert_eq!(kind, PayloadKind::Parcels);
    assert_eq!(&f[po..po + ps], &parcels[..]);
    assert_eq!(i.constant("info-size"), Some(f.len() as u64));
    assert_eq!(i.script_len, f.iter().position(|&c| c == 4).unwrap() - 1);
}

#[test]
fn an_lzss_new_world_payload_is_named_so() {
    let f = synth::newworld(&synth::lzss_literals(b"a tiny image"), true);
    let i = BootInfo::parse(&f).unwrap();
    let (po, ps, kind) = i.payload.unwrap();
    assert_eq!(kind, PayloadKind::Lzss);
    assert_eq!(
        lzss::decompress(&f[po..po + ps], 64).unwrap(),
        b"a tiny image"
    );
}

#[test]
fn bad_new_world_files_are_refused() {
    assert_eq!(BootInfo::parse(&[]), Err(Error::Empty));
    assert!(matches!(
        BootInfo::parse(b"<CHRP-BOOT> no end"),
        Err(Error::Truncated(_))
    ));
    assert!(matches!(
        BootInfo::parse(b"Joy!"),
        Err(Error::Unsupported(_))
    ));
    let mut f = synth::newworld(&blob(), false);
    let n = f.len();
    f.truncate(n - 8);
    assert!(matches!(BootInfo::parse(&f), Err(Error::Truncated(_))));
}
