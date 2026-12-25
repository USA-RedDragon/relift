//! The disc and boot readers against synthetic discs.

use relift_dreamcast_formats::boot::{descramble, scramble};
use relift_dreamcast_formats::disc::TrackKind;
use relift_dreamcast_formats::sector::{self, lba_to_msf, msf_to_lba};
use relift_dreamcast_formats::synth::{self, Spec};
use relift_dreamcast_formats::{
    BootProgram, ChdImage, Cue, Disc, ElfImage, Error, Gdi, IpBin, Iso9660, LOAD_ADDRESS,
    Scrambling, Source,
};

fn sources(files: &[(String, Vec<u8>)]) -> Vec<Source<'_>> {
    files
        .iter()
        .map(|(n, d)| Source { name: n, data: d })
        .collect()
}

fn gdi_disc(set: &synth::Set) -> Disc<'_> {
    let gdi = Gdi::parse(&set.gdi).expect("gdi");
    Disc::from_gdi(&gdi, &sources(&set.gdi_files)).expect("disc")
}

fn cue_disc(set: &synth::Set) -> Disc<'_> {
    let cue = Cue::parse(&set.cue).expect("cue");
    Disc::from_cue(&cue, &sources(&set.cue_files)).expect("disc")
}

#[test]
fn gdi_parses_quoted_and_bare_names() {
    let set = synth::disc(&Spec::default());
    let gdi = Gdi::parse(&set.gdi).expect("gdi");
    assert_eq!(gdi.tracks.len(), 3);
    assert_eq!(gdi.tracks[0].file, "track01.bin");
    assert_eq!(gdi.tracks[1].file, "track02.raw");
    assert_eq!(gdi.tracks[1].kind, TrackKind::Audio);
    assert_eq!(gdi.tracks[2].lba, 45000);
    assert_eq!(gdi.tracks[2].sector_size, 2352);
}

#[test]
fn gdi_with_spaces_in_quoted_name() {
    let gdi = Gdi::parse("1\r\n1 0 4 2048 \"my track 1.bin\" 0\r\n").expect("gdi");
    assert_eq!(gdi.tracks[0].file, "my track 1.bin");
    assert_eq!(gdi.tracks[0].sector_size, 2048);
}

#[test]
fn gdi_errors() {
    assert_eq!(Gdi::parse(""), Err(Error::SheetTruncated));
    assert_eq!(
        Gdi::parse("2\n1 0 4 2352 a.bin 0\n"),
        Err(Error::SheetTruncated)
    );
    assert_eq!(
        Gdi::parse("1\n1 0 4 2000 a.bin 0\n"),
        Err(Error::BadSectorSize(2000))
    );
    assert_eq!(
        Gdi::parse("1\n1 0 0 2048 a.bin 0\n"),
        Err(Error::BadSectorSize(2048))
    );
    assert_eq!(
        Gdi::parse("1\n1 0 7 2352 a.bin 0\n"),
        Err(Error::BadTrackType(7))
    );
    assert!(matches!(Gdi::parse("x\n"), Err(Error::Sheet(1, _))));
    assert!(matches!(
        Gdi::parse("1\n1 0 4 2352 a.bin\n"),
        Err(Error::Sheet(2, _))
    ));
    assert!(matches!(
        Gdi::parse("1\n1 0 4 2352 \"a.bin 0\n"),
        Err(Error::Sheet(2, _))
    ));
    assert!(matches!(
        Gdi::parse("1\n1 0 4 2352 a.bin 0\n2 5 4 2352 b.bin 0\n"),
        Err(Error::Sheet(3, _))
    ));
}

#[test]
fn cue_parses_areas_and_indexes() {
    let set = synth::disc(&Spec::default());
    let cue = Cue::parse(&set.cue).expect("cue");
    assert_eq!(cue.files.len(), 3);
    assert_eq!(cue.files[1].tracks[0].index0, Some(0));
    assert_eq!(cue.files[1].tracks[0].index1, 150);
    assert_eq!(cue.files[2].area, relift_dreamcast_formats::Area::High);
    assert_eq!(cue.files[0].area, relift_dreamcast_formats::Area::Single);
}

