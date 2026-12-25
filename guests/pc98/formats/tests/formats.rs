//! The PC-98 formats over synthetic images.

use relift_diskimg::{FloppyGeometry, Image};
use relift_pc98_formats::boot::{BootSector, Bpb};
use relift_pc98_formats::exe::{Com, MzHeader, Program};
use relift_pc98_formats::fat::{Fat, FatKind, known_bpb};
use relift_pc98_formats::font::{self, FontLayout};
use relift_pc98_formats::partition::PartitionTable;
use relift_pc98_formats::source::BytesSource;
use relift_pc98_formats::synth::{self, Item, Layout};
use relift_pc98_formats::{Disk, Error};

fn items() -> Vec<Item<'static>> {
    vec![
        Item::Label("SYNTHVOL"),
        Item::File("/HELLO.TXT", b"hello, synthetic world"),
        Item::File("/EMPTY.DAT", b""),
        Item::Dir("/SUB"),
        Item::File("/SUB/DEEP.BIN", &[0xAB; 3000]),
        Item::Dir("/SUB/INNER"),
        Item::File("/SUB/INNER/X.COM", b"\xC3"),
    ]
}

fn open<'a>(src: &'a BytesSource<'a>, fallback: Option<Bpb>) -> Fat<'a> {
    Fat::open(src, 0, fallback).expect("volume opens")
}

#[test]
fn fat12_1024_lists_and_reads() {
    let l = Layout::fat12_1024();
    let vol = synth::volume(&l, &items());
    let src = BytesSource::new(&vol, 1024);
    let fat = open(&src, None);
    assert_eq!(fat.kind(), FatKind::Fat12);
    assert!(!fat.used_fallback());
    assert_eq!(fat.volume_label().unwrap().as_deref(), Some("SYNTHVOL"));
    let names: Vec<String> = fat
        .root()
        .unwrap()
        .iter()
        .map(|e| e.display_name())
        .collect();
    assert_eq!(names, ["HELLO.TXT", "EMPTY.DAT", "SUB"]);
    assert_eq!(
        fat.read_file("/hello.txt").unwrap(),
        b"hello, synthetic world"
    );
    assert_eq!(fat.read_file("EMPTY.DAT").unwrap(), b"");
    assert_eq!(fat.read_file("/SUB/DEEP.BIN").unwrap(), vec![0xAB; 3000]);
    assert_eq!(fat.read_file("\\SUB\\INNER\\X.COM").unwrap(), b"\xC3");
    let sub = fat.read_dir("/SUB").unwrap();
    assert!(sub[0].is_dot() && sub[1].is_dot());
    assert_eq!(sub.len(), 4);
    let walked: Vec<String> = fat.walk().unwrap().into_iter().map(|(p, _)| p).collect();
    assert_eq!(
        walked,
        [
            "/HELLO.TXT",
            "/EMPTY.DAT",
            "/SUB",
            "/SUB/DEEP.BIN",
            "/SUB/INNER",
            "/SUB/INNER/X.COM"
        ]
    );
    let e = fat.stat("/SUB/DEEP.BIN").unwrap().unwrap();
    assert_eq!(e.size, 3000);
    assert_eq!(e.ymd(), Some((2026, 6, 15)));
    assert_eq!(e.hms(), (10, 30, 10));
}

#[test]
fn every_logical_sector_size_reads() {
    for l in [
        Layout::fat12_256(),
        Layout::fat12_512(),
        Layout::fat12_1024(),
        Layout::fat16_2048(),
    ] {
        let vol = synth::volume(&l, &items());
        let src = BytesSource::new(&vol, usize::from(l.bytes_per_sector));
        let fat = open(&src, None);
        assert_eq!(fat.kind(), l.kind());
        assert_eq!(fat.bpb().bytes_per_sector, l.bytes_per_sector);
        assert_eq!(
            fat.read_file("/SUB/DEEP.BIN").unwrap(),
            vec![0xAB; 3000],
            "{l:?}"
        );
    }
    assert_eq!(Layout::fat16_2048().kind(), FatKind::Fat16);
}

