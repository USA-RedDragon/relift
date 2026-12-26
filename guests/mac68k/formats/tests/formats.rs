//! The classic Macintosh readers against synthetic inputs.

use relift_mac68k_formats::code::{Entry, Header, JumpTable, Segment};
use relift_mac68k_formats::container::{self, Content};
use relift_mac68k_formats::meta::{BootBlocks, FinderInfo, Size, Stage, Vers};
use relift_mac68k_formats::rom::{self, Family};
use relift_mac68k_formats::rsrc::{EXTENDED_MAGIC, Fork};
use relift_mac68k_formats::synth::{self, File, Res};
use relift_mac68k_formats::{Error, FsKind, Kind, Volume, apm};

fn file(name: &str, data: &[u8], rsrc: &[u8]) -> File {
    File {
        name: name.into(),
        file_type: *b"APPL",
        creator: *b"tst1",
        data: data.to_vec(),
        rsrc: rsrc.to_vec(),
    }
}

fn app_fork() -> Vec<u8> {
    let c0 = synth::code0(0x100, 0x40, &[(4, 1), (12, 1), (4, 2)]);
    let c1 = synth::code_near(0, 2, &[0x4E, 0x75]);
    let c2 = synth::code_near(0, 1, &[0x4E, 0x71, 0x4E, 0x75]);
    synth::resource_fork(&[
        Res::new(b"CODE", 0, &c0),
        Res::new(b"CODE", 1, &c1).named("Main"),
        Res::new(b"CODE", 2, &c2),
        Res::new(
            b"SIZE",
            -1,
            &synth::size_res(0x5880, 384 * 1024, 256 * 1024),
        ),
        Res::new(
            b"vers",
            1,
            &synth::vers(0x01, 0x20, 0x80, 0, 0, "1.2", "Test 1.2"),
        ),
    ])
}

#[test]
fn resource_map_keeps_signed_ids_names_and_attributes() {
    let bytes = synth::resource_fork(&[
        Res::new(b"STR ", -16396, b"\x02hi").named("Greeting"),
        Res::new(b"STR ", 128, b"\x01x").with_attrs(0x70),
        Res::new(b"PICT", 300, b"pict"),
    ]);
    let f = Fork::parse(&bytes).expect("a fork");
    assert_eq!(f.resources.len(), 3);
    assert_eq!(f.types(), vec![(*b"STR ", 2), (*b"PICT", 1)]);
    let s = f.get(b"STR ", -16396).expect("negative id");
    assert_eq!(s.name_str().as_deref(), Some("Greeting"));
    assert_eq!(f.data(s), b"\x02hi");
    let a = f.get(b"STR ", 128).expect("id 128");
    assert!(a.attrs.sys_heap() && a.attrs.purgeable() && a.attrs.locked());
    assert!(!a.attrs.protected() && !a.attrs.preload());
    assert_eq!(a.attrs.names(), vec!["sysHeap", "purgeable", "locked"]);
    assert_eq!(f.find_name(b"STR ", "greeting").map(|r| r.id), Some(-16396));
    assert!(f.get(b"STR ", 129).is_none());
}

#[test]
fn every_attribute_bit_is_decoded() {
    let bytes = synth::resource_fork(&[Res::new(b"TEST", 1, b"").with_attrs(0xFF)]);
    let f = Fork::parse(&bytes).expect("a fork");
    let a = f.resources[0].attrs;
    assert!(a.sys_ref() && a.sys_heap() && a.purgeable() && a.locked());
    assert!(a.protected() && a.preload() && a.changed() && a.compressed());
    assert!(f.resources[0].is_empty());
}

