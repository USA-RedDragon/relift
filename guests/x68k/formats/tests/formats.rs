//! The X68000 media readers against synthetic images.

use relift_x68k_formats::human68k::{Dialect, FatKind, display, unescape};
use relift_x68k_formats::synth::{self, FsSpec, dir, file, human_part};
use relift_x68k_formats::{
    Boot, Container, Error, Floppy, HardDisk, Media, RFile, RomRole, Volume, XFile,
};

fn tree() -> Vec<synth::Node> {
    let mut sjis = b"\x83\x65\x83\x58\x83\x67".to_vec();
    sjis.extend_from_slice(b".TXT");
    vec![
        file("HUMAN.SYS", &[1u8; 3000]),
        file("A_LONG_FILE_NAME.TXT", b"long name data"),
        file("EMPTY.DAT", b""),
        synth::Node::File(sjis, b"kana".to_vec()),
        dir(
            "SUB",
            vec![
                file("INNER.X", &[7u8; 1500]),
                dir("DEEP", vec![file("Z.BIN", b"zz")]),
            ],
        ),
    ]
}

#[test]
fn raw_xdf_geometry_and_sector_view() {
    let raw = synth::numbered_xdf();
    let f = Floppy::parse(&raw).expect("xdf");
    assert_eq!(f.container, Container::Raw);
    assert_eq!(f.media, Some(Media::Hd2));
    let g = f.geometry();
    assert_eq!(
        (g.cylinders, g.heads, g.sectors_per_track, g.sector_size),
        (77, 2, 8, 1024)
    );
    assert_eq!(f.read(0, 0, 1).expect("c0 h0 s1")[0], 0);
    assert_eq!(f.read(0, 1, 1).expect("c0 h1 s1")[0], 8);
    assert_eq!(f.read(1, 0, 3).expect("c1 h0 s3")[0], 18);
    assert!(f.read(0, 0, 9).is_none());
    assert_eq!(f.logical(1231).expect("last")[0], (1231 % 251) as u8);
    assert!(f.logical(1232).is_none());
    assert_eq!(f.linear().expect("linear"), raw);
}

#[test]
fn raw_sizes() {
    assert!(matches!(
        Floppy::parse(&vec![0; 1000]),
        Err(Error::UnknownSize(1000))
    ));
    assert_eq!(Floppy::parse(&[]).unwrap_err(), Error::Empty);
    let blank = vec![0u8; 1_228_800];
    let f = Floppy::parse(&blank).expect("2hc 80 cyl");
    assert_eq!(f.media, Some(Media::Hc2));
    assert_eq!(f.geometry().cylinders, 80);
    let blank = vec![0u8; 1_474_560];
    let f = Floppy::parse(&blank).expect("2hq");
    assert_eq!(f.media, Some(Media::Hq2));
    let blank = vec![0u8; 737_280];
    let f = Floppy::parse(&blank).expect("2dd");
    assert_eq!(f.media, Some(Media::Dd2));
    let blank = vec![0u8; 1_419_264];
    let f = Floppy::parse(&blank).expect("2hde");
    assert_eq!(f.media, Some(Media::Hde2));
}

#[test]
fn dim_matches_the_raw_image() {
    let raw = synth::numbered_xdf();
    let dim = synth::dim_from_xdf(&raw, &[]);
    let f = Floppy::parse(&dim).expect("dim");
    assert_eq!(f.container, Container::Dim);
    assert_eq!(f.dim_type, Some(0));
    assert_eq!(f.media, Some(Media::Hd2));
    assert_eq!(f.linear().expect("linear"), raw);
}

#[test]
fn dim_absent_tracks_are_missing() {
    let raw = synth::numbered_xdf();
    let dim = synth::dim_from_xdf(&raw, &[2, 3]);
    let f = Floppy::parse(&dim).expect("dim");
    assert!(f.read(1, 0, 1).is_none());
    assert!(f.read(1, 1, 1).is_none());
    assert!(f.read(2, 0, 1).is_some());
    assert!(f.linear().is_err());
    assert_eq!(
        Floppy::parse(&dim[..dim.len() - 10]).unwrap_err(),
        Error::Truncated("DIM track data")
    );
}