#[test]
fn errors_for_paths() {
    let vol = synth::volume(&Layout::fat12_1024(), &items());
    let src = BytesSource::new(&vol, 1024);
    let fat = open(&src, None);
    assert!(matches!(
        fat.read_file("/NOPE.TXT"),
        Err(Error::NotFound(_))
    ));
    assert!(matches!(
        fat.read_file("/SUB"),
        Err(Error::WrongKind { .. })
    ));
    assert!(matches!(
        fat.read_dir("/HELLO.TXT"),
        Err(Error::WrongKind { .. })
    ));
    assert!(matches!(
        fat.read_file("/HELLO.TXT/X"),
        Err(Error::WrongKind { .. })
    ));
    assert!(matches!(
        fat.read_file("/TOOLONGNAME9.TXT"),
        Err(Error::BadPath(_))
    ));
    assert!(matches!(fat.read_file("/A.B.C"), Err(Error::BadPath(_))));
    assert!(matches!(fat.read_file("/"), Err(Error::WrongKind { .. })));
}

fn set_entry(vol: &mut [u8], l: &Layout, cluster: u32, value: u16) {
    let at = l.fat_entry_offset(cluster);
    match l.kind() {
        FatKind::Fat16 => vol[at..at + 2].copy_from_slice(&value.to_le_bytes()),
        FatKind::Fat12 => {
            let w = u16::from_le_bytes([vol[at], vol[at + 1]]);
            let w = if cluster & 1 == 1 {
                (w & 0xF) | (value << 4)
            } else {
                (w & 0xF000) | value
            };
            vol[at..at + 2].copy_from_slice(&w.to_le_bytes());
        }
    }
}

#[test]
fn chain_loop_range_free_and_bad_are_errors() {
    let l = Layout::fat12_1024();
    let items = [Item::File("/BIG.BIN", &[7u8; 3000])];
    let good = synth::volume(&l, &items);
    let src = BytesSource::new(&good, 1024);
    assert_eq!(open(&src, None).chain(2).unwrap(), [2, 3, 4]);

    let mut v = good.clone();
    set_entry(&mut v, &l, 4, 2);
    let src = BytesSource::new(&v, 1024);
    let fat = open(&src, None);
    assert_eq!(fat.chain(2), Err(Error::ChainLoop { cluster: 2 }));
    assert!(matches!(
        fat.read_file("/BIG.BIN"),
        Err(Error::ChainLoop { .. })
    ));

    let mut v = good.clone();
    set_entry(&mut v, &l, 3, 0x0FF0);
    let src = BytesSource::new(&v, 1024);
    assert_eq!(
        open(&src, None).chain(2),
        Err(Error::ChainOutOfRange { cluster: 0xFF0 })
    );

    let mut v = good.clone();
    set_entry(&mut v, &l, 3, 1);
    let src = BytesSource::new(&v, 1024);
    assert_eq!(
        open(&src, None).chain(2),
        Err(Error::ChainOutOfRange { cluster: 1 })
    );

    let mut v = good.clone();
    set_entry(&mut v, &l, 3, 0);
    let src = BytesSource::new(&v, 1024);
    assert_eq!(
        open(&src, None).chain(2),
        Err(Error::ChainFree { cluster: 3 })
    );

    let mut v = good.clone();
    set_entry(&mut v, &l, 3, 0xFF7);
    let src = BytesSource::new(&v, 1024);
    assert_eq!(
        open(&src, None).chain(2),
        Err(Error::ChainBad { cluster: 3 })
    );

    let mut v = good.clone();
    set_entry(&mut v, &l, 3, 0xFFF);
    let src = BytesSource::new(&v, 1024);
    let fat = open(&src, None);
    assert!(matches!(
        fat.read_file("/BIG.BIN"),
        Err(Error::ChainShort { size: 3000, .. })
    ));
    assert_eq!(fat.chain(0), Err(Error::ChainOutOfRange { cluster: 0 }));
}

#[test]
fn fat16_chain_checks() {
    let l = Layout::fat16_2048();
    let items = [Item::File("/BIG.BIN", &vec![5u8; 5000])];
    let mut v = synth::volume(&l, &items);
    set_entry(&mut v, &l, 4, 3);
    let src = BytesSource::new(&v, 2048);
    let fat = open(&src, None);
    assert_eq!(fat.kind(), FatKind::Fat16);
    assert_eq!(fat.chain(2), Err(Error::ChainLoop { cluster: 3 }));
    let mut v = synth::volume(&l, &items);
    set_entry(&mut v, &l, 3, 0xFFF7);
    let src = BytesSource::new(&v, 2048);
    assert_eq!(
        open(&src, None).chain(2),
        Err(Error::ChainBad { cluster: 3 })
    );
}