#[test]
fn compressed_resource_header_is_recognised() {
    let mut d = Vec::new();
    d.extend_from_slice(&EXTENDED_MAGIC.to_be_bytes());
    d.extend_from_slice(&18u16.to_be_bytes());
    d.extend_from_slice(&[8, 1]);
    d.extend_from_slice(&1000u32.to_be_bytes());
    d.extend_from_slice(&[0, 0, 0, 0]);
    d.extend_from_slice(&0u16.to_be_bytes());
    d.extend_from_slice(&[0, 0]);
    let bytes = synth::resource_fork(&[Res::new(b"CODE", 5, &d).with_attrs(0x01)]);
    let f = Fork::parse(&bytes).expect("a fork");
    let r = &f.resources[0];
    assert!(r.attrs.compressed());
    let h = f.extended_header(r).expect("an extended header");
    assert_eq!((h.version, h.unpacked_len, h.dcmp_id), (8, 1000, Some(0)));
}

#[test]
fn empty_and_damaged_forks_are_errors() {
    assert_eq!(Fork::parse(&[]).unwrap_err(), Error::Empty);
    assert!(Fork::parse(&[0; 8]).is_err());
    let mut b = synth::resource_fork(&[Res::new(b"TEST", 1, b"abc")]);
    b[8..12].copy_from_slice(&0x7FFF_FFFFu32.to_be_bytes());
    assert!(matches!(Fork::parse(&b), Err(Error::Malformed(_))));
    assert!(
        Fork::parse(&synth::resource_fork(&[]))
            .expect("empty map")
            .resources
            .is_empty()
    );
}

#[test]
fn code0_and_code_segments() {
    let bytes = app_fork();
    let f = Fork::parse(&bytes).expect("a fork");
    let jt = JumpTable::parse(f.data_of(b"CODE", 0).expect("CODE 0")).expect("jump table");
    assert_eq!(
        (jt.above_a5, jt.below_a5, jt.table_size, jt.table_offset),
        (0x100, 0x40, 24, 32)
    );
    assert!(!jt.far);
    assert_eq!(
        jt.entries[0],
        Entry::Unloaded {
            offset: 4,
            segment: 1
        }
    );
    assert_eq!(
        jt.entries[2],
        Entry::Unloaded {
            offset: 4,
            segment: 2
        }
    );
    assert_eq!(jt.segments(), vec![1, 2]);
    let s = Segment::parse(f.data_of(b"CODE", 1).expect("CODE 1")).expect("segment");
    assert_eq!(
        s.header,
        Header::Near {
            first_entry_offset: 0,
            entry_count: 2
        }
    );
    assert_eq!(s.code, &[0x4E, 0x75]);
    assert!(!s.is_far());
}

#[test]
fn loaded_and_far_forms() {
    let mut c0 = synth::code0(0, 0, &[]);
    c0[8..12].copy_from_slice(&16u32.to_be_bytes());
    c0.extend_from_slice(&[0xFF, 0xFF, 0, 0, 0, 0, 0, 0]);
    c0.extend_from_slice(&[0, 3, 0x4E, 0xF9, 0, 0x12, 0x34, 0x56]);
    let jt = JumpTable::parse(&c0).expect("far table");
    assert!(jt.far);
    assert_eq!(
        jt.entries,
        vec![Entry::Loaded {
            segment: 3,
            address: 0x0012_3456
        }]
    );
    let far = synth::code_far((8, 2), (0x28, 1), &[0x4E, 0x75]);
    let s = Segment::parse(&far).expect("far segment");
    assert!(s.is_far());
    match s.header {
        Header::Far {
            near_first,
            near_count,
            far_first,
            far_count,
            ..
        } => {
            assert_eq!(
                (near_first, near_count, far_first, far_count),
                (8, 2, 0x28, 1)
            );
        }
        Header::Near { .. } => panic!("expected the far header"),
    }
    assert_eq!(s.code, &[0x4E, 0x75]);
    assert!(Segment::parse(&[0xFF, 0xFF, 0, 0]).is_err());
    assert!(JumpTable::parse(&[0; 8]).is_err());
}