#[test]
fn dim_2hs_numbers_sectors_from_ten() {
    let mut dim = vec![0u8; 0x100];
    dim[0] = 1;
    dim[0xAB..0xAB + 11].copy_from_slice(b"DIFC HEADER");
    dim[1] = 1;
    dim[2] = 1;
    for t in 0..2u8 {
        for s in 0..9u8 {
            dim.extend(std::iter::repeat_n(t * 16 + s, 1024));
        }
    }
    let f = Floppy::parse(&dim).expect("2hs");
    assert_eq!(f.media, Some(Media::Hs2));
    assert_eq!(f.read(0, 0, 1).expect("first sector of track 0")[0], 0);
    assert_eq!(f.read(0, 0, 11).expect("second sector")[0], 1);
    assert_eq!(f.read(0, 1, 1).expect("head 1 first")[0], 16);
    assert_eq!(f.read(0, 1, 11).expect("head 1 second")[0], 17);
    assert!(f.read(0, 1, 10).is_none());
}

#[test]
fn dim_types_and_errors() {
    let mut dim = vec![0u8; 0x100];
    dim[0xAB..0xAB + 11].copy_from_slice(b"DIFC HEADER");
    dim[0] = 2;
    dim[1] = 1;
    dim.extend(vec![5u8; 15 * 512]);
    let f = Floppy::parse(&dim).expect("2hc");
    assert_eq!(f.media, Some(Media::Hc2));
    assert_eq!(f.sectors().len(), 15);
    dim[0] = 9;
    dim.extend(vec![0u8; 3 * 512]);
    assert_eq!(Floppy::parse(&dim).expect("2hq").media, Some(Media::Hq2));
    dim[0] = 5;
    assert!(matches!(Floppy::parse(&dim), Err(Error::Unsupported(_))));
    let mut none = vec![0u8; 0x100];
    none[0xAB..0xAB + 11].copy_from_slice(b"DIFC HEADER");
    assert!(matches!(Floppy::parse(&none), Err(Error::Malformed(_))));
}

#[test]
fn d88_matches_the_raw_image() {
    let raw = synth::numbered_xdf();
    let d88 = synth::d88_from_xdf(&raw, "TEST DISK");
    let f = Floppy::parse(&d88).expect("d88");
    assert_eq!(f.container, Container::D88);
    assert_eq!(f.label, b"TEST DISK");
    assert!(!f.write_protect);
    assert_eq!(f.media, Some(Media::Hd2));
    assert_eq!(f.geometry().cylinders, 77);
    assert_eq!(f.linear().expect("linear"), raw);
    assert!(matches!(
        Floppy::parse(&d88[..d88.len() - 1]),
        Err(Error::UnknownSize(_))
    ));
}

#[test]
fn d88_logical_sectors_keep_a_hole_for_a_missing_id() {
    let raw = synth::numbered_xdf();
    let mut d88 = synth::d88_from_xdf(&raw, "SPARSE");
    let second_track = (0x2B0 + 9 * (16 + 1024)) as u32;
    d88[0x24..0x28].copy_from_slice(&second_track.to_le_bytes());
    let hdr = second_track as usize;
    d88[hdr + 4..hdr + 6].copy_from_slice(&7u16.to_le_bytes());
    let f = Floppy::parse(&d88).expect("d88");
    assert!(f.logical(8).is_none());
    assert_eq!(f.logical(9).expect("the next LBA does not move")[0], 9);
}

#[test]
fn d88_truncated_sector_is_an_error() {
    let raw = synth::numbered_xdf();
    let mut d88 = synth::d88_from_xdf(&raw, "T");
    let n = d88.len();
    let last = n - 1024 - 16;
    d88[last + 14..last + 16].copy_from_slice(&4000u16.to_le_bytes());
    assert!(matches!(Floppy::parse(&d88), Err(Error::Truncated(_))));
}