#[test]
fn directory_loop_is_visited_once() {
    let l = Layout::fat12_1024();
    let mut v = synth::volume(&l, &[Item::Dir("/A"), Item::Dir("/A/B")]);
    let dir_b = (l.data_sector() as usize + 1) * 1024;
    let mut e = [0u8; 32];
    e[..11].copy_from_slice(b"BACK       ");
    e[11] = 0x10;
    e[26..28].copy_from_slice(&2u16.to_le_bytes());
    v[dir_b + 64..dir_b + 96].copy_from_slice(&e);
    let src = BytesSource::new(&v, 1024);
    let fat = open(&src, None);
    let walked = fat.walk().unwrap();
    assert_eq!(walked.len(), 3);
}

#[test]
fn no_bpb_uses_known_geometry() {
    let vol = synth::floppy_2hd_hdm(&items());
    assert_eq!(
        Bpb::parse(&vol).unwrap_err(),
        Error::BadBpb("bytes per sector is not 256, 512, 1024 or 2048")
    );
    let g = FloppyGeometry {
        cylinders: 77,
        heads: 2,
        sectors_per_track: 8,
        sector_size: 1024,
    };
    let bpb = known_bpb(&g).unwrap();
    let src = BytesSource::new(&vol, 1024);
    assert!(Fat::open(&src, 0, None).is_err());
    let fat = open(&src, Some(bpb));
    assert!(fat.used_fallback());
    assert_eq!(fat.bpb().media, 0xFE);
    assert_eq!(fat.read_file("/SUB/DEEP.BIN").unwrap(), vec![0xAB; 3000]);
    assert!(known_bpb(&FloppyGeometry { cylinders: 40, ..g }).is_none());
}

#[test]
fn media_byte_comes_from_the_fat_on_the_fallback() {
    let mut vol = synth::floppy_2hd_hdm(&items());
    vol[1024] = 0xF8;
    let g = FloppyGeometry {
        cylinders: 77,
        heads: 2,
        sectors_per_track: 8,
        sector_size: 1024,
    };
    let src = BytesSource::new(&vol, 1024);
    assert_eq!(open(&src, known_bpb(&g)).bpb().media, 0xF8);
    vol[1024] = 0x00;
    let src = BytesSource::new(&vol, 1024);
    assert!(matches!(
        Fat::open(&src, 0, known_bpb(&g)),
        Err(Error::BadBpb(_))
    ));
}

#[test]
fn bpb_checks() {
    let l = Layout::fat12_1024();
    let vol = synth::volume(&l, &[]);
    let boot = &vol[..1024];
    assert!(Bpb::parse(boot).is_ok());
    for (at, v) in [
        (0x0Cu8, 3u8),
        (0x0D, 0),
        (0x0D, 3),
        (0x10, 0),
        (0x15, 0x10),
        (0x11, 0),
    ] {
        let mut b = boot.to_vec();
        match at {
            0x0C => b[0x0B..0x0D].copy_from_slice(&u16::from(v).to_le_bytes()),
            0x11 => b[0x11..0x13].copy_from_slice(&[0, 0]),
            _ => b[usize::from(at)] = v,
        }
        assert!(Bpb::parse(&b).is_err(), "{at:#x} {v}");
    }
    assert_eq!(
        Bpb::parse(&boot[..10]),
        Err(Error::Truncated { what: "BPB" })
    );
    let b = BootSector::parse(boot).unwrap();
    assert!(b.signature_55aa && !b.ipl1 && b.bpb.is_some());
    assert_eq!(b.oem, "SYNTH   ");
    let nec = synth::floppy_2hd_hdm(&[]);
    let b = BootSector::parse(&nec[..1024]).unwrap();
    assert!(b.ipl1 && b.bpb.is_none());
}