#[test]
fn cue_errors() {
    assert_eq!(Cue::parse(""), Err(Error::SheetTruncated));
    assert_eq!(
        Cue::parse("FILE \"a.bin\" BINARY\nTRACK 01 MODE1/2352\n"),
        Err(Error::SheetTruncated)
    );
    assert_eq!(
        Cue::parse("FILE \"a.bin\" BINARY\nTRACK 01 MODE1/2000\nINDEX 01 00:00:00\n"),
        Err(Error::BadSectorSize(2000))
    );
    assert!(matches!(
        Cue::parse("FILE \"a.bin\" BINARY\nTRACK 01 AUDIO\nINDEX 01 xx:00:00\n"),
        Err(Error::Sheet(..))
    ));
    assert!(matches!(
        Cue::parse("TRACK 01 AUDIO\n"),
        Err(Error::Sheet(..))
    ));
    assert!(Cue::parse("FILE \"a.bin BINARY\n").is_err());
}

#[test]
fn gdi_and_cue_discs_agree() {
    for size in [2352, 2048] {
        let set = synth::disc(&Spec {
            sector_size: size,
            ..Spec::default()
        });
        let g = gdi_disc(&set);
        let c = cue_disc(&set);
        assert_eq!(g.tracks().len(), 3);
        for (a, b) in g.tracks().iter().zip(c.tracks()) {
            assert_eq!(
                (a.number, a.lba, a.kind, a.sectors),
                (b.number, b.lba, b.kind, b.sectors)
            );
        }
        assert_eq!(g.tracks()[1].lba, 154);
        assert_eq!(g.boot_track().expect("boot").lba, 45000);
        assert_eq!(g.raw(45016).expect("raw"), c.raw(45016).expect("raw"));
    }
}

#[test]
fn disc_errors() {
    let set = synth::disc(&Spec::default());
    let gdi = Gdi::parse(&set.gdi).expect("gdi");
    let mut files = set.gdi_files.clone();
    files.remove(1);
    assert_eq!(
        Disc::from_gdi(&gdi, &sources(&files)).err(),
        Some(Error::MissingFile("track02.raw".into()))
    );
    let disc = gdi_disc(&set);
    assert_eq!(
        disc.track_for(10_000).err(),
        Some(Error::NoSuchSector(10_000))
    );
    assert_eq!(disc.user(154).err(), Some(Error::BadMode(154, 0)));
    let mut cut = set.gdi_files.clone();
    cut[0].1.truncate(2352 * 3 + 100);
    let d = Disc::from_gdi(&gdi, &sources(&cut)).expect("shorter track");
    assert_eq!(d.tracks()[0].sectors, 3);
    let bad = Gdi::parse("1\n1 0 4 2352 a.bin 5000\n").expect("gdi");
    let a = [("a.bin".to_string(), vec![0u8; 2352])];
    assert_eq!(
        Disc::from_gdi(&bad, &sources(&a)).err(),
        Some(Error::OutOfRange)
    );
}

#[test]
fn overlapping_tracks_are_refused() {
    let gdi = Gdi::parse("2\n1 0 4 2048 a.bin 0\n2 1 4 2048 b.bin 0\n").expect("gdi");
    let files = [
        ("a.bin".to_string(), vec![0u8; 2048 * 4]),
        ("b.bin".to_string(), vec![0u8; 2048]),
    ];
    assert_eq!(
        Disc::from_gdi(&gdi, &sources(&files)).err(),
        Some(Error::TrackOrder(2))
    );
}

#[test]
fn sector_headers_and_addresses() {
    assert_eq!(lba_to_msf(0), (0, 2, 0));
    assert_eq!(lba_to_msf(45000), (10, 2, 0));
    assert_eq!(msf_to_lba(0, 2, 0), Some(0));
    assert_eq!(msf_to_lba(0, 1, 74), None);
    let raw = sector::encode_mode1(45000, b"abc");
    let h = sector::header(&raw, 45000).expect("header");
    assert_eq!(h.mode, 1);
    assert_eq!(h.lba(), Some(45000));
    assert_eq!(&sector::user_data(&raw, 0).expect("user")[..3], b"abc");
    let mut bad = raw.clone();
    bad[3] = 0;
    assert_eq!(sector::user_data(&bad, 7).err(), Some(Error::BadSync(7)));
    let mut m3 = raw.clone();
    m3[15] = 3;
    assert_eq!(sector::user_data(&m3, 7).err(), Some(Error::BadMode(7, 3)));
    let mut m2 = raw.clone();
    m2[15] = 2;
    m2[24..27].copy_from_slice(b"xyz");
    assert_eq!(&sector::user_data(&m2, 7).expect("form 1")[..3], b"xyz");
    m2[18] = 0x20;
    assert_eq!(sector::user_data(&m2, 7).expect("form 2").len(), 2324);
    assert_eq!(
        sector::header(&raw[..100], 0).err(),
        Some(Error::OutOfRange)
    );
    let mut bcd = raw.clone();
    bcd[13] = 0x1A;
    assert_eq!(sector::header(&bcd, 0).expect("header").lba(), None);
}