#[test]
fn human68k_floppy_tree() {
    let raw = synth::xdf(&tree());
    let f = Floppy::parse(&raw).expect("xdf");
    let lin = f.linear().expect("linear");
    let v = Volume::mount(&lin, false).expect("mount");
    assert_eq!(v.bpb.dialect, Dialect::Human68k);
    assert_eq!(v.fat_kind, FatKind::Fat12);
    assert_eq!(v.bpb.bytes_per_sector, 1024);
    assert_eq!(v.bpb.root_entries, 192);
    assert_eq!(v.bpb.total_sectors, 1232);
    let names: Vec<String> = v
        .list("/")
        .expect("root")
        .iter()
        .map(|e| e.display_name())
        .collect();
    assert_eq!(
        names,
        [
            "HUMAN.SYS",
            "A_LONG_FILE_NAME.TXT",
            "EMPTY.DAT",
            "\\x83e\\x83X\\x83g.TXT",
            "SUB"
        ]
    );
    assert_eq!(v.read("HUMAN.SYS").expect("file"), vec![1u8; 3000]);
    assert_eq!(
        v.read("a_long_file_name.txt").expect("long"),
        b"long name data"
    );
    assert_eq!(v.read("EMPTY.DAT").expect("empty"), b"");
    assert_eq!(v.read("\\x83e\\x83X\\x83g.TXT").expect("sjis"), b"kana");
    assert_eq!(v.read("SUB/INNER.X").expect("sub"), vec![7u8; 1500]);
    assert_eq!(v.read("\\SUB\\DEEP\\Z.BIN").expect("deep"), b"zz");
    let sub: Vec<String> = v
        .list("SUB")
        .expect("sub")
        .iter()
        .map(|e| e.display_name())
        .collect();
    assert_eq!(sub, ["INNER.X", "DEEP"]);
    let e = v.find("HUMAN.SYS").expect("entry");
    assert_eq!(e.size, 3000);
    assert_eq!(e.ymd(), (2026, 12, 25));
    assert_eq!(e.hms(), (12, 30, 30));
}

#[test]
fn human68k_path_errors() {
    let raw = synth::xdf(&tree());
    let v = Volume::mount(&raw, false).expect("mount");
    assert!(matches!(v.read("NOPE.TXT"), Err(Error::NotFound(_))));
    assert!(matches!(v.read("SUB"), Err(Error::IsADirectory(_))));
    assert!(matches!(
        v.read("HUMAN.SYS/X"),
        Err(Error::NotADirectory(_))
    ));
    assert!(matches!(v.list("NOPE"), Err(Error::NotFound(_))));
    assert!(matches!(v.read("\\xZZ"), Err(Error::NotFound(_))));
}

#[test]
fn human68k_plain_dialect() {
    let mut spec = FsSpec::floppy();
    spec.big = false;
    let raw = synth::human68k(&spec, &tree());
    let v = Volume::mount(&raw, false).expect("mount");
    assert_eq!(v.bpb.dialect, Dialect::Plain);
    assert_eq!(v.read("SUB/DEEP/Z.BIN").expect("deep"), b"zz");
    assert_eq!(v.find("HUMAN.SYS").expect("e").ymd(), (2026, 12, 25));
}

#[test]
fn human68k_default_2hd_without_bpb() {
    let mut spec = FsSpec::floppy();
    spec.no_bpb = true;
    let raw = synth::human68k(&spec, &tree());
    assert!(Volume::mount(&raw, false).is_err());
    let v = Volume::mount(&raw, true).expect("default layout");
    assert_eq!(v.bpb.dialect, Dialect::Default2hd);
    assert_eq!(v.read("SUB/INNER.X").expect("sub"), vec![7u8; 1500]);
}

#[test]
fn human68k_label() {
    let mut spec = FsSpec::floppy();
    spec.label = b"MYDISK".to_vec();
    let raw = synth::human68k(&spec, &tree());
    let v = Volume::mount(&raw, false).expect("mount");
    assert_eq!(v.label().expect("root"), Some(b"MYDISK".to_vec()));
}

#[test]
fn broken_chain_is_reported() {
    let mut raw = synth::xdf(&[file("BIG.BIN", &[9u8; 4000])]);
    let fat = 1024;
    raw[fat + 3 + 3..fat + 3 + 5].fill(0);
    let v = Volume::mount(&raw, false).expect("mount");
    assert!(v.read("BIG.BIN").is_err());
}