#[test]
fn volume_larger_than_disk_is_rejected() {
    let vol = synth::volume(&Layout::fat12_1024(), &[]);
    let src = BytesSource::new(&vol[..100 * 1024], 1024);
    assert!(Fat::open(&src, 0, None).is_err());
    let src = BytesSource::new(&vol[..10], 1024);
    assert!(Fat::open(&src, 0, None).is_err());
}

#[test]
fn partition_table_parses() {
    let raw = synth::hdd_raw(&items());
    let t = PartitionTable::parse(&raw[512..1024]).unwrap();
    assert_eq!(t.partitions.len(), 1);
    let p = &t.partitions[0];
    assert_eq!((p.mid, p.sid), (0xA1, 0x81));
    assert!(p.bootable() && p.active());
    assert_eq!(p.system_id(), 1);
    assert_eq!(p.system(), "DOS FAT12");
    assert_eq!(p.name, "SYNTH");
    assert_eq!(p.start.cylinder, 1);
    assert_eq!(p.end.cylinder, 15);
    let g = synth::hdd_geometry();
    assert_eq!(p.span(&g).unwrap(), (32, 511));
    assert_eq!(PartitionTable::parse(&[0; 512]), Err(Error::NoPartition));
    assert_eq!(
        PartitionTable::parse(&[0; 100]),
        Err(Error::Truncated {
            what: "partition table"
        })
    );
}

#[test]
fn partition_entry_bounds() {
    let g = synth::hdd_geometry();
    let mut raw = vec![0u8; 512];
    raw[..32].copy_from_slice(&synth::partition_entry(0x20, 0x91, 40, 50, "FAR"));
    raw[32..64].copy_from_slice(&synth::partition_entry(0x20, 0x11, 5, 3, "BACK"));
    let t = PartitionTable::parse(&raw).unwrap();
    assert_eq!(t.partitions.len(), 2);
    assert!(!t.partitions[0].bootable() && t.partitions[0].active());
    assert_eq!(t.partitions[0].system(), "DOS FAT16");
    assert!(t.partitions[0].span(&g).is_err());
    assert!(t.partitions[1].span(&g).is_err());
    assert_eq!(t.partitions[1].index, 1);
}

#[test]
fn hdi_disk_end_to_end() {
    let bytes = synth::hdd_hdi(&items());
    let disk = Disk::load(&bytes, Some("hdi")).unwrap();
    assert_eq!(disk.format_name(), "HDI");
    let b = disk.boot_sector().unwrap();
    assert!(b.signature_55aa);
    assert_eq!(b.jump[0], 0xCB);
    let t = disk.partitions().unwrap();
    assert_eq!(t.partitions.len(), 1);
    let src = disk.source().unwrap();
    let fat = disk.open_volume(&src, None).unwrap();
    assert_eq!(
        fat.read_file("/HELLO.TXT").unwrap(),
        b"hello, synthetic world"
    );
    let fat = disk.open_volume(&src, Some(0)).unwrap();
    assert_eq!(fat.bpb().total_sectors, 240);
    assert_eq!(
        disk.open_volume(&src, Some(3)).unwrap_err(),
        Error::NoPartition
    );
}

#[test]
fn floppy_images_end_to_end() {
    let hdm = synth::floppy_2hd_hdm(&items());
    let disk = Disk::load(&hdm, Some("hdm")).unwrap();
    assert!(matches!(disk.image(), Image::Floppy(_)));
    let g = disk.floppy_geometry().unwrap();
    assert_eq!((g.cylinders, g.sector_size), (77, 1024));
    assert_eq!(disk.partitions(), Err(Error::NoPartition));
    let src = disk.source().unwrap();
    let fat = disk.open_volume(&src, None).unwrap();
    assert!(fat.used_fallback());
    assert_eq!(fat.read_file("/SUB/DEEP.BIN").unwrap(), vec![0xAB; 3000]);

    let hdm = synth::floppy_2hd_bpb_hdm(&items());
    let disk = Disk::load(&hdm, Some("hdm")).unwrap();
    let src = disk.source().unwrap();
    assert!(!disk.open_volume(&src, None).unwrap().used_fallback());

    let raw = synth::floppy_2dd_raw(&items());
    let disk = Disk::load(&raw, Some("img")).unwrap();
    let g = disk.floppy_geometry().unwrap();
    assert_eq!(
        (g.cylinders, g.sectors_per_track, g.sector_size),
        (80, 8, 512)
    );
    let src = disk.source().unwrap();
    let fat = disk.open_volume(&src, None).unwrap();
    assert!(fat.used_fallback());
    assert_eq!(fat.bpb().media, 0xFB);
    assert_eq!(
        fat.read_file("/HELLO.TXT").unwrap(),
        b"hello, synthetic world"
    );
}