#[test]
fn iso_lists_and_looks_up() {
    for size in [2352, 2048] {
        let set = synth::disc(&Spec {
            sector_size: size,
            ..Spec::default()
        });
        for disc in [gdi_disc(&set), cue_disc(&set)] {
            let iso = Iso9660::open(&disc).expect("volume");
            assert_eq!(iso.volume_id, "SYNTH_VOLUME");
            let names: Vec<String> = iso
                .list(&iso.root)
                .expect("list")
                .into_iter()
                .map(|e| e.name)
                .collect();
            assert_eq!(names, [".", "..", "1ST_READ.BIN", "DATA"]);
            let boot = iso.lookup("/1st_read.bin;1").expect("boot");
            assert_eq!(boot.size, 5000);
            assert_eq!(iso.read(&boot).expect("read"), Spec::default().boot);
            assert_eq!(iso.read_path("data/Note.txt").expect("note"), b"hello disc");
            assert!(iso.lookup("DATA").expect("dir").directory);
        }
    }
}

#[test]
fn iso_errors() {
    let set = synth::disc(&Spec::default());
    let disc = gdi_disc(&set);
    let iso = Iso9660::open(&disc).expect("volume");
    assert_eq!(
        iso.lookup("NOPE").err(),
        Some(Error::NotFound("NOPE".into()))
    );
    assert!(matches!(
        iso.lookup("1ST_READ.BIN/x"),
        Err(Error::NotDirectory(_))
    ));
    let boot = iso.lookup("1ST_READ.BIN").expect("boot");
    assert!(matches!(iso.list(&boot), Err(Error::NotDirectory(_))));
    let dir = iso.lookup("DATA").expect("dir");
    assert!(matches!(iso.read(&dir), Err(Error::NotFound(_))));

    let mut no_pvd = set.gdi_files.clone();
    no_pvd[2].1[(16) * 2352 + 17] = b'X';
    let gdi = Gdi::parse(&set.gdi).expect("gdi");
    let broken = Disc::from_gdi(&gdi, &sources(&no_pvd)).expect("disc");
    assert_eq!(Iso9660::open(&broken).err(), Some(Error::NotIso9660));

    let audio_only = Gdi::parse("1\n1 0 0 2352 a.raw 0\n").expect("gdi");
    let a = [("a.raw".to_string(), vec![0u8; 2352 * 4])];
    let disc = Disc::from_gdi(&audio_only, &sources(&a)).expect("disc");
    assert_eq!(Iso9660::open(&disc).err(), Some(Error::NoDataTrack));
}

#[test]
fn ip_bin_fields() {
    let set = synth::disc(&Spec::default());
    let disc = gdi_disc(&set);
    let first = disc.read(45000, 0x8000).expect("system area");
    assert_eq!(first, set.ip_bin);
    let ip = IpBin::parse(&first).expect("ip.bin");
    assert_eq!(ip.hardware_id, "SEGA SEGAKATANA");
    assert_eq!(ip.maker_id, "SEGA ENTERPRISES");
    assert_eq!(ip.device_info, "0000 GD-ROM1/1");
    assert_eq!(ip.area_symbols, "JUE");
    assert_eq!(ip.peripherals, "E000F10");
    assert_eq!(ip.product_number, "T-0001");
    assert_eq!(ip.version, "V1.000");
    assert_eq!(ip.release_date, "20001231");
    assert_eq!(ip.boot_file, "1ST_READ.BIN");
    assert_eq!(ip.company, "SYNTH LABS");
    assert_eq!(ip.title, "SYNTHETIC DISC");
    assert!(ip.is_gd_rom());
    assert_eq!(IpBin::parse(&first[..0x80]), Err(Error::NotIpBin));
    let mut bad = first.clone();
    bad[0] = b'X';
    assert_eq!(IpBin::parse(&bad), Err(Error::NotIpBin));
}

