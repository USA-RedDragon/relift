//! The firmware readers against synthetic images.

use relift_esp32_formats::otadata::{self, STATE_ABORTED, STATE_NEW, STATE_VALID};
use relift_esp32_formats::synth::{self, DescSpec, ImageSpec, Seg};
use relift_esp32_formats::{
    Boot, Error, Flash, Image, Kind, OtaData, SegClass, Table, detect, image, partition,
};

#[test]
fn app_image_decodes() {
    let img = synth::app(&DescSpec::default());
    let i = Image::parse(&img, 0).expect("a valid image");
    assert_eq!(i.header.segment_count, 6);
    assert_eq!(i.header.entry_addr, 0x4008_0404);
    assert_eq!(i.header.spi_mode_name(), "DIO");
    assert_eq!(i.header.flash_size(), Some(4 << 20));
    assert_eq!(i.header.chip_id, image::CHIP_ESP32);
    assert_eq!(i.header.max_chip_rev_full, 399);
    assert_eq!(i.header.wp_pin, 0xEE);
    assert!(i.header.hash_appended);
    assert!(i.sha256.is_some());
    assert_eq!(i.len, img.len());
    assert_eq!(i.checksum_offset % 16, 15);
    let classes: Vec<_> = i.segments.iter().map(|s| s.class).collect();
    assert_eq!(
        classes,
        [
            SegClass::Drom,
            SegClass::Dram,
            SegClass::Iram,
            SegClass::Irom,
            SegClass::RtcFast,
            SegClass::RtcSlow
        ]
    );
    assert_eq!(i.segments[0].data_offset, 24 + 8);
    assert_eq!(i.segments[0].flash_offset, 32);
    assert!(i.is_app());
    let d = i.app_desc.expect("an app description");
    assert_eq!(d.project_name, "synth_app");
    assert_eq!(d.version, "1.0.0");
    assert_eq!(d.idf_ver, "v6.1");
    assert_eq!(d.date, "Dec 25 2026");
    assert_eq!(d.time, "12:00:00");
    assert_eq!(d.app_elf_sha256[31], 31);
}

#[test]
fn flash_offsets_follow_the_base() {
    let img = synth::app(&DescSpec::default());
    let i = Image::parse(&img, 0x1_0000).expect("valid");
    for s in &i.segments {
        assert_eq!(s.flash_offset as usize, 0x1_0000 + s.data_offset);
    }
}

#[test]
fn segment_classes_by_address() {
    for (a, c) in [
        (0x400D_0000, SegClass::Irom),
        (0x403F_FFFF, SegClass::Irom),
        (0x4040_0000, SegClass::Other),
        (0x3F40_0000, SegClass::Drom),
        (0x3F7F_FFFF, SegClass::Drom),
        (0x4007_0000, SegClass::Iram),
        (0x400A_0000, SegClass::Iram),
        (0x400B_FFFF, SegClass::Iram),
        (0x3FFA_E000, SegClass::Dram),
        (0x3FFF_FFFF, SegClass::Dram),
        (0x3FF8_0000, SegClass::RtcFast),
        (0x400C_1FFF, SegClass::RtcFast),
        (0x5000_0000, SegClass::RtcSlow),
        (0x5000_2000, SegClass::Other),
        (0, SegClass::Other),
    ] {
        assert_eq!(SegClass::of(a), c, "0x{a:08X}");
    }
    assert!(SegClass::Irom.flash_mapped() && SegClass::Drom.flash_mapped());
    assert!(!SegClass::Iram.flash_mapped());
}

#[test]
fn header_nibbles_and_fields() {
    let img = synth::image(&ImageSpec {
        segments: vec![Seg::filled(0x4008_0000, 4)],
        spi_mode: 3,
        spi_speed: 0xF,
        spi_size: 4,
        chip_id: 5,
        min_chip_rev: 3,
        min_chip_rev_full: 301,
        hash_appended: false,
        ..ImageSpec::default()
    });
    let i = Image::parse(&img, 0).expect("valid");
    assert_eq!(i.header.spi_mode_name(), "DOUT");
    assert_eq!(i.header.spi_speed, 0xF);
    assert_eq!(i.header.flash_size(), Some(16 << 20));
    assert_eq!(i.header.chip_id, 5);
    assert_eq!(
        (i.header.min_chip_rev, i.header.min_chip_rev_full),
        (3, 301)
    );
    assert_eq!(i.sha256, None);
    assert_eq!(i.len, 48);
    assert!(i.app_desc.is_none());
    assert!(!i.is_app());
}