#[test]
fn vers_size_and_boot_blocks() {
    let v = Vers::parse(&synth::vers(
        0x07,
        0x51,
        0x60,
        0x03,
        1,
        "7.5.1",
        "System 7.5.1",
    ))
    .expect("vers");
    assert_eq!(
        (v.major, v.minor, v.bugfix, v.stage, v.pre_release),
        (7, 5, 1, Stage::Beta, 3)
    );
    assert_eq!(
        (v.region, v.short.as_str(), v.long.as_str()),
        (1, "7.5.1", "System 7.5.1")
    );
    let z = Size::parse(&synth::size_res(0x58A0, 1 << 20, 1 << 19)).expect("SIZE");
    assert!(z.is_32_bit_compatible());
    assert!(z.flag_names().contains(&"canBackground"));
    assert_eq!((z.preferred, z.minimum), (1 << 20, 1 << 19));
    let b = BootBlocks::parse(&synth::boot_blocks("System", "Finder")).expect("boot blocks");
    assert_eq!(
        (b.system_name.as_str(), b.shell_name.as_str()),
        ("System", "Finder")
    );
    assert_eq!((b.version, b.fcb_count, b.event_count), (0x4418, 10, 20));
    assert!(BootBlocks::parse(&[0; 1024]).is_err());
    let fi = FinderInfo::parse(b"APPLtst1\x01\x00").expect("FInfo");
    assert_eq!(
        (fi.file_type, fi.creator, fi.flags),
        (*b"APPL", *b"tst1", 0x100)
    );
}

#[test]
fn rom_identification_by_size_and_checksum() {
    let r = rom::identify(&synth::rom(128 * 1024, 0x4D1F_8172));
    assert_eq!(r.name(), "Macintosh Plus v3");
    assert_eq!(r.family(), Family::Compact);
    assert_eq!(
        rom::identify(&synth::rom(64 * 1024, 0x28BA_61CE)).name(),
        "Macintosh 128K"
    );
    assert_eq!(
        rom::identify(&synth::rom(512 * 1024, 0x368C_ADFE)).family(),
        Family::MacII
    );
    assert_eq!(
        rom::identify(&synth::rom(1024 * 1024, 0x420D_BFF3)).family(),
        Family::Quadra
    );
    let wrong_size = rom::identify(&synth::rom(64 * 1024, 0x4D1F_8172));
    assert!(wrong_size.model.is_none());
    assert_eq!(wrong_size.family(), Family::Unknown);
    assert_eq!(rom::identify(&[1, 2]).checksum, 0);
}

#[test]
fn mfs_volume_lists_and_reads_both_forks() {
    let fork = app_fork();
    let img = synth::mfs_400k(
        "Floppy",
        &[
            file("App", b"data-fork", &fork),
            file("Note", b"hello", b""),
        ],
    );
    let mut v = Volume::open(&img, 0).expect("an MFS volume");
    assert_eq!(v.kind(), FsKind::Mfs);
    assert_eq!(v.name(), "Floppy");
    let items = v.walk().expect("walk");
    assert_eq!(items.len(), 2);
    let app = v.find("/app").expect("case-insensitive lookup");
    assert_eq!(
        (app.file_type, app.creator),
        (Some(*b"APPL"), Some(*b"tst1"))
    );
    assert_eq!((app.data_size, app.rsrc_size), (9, fork.len() as u64));
    assert_eq!(v.read_data(&app).expect("data"), b"data-fork");
    assert_eq!(v.read_resource(&app).expect("rsrc"), fork);
    assert!(matches!(v.find("/nope"), Err(Error::NotFound(_))));
}