#[test]
fn boot_file_found_through_ip_bin() {
    let spec = Spec {
        boot_name: "BOOT.BIN".into(),
        ..Spec::default()
    };
    let set = synth::disc(&spec);
    let disc = gdi_disc(&set);
    let iso = Iso9660::open(&disc).expect("volume");
    let ip = IpBin::parse(&disc.read(45000, 0x8000).expect("ip")).expect("ip");
    let file = iso.read_path(&ip.boot_file).expect("boot file");
    let prog = BootProgram::from_file(&file, Scrambling::infer(&ip)).expect("program");
    assert_eq!(prog.scrambling, Scrambling::Plain);
    assert_eq!(prog.load_address, LOAD_ADDRESS);
    assert_eq!(prog.bytes, spec.boot);
    assert_eq!(prog.end_address(), LOAD_ADDRESS + 5000);
}

#[test]
fn scrambled_boot_file_round_trips() {
    let spec = Spec {
        scrambled: true,
        device_info: "0000 CD-ROM1/1".into(),
        ..Spec::default()
    };
    let set = synth::disc(&spec);
    let disc = gdi_disc(&set);
    let iso = Iso9660::open(&disc).expect("volume");
    let ip = IpBin::parse(&disc.read(45000, 0x8000).expect("ip")).expect("ip");
    assert!(!ip.is_gd_rom());
    let file = iso.read_path("1ST_READ.BIN").expect("boot file");
    assert_ne!(file, spec.boot);
    let prog = BootProgram::from_file(&file, Scrambling::infer(&ip)).expect("program");
    assert_eq!(prog.scrambling, Scrambling::Scrambled);
    assert_eq!(prog.bytes, spec.boot);
}

#[test]
fn scrambling_is_a_slice_permutation_for_every_size() {
    for len in [
        1usize,
        31,
        32,
        33,
        63,
        64,
        100,
        1000,
        4096,
        70_000,
        (2 << 20) + 5000,
    ] {
        let data: Vec<u8> = (0..len).map(|i| (i * 31 + i / 256) as u8).collect();
        let s = scramble(&data);
        assert_eq!(s.len(), len);
        assert_eq!(descramble(&s), data, "len {len}");
        let mut a = data.clone();
        let mut b = s.clone();
        a.sort_unstable();
        b.sort_unstable();
        assert_eq!(a, b);
        if len >= 1000 {
            assert_ne!(s, data, "len {len}");
        }
    }
    let data: Vec<u8> = (0..100u8).collect();
    assert_eq!(scramble(&data)[96..], data[96..]);
}

#[test]
fn empty_boot_file_is_refused() {
    assert_eq!(
        BootProgram::from_file(&[], Scrambling::Plain),
        Err(Error::EmptyBoot)
    );
}

#[test]
fn elf_segments_load() {
    let image = synth::elf(
        42,
        0x8C01_0010,
        &[
            (0x8C01_0000, vec![1, 2, 3, 4], 4),
            (0x8C02_0000, vec![9; 8], 0),
        ],
    );
    let elf = ElfImage::parse(&image).expect("elf");
    assert_eq!(elf.entry, 0x8C01_0010);
    assert_eq!(elf.segments.len(), 2);
    assert_eq!(elf.segments[0].vaddr, 0x8C01_0000);
    assert_eq!(elf.segments[0].paddr, 0x0C01_0000);
    assert_eq!(elf.segments[0].memory(), [1, 2, 3, 4, 0, 0, 0, 0]);
    assert_eq!(elf.segments[1].data, [9; 8]);
}