#[test]
fn checksum_and_hash_are_checked() {
    let mut img = synth::app(&DescSpec::default());
    let i = Image::parse(&img, 0).expect("valid");
    img[i.checksum_offset] ^= 1;
    assert!(matches!(
        Image::parse(&img, 0),
        Err(Error::BadChecksum { .. })
    ));
    img[i.checksum_offset] ^= 1;
    let last = img.len() - 1;
    img[last] ^= 1;
    assert_eq!(Image::parse(&img, 0), Err(Error::BadSha256));
    let mut img = synth::app(&DescSpec::default());
    img[40] ^= 0x55;
    assert!(matches!(
        Image::parse(&img, 0),
        Err(Error::BadChecksum { .. })
    ));
}

#[test]
fn bad_images_are_refused() {
    assert_eq!(
        Image::parse(&[0xE8; 64], 0),
        Err(Error::BadImageMagic(0xE8))
    );
    let mut img = synth::bootloader();
    img[1] = 17;
    assert_eq!(Image::parse(&img, 0), Err(Error::TooManySegments(17)));
    let img = synth::bootloader();
    assert!(matches!(
        Image::parse(&img[..100], 0),
        Err(Error::TooShort { .. })
    ));
    assert!(matches!(
        Image::parse(&img[..10], 0),
        Err(Error::TooShort { .. })
    ));
}

#[test]
fn partition_table_decodes_with_md5() {
    let t = Table::parse(&synth::table(&synth::partitions(), true)).expect("valid");
    assert!(t.md5_checked);
    assert_eq!(t.partitions.len(), 6);
    assert_eq!(t.factory().expect("factory").offset, 0x1_0000);
    assert_eq!(t.otadata().expect("otadata").offset, 0xD000);
    assert_eq!(t.ota(1).expect("ota_1").label, "ota_1");
    assert_eq!(t.ota_count(), 2);
    let names: Vec<_> = t
        .partitions
        .iter()
        .map(|p| format!("{}/{}", p.type_name(), p.subtype_name()))
        .collect();
    assert_eq!(
        names,
        [
            "data/nvs",
            "data/ota",
            "data/phy",
            "app/factory",
            "app/ota_0",
            "app/ota_1"
        ]
    );
    let t = Table::parse(&synth::table(&synth::partitions(), false)).expect("valid");
    assert!(!t.md5_checked);
}

#[test]
fn partition_table_errors() {
    let mut pt = synth::table(&synth::partitions(), true);
    pt[12] ^= 1;
    assert_eq!(Table::parse(&pt), Err(Error::BadPartitionMd5));
    let mut pt = synth::table(&synth::partitions(), false);
    pt[32] = 0x12;
    assert!(matches!(
        Table::parse(&pt),
        Err(Error::BadPartitionMagic { index: 1, .. })
    ));
    let mut pt = vec![];
    for _ in 0..(partition::MAX_LEN / 32) {
        pt.extend_from_slice(&synth::table(&[synth::part(1, 2, 0, 0, "x")], false)[..32]);
    }
    assert_eq!(Table::parse(&pt), Err(Error::PartitionTableUnterminated));
    let mut p = synth::part(1, 0x82, 0, 0, "s");
    p.flags = partition::FLAG_ENCRYPTED;
    let t = Table::parse(&synth::table(&[p], false)).expect("valid");
    assert!(t.partitions[0].encrypted());
    assert_eq!(t.partitions[0].subtype_name(), "spiffs");
}

#[test]
fn otadata_crc_matches_idf() {
    assert_eq!(otadata::seq_crc(1), 0x4743_989A);
    assert_eq!(otadata::seq_crc(2), 0x55F6_3774);
    assert_eq!(otadata::seq_crc(0x10), 0xAFE6_A860);
}

#[test]
fn otadata_selection() {
    let o = |a, b| OtaData::parse(&synth::otadata([a, b])).expect("valid");
    let d = o(
        Some(synth::ota_entry(1, STATE_NEW)),
        Some(synth::ota_entry(2, STATE_VALID)),
    );
    assert_eq!(d.active(), Some(1));
    assert_eq!(d.slot(2), Some(1));
    let d = o(
        Some(synth::ota_entry(3, STATE_VALID)),
        Some(synth::ota_entry(2, STATE_VALID)),
    );
    assert_eq!((d.active(), d.slot(2)), (Some(0), Some(0)));
    let d = o(
        Some(synth::ota_entry(5, STATE_ABORTED)),
        Some(synth::ota_entry(2, STATE_VALID)),
    );
    assert_eq!((d.active(), d.slot(2)), (Some(1), Some(1)));
    let mut bad = synth::ota_entry(4, STATE_VALID);
    bad[28] ^= 1;
    let d = o(Some(bad), None);
    assert_eq!(d.active(), None);
    assert!(!d.both_invalid());
    let d = o(None, None);
    assert!(d.both_invalid());
    assert_eq!(d.slot(2), None);
    assert_eq!(d.entries[0].state_name(), "undefined");
}