#[test]
fn hfs_volume_with_folders_and_forks() {
    let fork = app_fork();
    let img = synth::hfs_800k(
        "Disk",
        &[
            file("Apps/Tool", b"abc", &fork),
            file("Readme", b"read me", b""),
        ],
    );
    let mut v = Volume::open(&img, 0).expect("an HFS volume");
    assert_eq!((v.kind(), v.name().as_str()), (FsKind::Hfs, "Disk"));
    let paths: Vec<(String, bool)> = v
        .walk()
        .expect("walk")
        .into_iter()
        .map(|i| (i.path, i.is_dir))
        .collect();
    assert_eq!(
        paths,
        vec![
            ("/Apps".into(), true),
            ("/Apps/Tool".into(), false),
            ("/Readme".into(), false)
        ]
    );
    let tool = v.find("Apps/Tool").expect("tool");
    assert_eq!(v.read_resource(&tool).expect("rsrc"), fork);
    let f = Fork::parse(&fork).expect("fork");
    assert_eq!(f.resources.len(), 5);
    assert!(v.boot_blocks().is_err());
}

#[test]
fn volume_errors_are_typed() {
    assert!(matches!(
        Volume::open(&[0u8; 4096], 0),
        Err(Error::Unsupported(_))
    ));
    assert!(matches!(
        Volume::open(&[0u8; 16], 0),
        Err(Error::Truncated(_))
    ));
    let mut hfsplus = vec![0u8; 4096];
    hfsplus[1024..1026].copy_from_slice(&0x482Bu16.to_be_bytes());
    assert!(matches!(
        Volume::open(&hfsplus, 0),
        Err(Error::Unsupported(_))
    ));
}

#[test]
fn boot_blocks_of_a_volume() {
    let mut img = synth::hfs_800k("Boot", &[]);
    img[..1024].copy_from_slice(&synth::boot_blocks("System", "Finder"));
    let v = Volume::open(&img, 0).expect("volume");
    assert_eq!(v.boot_blocks().expect("boot").shell_name, "Finder");
}

#[test]
fn disk_copy_checksums_are_checked() {
    let vol = synth::hfs_800k("Vol", &[]);
    let dc = synth::dc42("Test Disk", &vol);
    let img = container::open(&dc).expect("a dc42");
    match &img.kind {
        Kind::DiskCopy42 {
            name,
            data_checksum_ok,
            tag_checksum_ok,
            tag_size,
        } => {
            assert_eq!(name, "Test Disk");
            assert!(*data_checksum_ok && *tag_checksum_ok);
            assert_eq!(*tag_size, 0);
        }
        k => panic!("{k:?}"),
    }
    assert_eq!(img.blocks(), Some(&vol[..]));
    let mut bad = dc.clone();
    bad[84 + 5000] ^= 0xFF;
    match container::open(&bad).expect("still a dc42").kind {
        Kind::DiskCopy42 {
            data_checksum_ok, ..
        } => assert!(!data_checksum_ok),
        k => panic!("{k:?}"),
    }
    let tags = vec![7u8; 12 * 1600];
    let tagged = synth::dc42_with_tags("Tagged", &vol, &tags);
    match container::open(&tagged).expect("tagged").kind {
        Kind::DiskCopy42 {
            tag_checksum_ok,
            tag_size,
            ..
        } => {
            assert!(tag_checksum_ok);
            assert_eq!(tag_size, tags.len());
        }
        k => panic!("{k:?}"),
    }
}

#[test]
fn dc42_checksum_follows_the_published_algorithm() {
    let mut sum = 0u32;
    for w in [0x0001u16, 0x0002, 0x8000] {
        sum = sum.wrapping_add(u32::from(w)).rotate_right(1);
    }
    let mut data = vec![0u8; 400 * 1024];
    data[0..6].copy_from_slice(&[0, 1, 0, 2, 0x80, 0]);
    let dc = synth::dc42("x", &data);
    let stored = u32::from_be_bytes([dc[72], dc[73], dc[74], dc[75]]);
    let mut want = sum;
    for _ in 3..data.len() / 2 {
        want = want.rotate_right(1);
    }
    assert_eq!(stored, want);
}