#[test]
fn elf_errors() {
    let good = synth::elf(42, 0x8C01_0000, &[(0x8C01_0000, vec![1; 16], 0)]);
    let mut wrong = good.clone();
    wrong[18] = 40;
    assert_eq!(
        ElfImage::parse(&wrong).err(),
        Some(Error::Elf("machine is not SH"))
    );
    let mut big = good.clone();
    big[5] = 2;
    assert_eq!(
        ElfImage::parse(&big).err(),
        Some(Error::Elf("not little-endian"))
    );
    let mut wide = good.clone();
    wide[4] = 2;
    assert_eq!(ElfImage::parse(&wide).err(), Some(Error::Elf("not 32-bit")));
    let mut rel = good.clone();
    rel[16] = 1;
    assert_eq!(
        ElfImage::parse(&rel).err(),
        Some(Error::Elf("not an executable"))
    );
    assert_eq!(
        ElfImage::parse(&good[..good.len() - 4]).err(),
        Some(Error::Elf("segment runs past the end of the file"))
    );
    assert_eq!(
        ElfImage::parse(&good[..30]).err(),
        Some(Error::Elf("truncated header"))
    );
    assert_eq!(
        ElfImage::parse(b"nope").err(),
        Some(Error::Elf("missing magic"))
    );
    let none = synth::elf(42, 0, &[]);
    assert_eq!(
        ElfImage::parse(&none).err(),
        Some(Error::Elf("no loadable segment"))
    );
    let mut over = good.clone();
    over[52 + 16..52 + 20].copy_from_slice(&99u32.to_le_bytes());
    assert_eq!(
        ElfImage::parse(&over).err(),
        Some(Error::Elf("segment file size exceeds memory size"))
    );
}

fn chd_of(set: &synth::Set, gd: bool, truncate_by: usize) -> Vec<u8> {
    use chd::metadata::KnownMetadata;
    use chd::write::{ChdWriteOptions, ChdWriter};
    use std::io::Cursor;
    const FRAME: usize = 2448;
    let mut frames = Vec::new();
    let mut texts = Vec::new();
    for (i, (_, data)) in set.gdi_files.iter().enumerate() {
        let n = data.len() / 2352;
        let audio = i == 1;
        let kind = if audio { "AUDIO" } else { "MODE1_RAW" };
        let pregap = if audio { 150 } else { 0 };
        texts.push(format!(
            "TRACK:{} TYPE:{kind} SUBTYPE:NONE FRAMES:{n} PAD:0 PREGAP:{pregap} PGTYPE:MODE1 PGSUB:NONE POSTGAP:0",
            i + 1
        ));
        for f in 0..n {
            frames.extend_from_slice(&data[f * 2352..(f + 1) * 2352]);
            frames.extend_from_slice(&[0u8; 96]);
        }
        let padded = n.div_ceil(4) * 4;
        frames.resize(frames.len() + (padded - n) * FRAME, 0);
    }
    frames.resize(frames.len().div_ceil(FRAME * 8) * FRAME * 8, 0);
    frames.truncate(frames.len() - truncate_by * FRAME * 8);
    let tag = if gd {
        KnownMetadata::GdRomTrack
    } else {
        KnownMetadata::CdRomTrack2
    };
    let options = ChdWriteOptions::cd().logical_bytes(frames.len() as u64);
    let mut writer = ChdWriter::new(Cursor::new(Vec::new()), options).expect("writer");
    for t in &texts {
        writer
            .add_metadata(tag, t.as_bytes(), false)
            .expect("metadata");
    }
    for hunk in frames.chunks(FRAME * 8) {
        writer.write_hunk(hunk).expect("hunk");
    }
    writer.finish().expect("finish").into_inner()
}

#[test]
fn chd_gd_rom_maps_to_the_disc() {
    let set = synth::disc(&Spec::default());
    let image = ChdImage::parse(&chd_of(&set, true, 0)).expect("chd");
    let chd_disc = image.disc().expect("disc");
    let gdi = gdi_disc(&set);
    assert_eq!(chd_disc.tracks().len(), 3);
    for (a, b) in chd_disc.tracks().iter().zip(gdi.tracks()) {
        assert_eq!(
            (a.number, a.lba, a.kind, a.sectors),
            (b.number, b.lba, b.kind, b.sectors)
        );
    }
    for lba in [0, 150 + 4, 45000, 45016] {
        assert_eq!(chd_disc.raw(lba).expect("chd"), gdi.raw(lba).expect("gdi"));
    }
}