#[test]
fn hds_partitions_and_fat16() {
    let fs = synth::human68k(&FsSpec::hard(), &tree());
    let hds = synth::hds(&[human_part(fs.clone())]);
    let d = HardDisk::parse(&hds).expect("hds");
    assert_eq!(d.kind.name(), "hds");
    assert_eq!(d.sector_size, 512);
    assert_eq!(d.partitions.len(), 1);
    let p = d.first_human68k().expect("human68k");
    assert_eq!((p.start, p.records, p.status), (32, 8192, 2));
    assert_eq!(d.description, b"synthetic SxSI HDD");
    let bytes = d.partition_bytes(p).expect("bytes");
    assert_eq!(bytes, &fs[..]);
    let v = Volume::mount(bytes, false).expect("mount");
    assert_eq!(v.fat_kind, FatKind::Fat16);
    assert_eq!(v.bpb.root_entries, 1024);
    assert_eq!(v.read("SUB/DEEP/Z.BIN").expect("deep"), b"zz");
    assert_eq!(v.read("HUMAN.SYS").expect("file"), vec![1u8; 3000]);
}

#[test]
fn hds_two_partitions_and_errors() {
    let a = synth::human68k(&FsSpec::hard(), &[file("A.TXT", b"a")]);
    let b = synth::human68k(&FsSpec::hard(), &[file("B.TXT", b"b")]);
    let hds = synth::hds(&[human_part(a), human_part(b)]);
    let d = HardDisk::parse(&hds).expect("hds");
    assert_eq!(d.partitions.len(), 2);
    let second = &d.partitions[1];
    let v = Volume::mount(d.partition_bytes(second).expect("bytes"), false).expect("mount");
    assert_eq!(v.read("B.TXT").expect("b"), b"b");
    assert!(HardDisk::parse(&hds[..hds.len() - 4096]).is_err());
    let mut no_table = hds.clone();
    no_table[0x800..0x804].copy_from_slice(b"XXXX");
    assert!(matches!(
        HardDisk::parse(&no_table),
        Err(Error::Malformed(_))
    ));
    assert_eq!(HardDisk::parse(&[]).unwrap_err(), Error::Empty);
}

#[test]
fn hdf_is_raw_sasi() {
    let img = synth::hdf(100);
    let d = HardDisk::parse(&img).expect("hdf");
    assert_eq!(d.kind.name(), "hdf");
    assert_eq!((d.sector_size, d.sectors), (256, 100));
    assert!(d.partitions.is_empty());
    assert!(HardDisk::parse(&[0u8; 300]).is_err());
}

fn text() -> Vec<u8> {
    let mut t = vec![0x4E, 0x71, 0x4E, 0x71];
    t.extend_from_slice(&0x0000_0100u32.to_be_bytes());
    t.extend_from_slice(&[0; 8]);
    t.extend_from_slice(&0x0000_0200u32.to_be_bytes());
    t
}

#[test]
fn hu_short_relocations() {
    let x = synth::hu(&text(), &[0xAA; 4], 16, &[4, 16], 0, b"sym");
    let f = XFile::parse(&x).expect("parse");
    assert_eq!(f.header.text, 20);
    assert_eq!(f.header.data, 4);
    assert_eq!(f.header.bss, 16);
    assert_eq!(f.header.symbols, 3);
    assert_eq!(f.trailing, 0);
    assert_eq!(f.fixups().expect("fixups"), [4, 16]);
    let l = f.load(0x0001_0000).expect("load");
    assert_eq!(&l.image[4..8], &0x0001_0100u32.to_be_bytes());
    assert_eq!(&l.image[16..20], &0x0001_0200u32.to_be_bytes());
    assert_eq!(&l.image[20..], &[0xAA; 4]);
    assert_eq!(l.entry, 0x0001_0000);
    assert_eq!(l.bss, (0x0001_0018, 0x0001_0028));
}

#[test]
fn hu_long_relocations() {
    let mut big = vec![0u8; 0x2_0000];
    big[0x1_8000..0x1_8004].copy_from_slice(&0x10u32.to_be_bytes());
    let x = synth::hu(&big, &[], 0, &[0x1_8000], 0, &[]);
    let f = XFile::parse(&x).expect("parse");
    assert_eq!(f.reloc.len(), 6);
    assert_eq!(&f.reloc[..2], &1u16.to_be_bytes());
    assert_eq!(f.fixups().expect("fixups"), [0x1_8000]);
    let l = f.load(0x4000).expect("load");
    assert_eq!(&l.image[0x1_8000..0x1_8004], &0x4010u32.to_be_bytes());
}