#[test]
fn flash_boots_factory_when_otadata_is_blank() {
    let f = Flash::parse(&synth::full_flash(None)).expect("valid");
    assert!(f.bootloader.as_ref().is_some_and(|b| !b.is_app()));
    assert_eq!(f.apps.len(), 3);
    assert_eq!(f.boot, Boot::Factory);
    let app = f.boot_image().expect("the factory app reads");
    assert_eq!(app.app_desc.as_ref().expect("desc").project_name, "factory");
    assert_eq!(app.segments[0].flash_offset, 0x1_0000 + 32);
}

#[test]
fn flash_boots_the_otadata_slot() {
    let ota = synth::otadata([
        Some(synth::ota_entry(2, STATE_VALID)),
        Some(synth::ota_entry(3, STATE_NEW)),
    ]);
    let f = Flash::parse(&synth::full_flash(Some(ota))).expect("valid");
    assert_eq!(f.boot, Boot::Ota { slot: 0, sector: 1 });
    let app = f.boot_image().expect("reads");
    assert_eq!(app.app_desc.as_ref().expect("desc").project_name, "ota_0");
    let ota = synth::otadata([Some(synth::ota_entry(2, STATE_VALID)), None]);
    let f = Flash::parse(&synth::full_flash(Some(ota))).expect("valid");
    assert_eq!(f.boot, Boot::Ota { slot: 1, sector: 0 });
    assert_eq!(
        f.boot_image()
            .expect("reads")
            .app_desc
            .as_ref()
            .expect("desc")
            .project_name,
        "ota_1"
    );
}

#[test]
fn flash_without_factory() {
    let parts: Vec<_> = synth::partitions()
        .into_iter()
        .filter(|p| !p.is_factory())
        .collect();
    let pt = synth::table(&parts, true);
    let app = synth::app(&DescSpec::default());
    let d = synth::flash(4 << 20, &[(0x8000, &pt), (0x11_0000, &app)]);
    let f = Flash::parse(&d).expect("valid");
    assert!(f.bootloader.is_none());
    assert_eq!(f.boot, Boot::FirstOta);
    assert!(f.boot_image().is_some());
    let mut bad = synth::ota_entry(2, STATE_VALID);
    bad[28] ^= 1;
    let ota = synth::otadata([Some(bad), None]);
    let d = synth::flash(4 << 20, &[(0x8000, &pt), (0xD000, &ota), (0x11_0000, &app)]);
    let f = Flash::parse(&d).expect("valid");
    assert_eq!(f.boot, Boot::Scan);
    assert!(f.boot_image().is_some());
    assert_eq!(f.apps[1].image, None);
}

#[test]
fn encrypted_flash_is_not_a_plain_image() {
    let mut d = synth::full_flash(None);
    for (i, b) in d[0x1000..0x9000].iter_mut().enumerate() {
        *b = (i as u8).wrapping_mul(97) ^ 0x3C;
    }
    let e = Flash::parse(&d).expect_err("refused");
    assert!(matches!(e, Error::NotPlain(_)), "{e}");
    assert!(e.to_string().starts_with("not a plain image"));
    let mut d = synth::full_flash(None);
    d[0x1_0000] = 0x5A;
    let f = Flash::parse(&d).expect("the table still reads");
    assert!(matches!(f.apps[0].image, Some(Err(Error::NotPlain(_)))));
    assert_eq!(f.boot, Boot::Factory);
    assert!(f.boot_image().is_none());
}

#[test]
fn kinds_are_detected() {
    assert_eq!(detect(&synth::app(&DescSpec::default())), Kind::App);
    assert_eq!(detect(&synth::bootloader()), Kind::Bootloader);
    assert_eq!(detect(&synth::full_flash(None)), Kind::Flash);
    assert_eq!(
        detect(&synth::table(&synth::partitions(), true)),
        Kind::PartitionTable
    );
    let mut elf = vec![0u8; 64];
    elf[..4].copy_from_slice(b"\x7fELF");
    elf[5] = 1;
    elf[18] = 94;
    assert_eq!(detect(&elf), Kind::Elf(94));
    assert_eq!(Kind::Elf(94).name(), "Xtensa ELF");
    elf[18] = 3;
    assert_eq!(detect(&elf).name(), "ELF (not Xtensa)");
    assert_eq!(detect(&[0u8; 100]), Kind::Unknown);
    assert_eq!(detect(&vec![0x5Au8; 1 << 20]), Kind::Flash);
}