#[test]
fn chd_errors() {
    let set = synth::disc(&Spec::default());
    assert!(matches!(ChdImage::parse(b"not a chd"), Err(Error::Chd(_))));
    assert!(matches!(
        ChdImage::parse(&chd_of(&set, true, 1)),
        Err(Error::Chd(_))
    ));
}

mod bios_flash {
    use relift_dreamcast_formats::bootrom::{self, ROM_LEN};
    use relift_dreamcast_formats::flash::{self, FLASH_LEN, PARTITIONS};
    use relift_dreamcast_formats::synth::{self, FlashSpec};
    use relift_dreamcast_formats::{BootRom, Error, Flash, Language, Region, Settings};

    #[test]
    fn rom_checks_and_reads_its_banner() {
        let rom = synth::boot_rom(Some("Version 0.00x 2000/01/01 00:00 Synthetic"));
        let info = BootRom::check(&rom).expect("rom");
        assert_eq!(
            info.version.as_deref(),
            Some("Version 0.00x 2000/01/01 00:00 Synthetic")
        );
        assert_eq!(
            BootRom::check(&synth::boot_rom(None)).expect("rom").version,
            None
        );
    }

    #[test]
    fn rom_errors() {
        let rom = synth::boot_rom(None);
        assert_eq!(
            BootRom::check(&rom[..ROM_LEN - 1]),
            Err(Error::RomSize(ROM_LEN - 1))
        );
        assert_eq!(BootRom::check(&[]), Err(Error::RomSize(0)));
        assert_eq!(BootRom::check(&vec![0xFF; ROM_LEN]), Err(Error::RomBlank));
        assert_eq!(BootRom::check(&vec![0; ROM_LEN]), Err(Error::RomBlank));
        let mut zero_entry = rom.clone();
        zero_entry[..2].fill(0);
        assert_eq!(BootRom::check(&zero_entry), Err(Error::RomEntry(0)));
        let mut erased_entry = rom;
        erased_entry[..2].fill(0xFF);
        assert_eq!(BootRom::check(&erased_entry), Err(Error::RomEntry(0xFFFF)));
    }

    #[test]
    fn rom_reset_maps_to_offset_zero() {
        assert_eq!(bootrom::offset_of(bootrom::RESET_ADDRESS), Some(0));
        assert_eq!(bootrom::offset_of(0x8000_1234), Some(0x1234));
        assert_eq!(bootrom::offset_of(0x001F_FFFF), Some(ROM_LEN - 1));
        assert_eq!(bootrom::offset_of(0xA020_0000), None);
        assert_eq!(bootrom::offset_of(0xC000_0000), None);
        assert_eq!(bootrom::offset_of(0x8C00_0000), None);
    }

    #[test]
    fn crc_matches_the_check_value() {
        assert_eq!(flash::crc16(b"123456789"), 0xD64E);
    }

    #[test]
    fn partitions_tile_the_flash() {
        let mut covered = vec![0u8; FLASH_LEN];
        for p in PARTITIONS {
            covered[p.offset..p.offset + p.size]
                .iter_mut()
                .for_each(|b| *b += 1);
        }
        assert!(covered.iter().all(|b| *b == 1));
    }

    #[test]
    fn synthetic_flash_parses_and_newest_block_wins() {
        let image = synth::flash(&FlashSpec::default());
        let f = Flash::parse(&image).expect("flash");
        assert_eq!(f.region, Region::Usa);
        assert_eq!(&f.region_code, b"00110");
        let cfg = f.syscfg.expect("syscfg");
        assert_eq!(cfg.language, 1);
        assert!(cfg.stereo && cfg.autostart);
        assert_eq!(f.partitions.len(), 3);
        assert_eq!((f.partitions[1].allocated, f.partitions[1].valid), (2, 2));
        let b = f.block(3, 0x40).expect("block");
        assert!(b[2..].starts_with(b"newer synthetic settings"));
        assert!(f.block(3, 0x41).is_none());
        assert!(f.block(0, 5).is_none());
    }

    #[test]
    fn flash_ignores_a_block_with_a_bad_crc() {
        let mut image = synth::flash(&FlashSpec::default());
        let p3 = PARTITIONS[3].offset;
        image[p3 + 64 * 2 + 5] ^= 1;
        let f = Flash::parse(&image).expect("flash");
        assert_eq!((f.partitions[1].allocated, f.partitions[1].valid), (2, 1));
        assert!(f.block(3, 0x40).expect("older").starts_with(&[0x40, 0]));
        assert!(f.block(3, 0x40).expect("older")[2..].starts_with(b"synthetic settings"));
    }