#[test]
fn hu_loads_below_its_linked_base() {
    let mut linked = text();
    linked[4..8].copy_from_slice(&0x8200u32.to_be_bytes());
    let mut x = synth::hu(&linked, &[], 4, &[4], 0x8002, &[]);
    x[4..8].copy_from_slice(&0x8000u32.to_be_bytes());
    let f = XFile::parse(&x).expect("linked entry is two bytes into text");
    let l = f.load(0x4000).expect("load below the linked base");
    assert_eq!(&l.image[4..8], &0x4200u32.to_be_bytes());
    assert_eq!(l.entry, 0x4002);
    assert_eq!(l.bss, (0x4014, 0x4018));
}

#[test]
fn hu_first_relocation_can_address_offset_zero() {
    let x = synth::hu_raw_reloc(&[0; 8], &[0, 0, 0, 4]);
    let f = XFile::parse(&x).expect("parse");
    assert_eq!(f.fixups().expect("offset zero fixup"), [0, 4]);
    assert_eq!(
        f.load(0x1000).expect("load").image,
        [0, 0, 0x10, 0].repeat(2)
    );
}

#[test]
fn hu_odd_distance_tags_a_word_without_advancing_an_extra_byte() {
    let t = [0, 0, 0, 0x10, 0xAA, 0xBB, 0, 0x20, 0, 0x30];
    let x = synth::hu_raw_reloc(&t, &[0, 3, 0, 5, 0, 2]);
    let f = XFile::parse(&x).expect("parse");
    assert!(
        matches!(f.fixups(), Err(Error::BadRelocation(_))),
        "the last long does not fit"
    );
    let mut t = t.to_vec();
    t.extend_from_slice(&[0, 0x40]);
    let x = synth::hu_raw_reloc(&t, &[0, 3, 0, 5, 0, 2]);
    let f = XFile::parse(&x).expect("parse");
    assert_eq!(f.fixups().expect("fixups"), [2, 6, 8]);
    assert_eq!(
        f.load(0x1000).expect("load").image,
        [
            0, 0, 0x10, 0x10, 0xAA, 0xBB, 0x10, 0x20, 0, 0x30, 0x10, 0x40
        ]
    );
    assert!(f.load(0x1_0000).is_err(), "a relocated word must fit");
}

#[test]
fn hu_long_distance_can_tag_a_final_word() {
    let mut t = vec![0; 0x10002];
    t[0x10000..].copy_from_slice(&0x10u16.to_be_bytes());
    let x = synth::hu_raw_reloc(&t, &[0, 1, 0, 1, 0, 1]);
    let f = XFile::parse(&x).expect("parse");
    assert_eq!(f.fixups().expect("fixups"), [0x10000]);
    assert_eq!(
        &f.load(0x4000).expect("load").image[0x10000..],
        &[0x40, 0x10]
    );
}

#[test]
fn hu_rejects_bad_streams() {
    let t = text();
    let cases: [(&[u8], &str); 5] = [
        (&[0x00, 0x01, 0x00, 0x00, 0x00, 0x01], "zero movement"),
        (&[0x00, 0x40], "outside"),
        (&[0x00], "inside a word"),
        (&[0x00, 0x01, 0x00, 0x00], "inside a long"),
        (&[0x00, 0x02, 0x00, 0x00], "repeated zero distance"),
    ];
    for (reloc, why) in cases {
        let x = synth::hu_raw_reloc(&t, reloc);
        let f = XFile::parse(&x).expect("header is fine");
        let e = f.fixups().expect_err(why);
        assert!(matches!(e, Error::BadRelocation(_)), "{why}: {e}");
        assert!(f.load(0).is_err());
    }
}