#[test]
fn macbinary_versions_one_two_and_three() {
    let f = file("My App", b"data", b"resource");
    for v in [1u8, 2, 3] {
        let img = container::open(&synth::macbinary(v, &f)).expect("a macbinary");
        assert_eq!(img.kind, Kind::MacBinary(v));
        let m = img.file().expect("file");
        assert_eq!(m.name.as_deref(), Some("My App"));
        assert_eq!(
            (m.type_str().as_str(), m.creator_str().as_str()),
            ("APPL", "tst1")
        );
        assert_eq!(
            (m.data_fork.as_slice(), m.resource_fork.as_slice()),
            (&b"data"[..], &b"resource"[..])
        );
    }
    let mut bad = synth::macbinary(2, &f);
    bad[70] ^= 1;
    assert!(!matches!(
        container::open(&bad).map(|i| i.kind),
        Ok(Kind::MacBinary(_))
    ));
}

#[test]
fn apple_single_double_and_binhex() {
    let f = file("Wrapped", b"dd", b"rr");
    let dates = fs_mac::resource_fork::MacFileDates::default();
    let ad = fs_mac::resource_fork::build_appledouble(b"APPL", b"tst1", dates, b"rr");
    let img = container::open(&ad).expect("an AppleDouble");
    assert_eq!(img.kind, Kind::AppleDouble);
    assert_eq!(img.file().expect("file").resource_fork, b"rr");
    let mut single = vec![0x00, 0x05, 0x16, 0x00, 0x00, 0x02, 0x00, 0x00];
    single.extend_from_slice(&[0u8; 16]);
    single.extend_from_slice(&1u16.to_be_bytes());
    single.extend_from_slice(&1u32.to_be_bytes());
    single.extend_from_slice(&38u32.to_be_bytes());
    single.extend_from_slice(&2u32.to_be_bytes());
    single.extend_from_slice(b"dd");
    let img = container::open(&single).expect("an AppleSingle");
    assert_eq!(img.kind, Kind::AppleSingle);
    assert_eq!(img.file().expect("file").data_fork, b"dd");
    let hqx = fs_mac::binhex::build_binhex(&fs_mac::binhex::BinHexFile {
        name: f.name.clone(),
        type_code: f.file_type,
        creator_code: f.creator,
        flags: 0,
        data_fork: f.data.clone(),
        resource_fork: f.rsrc.clone(),
    });
    let img = container::open(hqx.as_bytes()).expect("a BinHex");
    assert_eq!(img.kind, Kind::BinHex);
    let m = img.file().expect("file");
    assert_eq!(
        (m.data_fork.as_slice(), m.resource_fork.as_slice()),
        (&b"dd"[..], &b"rr"[..])
    );
}

#[test]
fn raw_images_and_unknown_inputs() {
    let vol = synth::mfs_400k("Raw", &[]);
    let img = container::open(&vol).expect("raw");
    assert_eq!(img.kind, Kind::Raw);
    assert!(matches!(img.content, Content::Blocks(_)));
    assert_eq!(container::open(&[]).unwrap_err(), Error::Empty);
    assert!(matches!(
        container::open(&[1, 2, 3]),
        Err(Error::Unsupported(_))
    ));
}

#[test]
fn partition_map_and_disk_open() {
    let fork = app_fork();
    let vol = synth::hfs_800k("Part", &[file("App", b"x", &fork)]);
    let disk = synth::apm_disk(&vol);
    assert!(apm::has_driver_descriptor(&disk));
    let map = apm::read(&disk).expect("a map");
    let hfs = map
        .partitions
        .iter()
        .find(|p| p.kind == "Apple_HFS")
        .expect("Apple_HFS");
    assert_eq!((hfs.start, hfs.size), (64 * 512, vol.len() as u64));
    assert_eq!(map.block_size, 512);
    let mut v = Volume::open_disk(&disk).expect("volume in partition");
    assert_eq!(v.name(), "Part");
    assert_eq!(v.walk().expect("walk").len(), 1);
    let bare = Volume::open_disk(&vol).expect("a bare volume");
    assert_eq!(bare.kind(), FsKind::Hfs);
    assert!(apm::read(&vol).is_err());
}