#[test]
fn garbage_images_do_not_panic() {
    for len in [0usize, 1, 2, 31, 32, 63, 64, 511, 4096] {
        let bytes: Vec<u8> = (0..len).map(|i| (i * 7 + 3) as u8).collect();
        let _ = Disk::load(&bytes, Some("hdi"));
        let _ = Disk::load(&bytes, None);
        let _ = BootSector::parse(&bytes);
        let _ = Bpb::parse(&bytes);
        let _ = PartitionTable::parse(&bytes);
        let _ = Program::parse(&bytes);
        let _ = font::check(&bytes);
        let src = BytesSource::new(&bytes, 512);
        let _ = Fat::open(&src, 0, None);
    }
}

#[test]
fn mz_header_fields() {
    let code = vec![0x90u8; 600];
    let f = synth::mz(
        &code,
        0x0010,
        0x0004,
        0x0020,
        0x0100,
        &[(0x0002, 0x0000), (0x0010, 0x0001)],
    );
    let h = MzHeader::parse(&f).unwrap();
    assert!(!h.zm);
    assert_eq!(h.relocation_count, 2);
    assert_eq!(h.header_paragraphs, 3);
    assert_eq!(h.image_size, 600);
    assert_eq!(h.declared_size as usize, f.len());
    assert_eq!((h.cs, h.ip, h.ss, h.sp), (0x10, 4, 0x20, 0x100));
    assert_eq!(h.entry_offset(), Some(0x104));
    assert_eq!(h.stack_offset(), 0x300);
    assert_eq!(h.image_offset(), 48);
    assert_eq!(h.relocations(&f).unwrap(), [(0, 2), (1, 0x10)]);
    assert_eq!(h.image(&f).unwrap().len(), 600);
    assert_eq!(Program::parse(&f).unwrap(), Program::Mz(h));
}

#[test]
fn mz_exact_page_and_zm() {
    let code = vec![0u8; 512 - 32];
    let mut f = synth::mz(&code, 0, 0, 0, 0, &[]);
    assert_eq!(f.len(), 512);
    assert_eq!(MzHeader::parse(&f).unwrap().last_page_bytes, 0);
    f[0] = b'Z';
    f[1] = b'M';
    assert!(MzHeader::parse(&f).unwrap().zm);
}

#[test]
fn mz_errors() {
    let code = vec![0u8; 100];
    let good = synth::mz(&code, 0, 0, 0, 0, &[(1, 1)]);
    assert!(MzHeader::parse(&good).is_ok());
    assert_eq!(MzHeader::parse(b"XX"), Err(Error::NotMz));
    assert_eq!(MzHeader::parse(b""), Err(Error::NotMz));
    assert!(matches!(
        MzHeader::parse(b"MZ\0\0"),
        Err(Error::Truncated { .. })
    ));
    assert!(matches!(
        MzHeader::parse(&good[..good.len() - 1]),
        Err(Error::Truncated { .. })
    ));
    let mut b = good.clone();
    b[22] = 0x20;
    assert!(matches!(MzHeader::parse(&b), Err(Error::BadHeader(_))));
    let mut b = good.clone();
    b[4] = 0;
    assert!(matches!(MzHeader::parse(&b), Err(Error::BadHeader(_))));
    let mut b = good.clone();
    b[3] = 3;
    assert!(matches!(MzHeader::parse(&b), Err(Error::BadHeader(_))));
    let mut b = good.clone();
    b[8] = 1;
    assert!(matches!(MzHeader::parse(&b), Err(Error::BadHeader(_))));
    let mut b = good.clone();
    b[24] = 0x10;
    assert!(matches!(MzHeader::parse(&b), Err(Error::BadHeader(_))));
    let mut b = good.clone();
    b[24] = 0x1E;
    b[6] = 9;
    assert!(matches!(MzHeader::parse(&b), Err(Error::BadHeader(_))));
}