    #[test]
    fn flash_versions_zero_and_one_parse() {
        for version in [0, 1] {
            let spec = FlashSpec {
                version,
                ..FlashSpec::default()
            };
            assert!(Flash::parse(&synth::flash(&spec)).is_ok());
        }
    }

    #[test]
    fn flash_errors() {
        let image = synth::flash(&FlashSpec::default());
        assert_eq!(
            Flash::parse(&image[..FLASH_LEN - 1]).unwrap_err(),
            Error::FlashSize(FLASH_LEN - 1)
        );
        let mut no_magic = image.clone();
        no_magic[PARTITIONS[4].offset] = b'X';
        assert_eq!(
            Flash::parse(&no_magic).unwrap_err(),
            Error::FlashPartition(4, "no magic cookie")
        );
        let mut wrong_id = image.clone();
        wrong_id[PARTITIONS[3].offset + 16] = 4;
        assert_eq!(
            Flash::parse(&wrong_id).unwrap_err(),
            Error::FlashPartition(3, "wrong partition number")
        );
        let mut version = image.clone();
        version[PARTITIONS[2].offset + 17] = 2;
        assert_eq!(
            Flash::parse(&version).unwrap_err(),
            Error::FlashPartition(2, "unknown version")
        );
        assert!(Flash::parse(&vec![0xFF; FLASH_LEN]).is_err());
        let spec = FlashSpec {
            region_code: *b"99999",
            ..FlashSpec::default()
        };
        assert_eq!(
            Flash::parse(&synth::flash(&spec)).expect("flash").region,
            Region::Unknown
        );
        assert_eq!(
            flash::block(1, &[0; 61]).unwrap_err(),
            Error::FlashBlock(61)
        );
        assert!(flash::partition(1, 0, &[]).is_err());
        assert!(flash::partition(2, 0, &vec![[0xFF; 64]; 300]).is_err());
        assert!(flash::assemble(&[(2, vec![0; 3])]).is_err());
        assert!(flash::assemble(&[(9, vec![])]).is_err());
    }

    #[test]
    fn default_flash_has_the_chosen_settings_and_nothing_else() {
        for (region, code) in [
            (Region::Japan, b"00000"),
            (Region::Usa, b"00110"),
            (Region::Europe, b"00211"),
        ] {
            let image = flash::generate(&Settings::for_region(region)).expect("default");
            assert_eq!(image.len(), FLASH_LEN);
            let f = Flash::parse(&image).expect("parse");
            assert_eq!((f.region, &f.region_code), (region, code));
            let p0 = &image[PARTITIONS[0].offset..PARTITIONS[0].offset + PARTITIONS[0].size];
            assert!(p0[5..].iter().all(|b| *b == 0xFF));
            let p1 = &image[PARTITIONS[1].offset..PARTITIONS[1].offset + PARTITIONS[1].size];
            assert!(p1.iter().all(|b| *b == 0));
            assert_eq!(f.partitions[0].allocated, 2);
            assert_eq!(
                (f.partitions[1].allocated, f.partitions[2].allocated),
                (0, 0)
            );
        }
    }

    #[test]
    fn default_flash_follows_the_users_settings() {
        let s = Settings {
            region: Region::Europe,
            language: Language::German,
            stereo: false,
            autostart: false,
        };
        let image = flash::generate(&s).expect("default");
        let cfg = Flash::parse(&image).expect("parse").syscfg.expect("syscfg");
        assert_eq!(Language::from_code(cfg.language), Some(Language::German));
        assert!(!cfg.stereo && !cfg.autostart);
        assert_eq!(cfg.clock_set, 0);
        assert_eq!(flash::generate(&s).expect("again"), image);
        assert_eq!(
            Settings::for_region(Region::Japan).language,
            Language::Japanese
        );
        assert_eq!(
            Settings::for_region(Region::Usa).language,
            Language::English
        );
        assert_eq!(Language::from_code(9), None);
        assert!(flash::generate(&Settings::for_region(Region::Unknown)).is_err());
    }
}