#[test]
fn hu_rejects_bad_headers() {
    assert_eq!(XFile::parse(&[]).unwrap_err(), Error::Empty);
    assert!(matches!(XFile::parse(&[0; 10]), Err(Error::Truncated(_))));
    let mut x = synth::hu(&text(), &[], 0, &[], 0, &[]);
    x[0] = b'X';
    assert!(matches!(XFile::parse(&x), Err(Error::Malformed(_))));
    let x = synth::hu(&text(), &[], 0, &[], 3, &[]);
    assert!(matches!(XFile::parse(&x), Err(Error::Malformed(_))));
    let x = synth::hu(&text(), &[], 0, &[], 20, &[]);
    assert!(matches!(XFile::parse(&x), Err(Error::Malformed(_))));
    let x = synth::hu(&text(), &[], 0, &[], 0, &[]);
    assert!(matches!(
        XFile::parse(&x[..x.len() - 1]),
        Err(Error::Truncated(_))
    ));
}

#[test]
fn hu_from_a_volume_and_r_and_z() {
    let x = synth::hu(&text(), &[], 4, &[4], 0, &[]);
    let raw = synth::xdf(&[file("RUN.X", &x)]);
    let v = Volume::mount(&raw, false).expect("mount");
    let bytes = v.read("RUN.X").expect("file");
    assert_eq!(bytes, x);
    assert!(XFile::parse(&bytes).is_ok());
    assert_eq!(RFile::parse(b"abc").expect("r").image, b"abc");
    assert_eq!(RFile::parse(b"").unwrap_err(), Error::Empty);
    assert!(matches!(
        relift_x68k_formats::exe::parse_z(&bytes),
        Err(Error::Unsupported(_))
    ));
}

#[test]
fn rom_roles_by_size() {
    assert_eq!(RomRole::identify(128 * 1024), Ok(RomRole::Ipl));
    assert_eq!(RomRole::identify(768 * 1024), Ok(RomRole::Cgrom));
    assert_eq!(RomRole::identify(8 * 1024), Ok(RomRole::Scsi));
    assert_eq!(RomRole::identify(5), Err(Error::UnknownSize(5)));
    assert_eq!(RomRole::Ipl.address(), 0xFE_0000);
    assert_eq!(RomRole::Cgrom.address(), 0xF0_0000);
    assert_eq!(RomRole::Scsi.address(), 0xFC_0000);
}

#[test]
fn boot_record_entry() {
    let raw = synth::xdf(&[]);
    let b = Boot::parse(&raw).expect("boot");
    assert_eq!(b.load_address, 0x2000);
    assert_eq!(b.bytes.len(), 1024);
    assert_eq!(b.branch_target, Some(0x2000 + 2 + 0x3C));
    let mut w = raw.clone();
    w[1] = 0;
    w[2..4].copy_from_slice(&0x0100u16.to_be_bytes());
    assert_eq!(
        Boot::parse(&w).expect("boot").branch_target,
        Some(0x2000 + 2 + 0x100)
    );
    w[0] = 0x4E;
    assert_eq!(Boot::parse(&w).expect("boot").branch_target, None);
    assert!(Boot::parse(&raw[..100]).is_err());
}

#[test]
fn boot_bra_ff_is_a_negative_byte_displacement() {
    let mut boot = [0; 1024];
    boot[..6].copy_from_slice(&[0x60, 0xFF, 0, 0, 0, 8]);
    assert_eq!(
        Boot::parse(&boot).expect("boot").branch_target,
        Some(0x2001)
    );
}

#[test]
fn directory_size_cannot_exceed_volume_data_capacity() {
    let mut raw = synth::xdf(&[file("BIG.BIN", b"one cluster")]);
    let size = 2 * 1024 * 1024;
    raw[5 * 1024 + 28..5 * 1024 + 32].copy_from_slice(&u32::try_from(size).unwrap().to_le_bytes());
    let v = Volume::mount(&raw, false).expect("mount");
    assert!(
        matches!(v.read("BIG.BIN"), Err(Error::BadChain(reason)) if reason.contains("volume data capacity"))
    );
}

#[test]
fn name_escapes_round_trip() {
    let raw = [b'A', 0x83, 0x65, b'\\', b'.', b'X'];
    let shown = display(&raw);
    assert_eq!(shown, "A\\x83e\\x5c.X");
    assert_eq!(unescape(&shown).expect("unescape"), raw);
}