#[test]
fn com_files() {
    assert_eq!(Com::parse(&[0xC3]).unwrap().entry(), 0x100);
    assert_eq!(
        Program::parse(&[0xC3]).unwrap(),
        Program::Com(Com { size: 1 })
    );
    assert_eq!(Com::parse(&[]), Err(Error::BadCom));
    assert!(Com::parse(&vec![0u8; 0xFF00]).is_ok());
    assert_eq!(Com::parse(&vec![0u8; 0xFF01]), Err(Error::BadCom));
}

#[test]
fn v98_font_layout() {
    let info = font::check(&synth::v98_font(7)).unwrap();
    assert_eq!(info.layout, FontLayout::V98);
    assert_eq!(info.size, 288_768);
    assert_eq!(info.extra, 0);
    let r: Vec<(usize, usize, bool)> = info
        .regions
        .iter()
        .map(|r| (r.offset, r.len, r.populated))
        .collect();
    assert_eq!(
        r,
        [
            (0, 0x800, true),
            (0x800, 0x1000, true),
            (0x1800, 0x45000, true)
        ]
    );
    assert_eq!(info.regions[2].glyphs, 92 * 96);
    let info = font::check(&synth::v98_font(2)).unwrap();
    assert!(!info.regions[0].populated && info.regions[1].populated && !info.regions[2].populated);
    let mut longer = synth::v98_font(7);
    longer.extend_from_slice(&[1, 2, 3]);
    assert_eq!(font::check(&longer).unwrap().extra, 3);
    assert!(matches!(
        font::check(&synth::v98_font(7)[..0x46700]),
        Err(Error::BadFont(_))
    ));
}

#[test]
fn cgrom_font_layout() {
    let info = font::check(&synth::cgrom_font()).unwrap();
    assert_eq!(info.layout, FontLayout::CgRom);
    assert_eq!(info.regions[1].offset, 0x80000);
    assert_eq!(info.regions[2].offset, 0x82000);
    assert!(info.regions.iter().all(|r| r.populated));
}

#[test]
fn bmp_font_layout() {
    let info = font::check(&synth::bmp_font(true, true)).unwrap();
    assert_eq!(info.layout, FontLayout::Bmp);
    let b = info.bitmap.unwrap();
    assert!(b.bottom_up && b.ink_is_zero);
    assert_eq!(b.data_offset, 62);
    assert!(info.regions.iter().all(|r| r.populated));
    let info = font::check(&synth::bmp_font(true, false)).unwrap();
    assert!(info.regions[0].populated && !info.regions[1].populated);
    let info = font::check(&synth::bmp_font(false, false)).unwrap();
    assert!(info.regions.iter().all(|r| !r.populated));
}

#[test]
fn bmp_font_errors() {
    let good = synth::bmp_font(true, true);
    assert!(matches!(font::check(&good[..40]), Err(Error::BadFont(_))));
    assert!(matches!(
        font::check(&good[..good.len() - 1]),
        Err(Error::Truncated { .. })
    ));
    let mut b = good.clone();
    b[18] = 0;
    b[19] = 4;
    assert!(matches!(font::check(&b), Err(Error::BadFont(_))));
    let mut b = good.clone();
    b[28] = 8;
    assert!(matches!(font::check(&b), Err(Error::BadFont(_))));
    let mut b = good.clone();
    b[10] = 0;
    assert!(matches!(font::check(&b), Err(Error::BadFont(_))));
    let mut b = good.clone();
    b[14] = 12;
    assert!(matches!(font::check(&b), Err(Error::BadFont(_))));
    let mut top = good.clone();
    top[22..26].copy_from_slice(&(-2048i32).to_le_bytes());
    let info = font::check(&top).unwrap();
    assert!(!info.bitmap.unwrap().bottom_up);
}

#[test]
fn error_display() {
    assert_eq!(
        Error::ChainLoop { cluster: 5 }.to_string(),
        "cluster chain loops at cluster 5"
    );
    assert!(Error::NotMz.to_string().contains("MZ"));
}
