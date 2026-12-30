//! The disc reader against synthetic images.

use std::sync::Arc;

use relift_saturn_formats::cue::CueSheet;
use relift_saturn_formats::disc::{FAD_OFFSET, RAW, USER};
use relift_saturn_formats::ip::{self, AREA_CODE_OFFSET, SECURITY_OFFSET, SECURITY_SIZE};
use relift_saturn_formats::synth::{self, IpSpec};
use relift_saturn_formats::{
    Disc, Error, Header, Memory, SectorReader, Storage, TrackKind, Volume,
};

fn sample_iso() -> Vec<u8> {
    let ip = synth::ip_bin(&IpSpec::default());
    synth::iso(
        &ip,
        &[
            ("0.BIN", &[0xAA; 3000]),
            ("DATA/LEVEL.DAT", b"level data"),
            ("DATA/SUB/X.TXT", b"x"),
            ("README.TXT", b"hello"),
        ],
    )
}

fn mem(v: Vec<u8>) -> Arc<dyn Storage> {
    Arc::new(Memory(v))
}

#[test]
fn header_fields_decode() {
    let disc = Disc::from_iso_bytes(sample_iso()).expect("iso");
    let h = Header::read(&disc).expect("header");
    assert_eq!(h.maker_id, "TEST MAKER");
    assert_eq!(h.product_number, "T-0000H");
    assert_eq!(h.version, "V1.000");
    assert_eq!(h.release_date, "19960101");
    assert_eq!(h.device_info, "CD-1/1");
    assert_eq!(h.areas, "JUE");
    assert_eq!(h.area_mask(), 0b0100_0101);
    assert_eq!(h.title, "SYNTHETIC TEST DISC");
    assert_eq!(h.ip_size, 0x1000);
    assert_eq!(h.stack_master, 0x0600_4000);
    assert_eq!(h.stack_slave, 0x0600_3000);
    assert_eq!(h.first_read_address, 0x0600_4000);
    assert!(h.warnings().is_empty(), "{:?}", h.warnings());
    assert_eq!(h.security_code().offset, SECURITY_OFFSET);
    assert_eq!(h.security_code().len, SECURITY_SIZE);
    assert_eq!(h.area_code_group().offset, AREA_CODE_OFFSET);
    assert_eq!(h.area_code_group().len, 0x1000 - AREA_CODE_OFFSET);
    assert_eq!(h.load_address(0x100), 0x0600_2100);
}

#[test]
fn header_errors_are_clear() {
    let good = synth::ip_bin(&IpSpec::default());
    assert!(matches!(
        Header::parse(&good[..0x80]),
        Err(Error::Truncated {
            needed: 0x100,
            have: 0x80,
            ..
        })
    ));
    let mut bad = good.clone();
    bad[0] = b'X';
    let e = Header::parse(&bad).expect_err("id");
    assert!(matches!(e, Error::BadHardwareId(_)));
    assert_eq!(
        e.to_string(),
        "not a Saturn disc: the system area does not start with `SEGA SEGASATURN `"
    );
    let size = synth::ip_bin(&IpSpec {
        ip_size: 0x1000,
        ..IpSpec::default()
    });
    let mut size = size;
    size[0xE0..0xE4].copy_from_slice(&0x20u32.to_be_bytes());
    assert!(matches!(
        Header::parse(&size),
        Err(Error::BadField {
            field: "IP size",
            ..
        })
    ));
    let mut area = good.clone();
    area[0x40] = b'Z';
    assert!(matches!(
        Header::parse(&area),
        Err(Error::BadField {
            field: "area symbols",
            ..
        })
    ));
    let mut ascii = good;
    ascii[0x60] = 0xC3;
    assert!(Header::parse(&ascii).is_err());
}

#[test]
fn warnings_flag_odd_addresses() {
    let ip = synth::ip_bin(&IpSpec {
        first_read_address: 0x1000,
        stack_master: 0x0600_4002,
        areas: String::new(),
        ..IpSpec::default()
    });
    let w = Header::parse(&ip).expect("parses").warnings();
    assert_eq!(w.len(), 3, "{w:?}");
}

#[test]
fn iso_tree_and_first_read_file() {
    let disc = Disc::from_iso_bytes(sample_iso()).expect("iso");
    let vol = Volume::mount(&disc).expect("mount");
    assert_eq!(vol.id, "SYNTH_DISC");
    let first = vol.first_read_file().expect("first");
    assert_eq!(first.name, "0.BIN");
    assert_eq!(first.size, 3000);
    assert_eq!(vol.read_file(&first).expect("read"), vec![0xAA; 3000]);
    let names: Vec<String> = vol
        .walk()
        .expect("walk")
        .into_iter()
        .map(|(p, _)| p)
        .collect();
    assert_eq!(
        names,
        [
            "/0.BIN",
            "/DATA",
            "/DATA/LEVEL.DAT",
            "/DATA/SUB",
            "/DATA/SUB/X.TXT",
            "/README.TXT"
        ]
    );
    let e = vol.lookup("data/level.dat;1").expect("lookup");
    assert_eq!(vol.read_file(&e).expect("read"), b"level data");
    assert!(matches!(vol.lookup("DATA/NOPE"), Err(Error::NotFound(_))));
    assert!(vol.read_file(&vol.lookup("DATA").expect("dir")).is_err());
}

#[test]
fn first_read_file_errors() {
    let ip = synth::ip_bin(&IpSpec::default());
    let empty = Disc::from_iso_bytes(synth::iso(&ip, &[])).expect("iso");
    let v = Volume::mount(&empty).expect("mount");
    assert!(matches!(v.first_read_file(), Err(Error::NotFound(_))));
    let dir_first = Disc::from_iso_bytes(synth::iso(&ip, &[("A/B.BIN", b"b")])).expect("iso");
    let v = Volume::mount(&dir_first).expect("mount");
    assert!(matches!(v.first_read_file(), Err(Error::Iso(_))));
    let mut blank = synth::iso(&ip, &[]);
    blank[16 * 2048 + 1] = b'X';
    let d = Disc::from_iso_bytes(blank).expect("iso");
    assert!(matches!(Volume::mount(&d), Err(Error::Iso(_))));
}

#[test]
fn raw_bin_matches_iso_in_both_modes() {
    let iso = sample_iso();
    for mode in [1u8, 2] {
        let bin = synth::raw(&iso, mode);
        let disc = Disc::from_single(mem(bin)).expect("raw");
        assert_eq!(
            disc.tracks()[0].kind,
            if mode == 1 {
                TrackKind::Mode1
            } else {
                TrackKind::Mode2
            }
        );
        assert_eq!(disc.sector_count() as usize, iso.len() / 2048);
        let h = Header::read(&disc).expect("header");
        assert_eq!(h.title, "SYNTHETIC TEST DISC");
        let v = Volume::mount(&disc).expect("mount");
        let f = v.first_read_file().expect("first");
        assert_eq!(v.read_file(&f).expect("read"), vec![0xAA; 3000]);
        let mut raw = [0u8; RAW];
        disc.read_raw(0, &mut raw).expect("raw sector");
        assert_eq!(raw[15], mode);
    }
}

#[test]
fn bad_raw_mode_and_size_are_errors() {
    let mut bin = synth::raw(&sample_iso(), 1);
    bin[15] = 3;
    assert!(matches!(
        Disc::from_single(mem(bin)),
        Err(Error::BadField {
            field: "raw sector mode",
            ..
        })
    ));
    assert!(matches!(
        Disc::from_single(mem(vec![0; 2049])),
        Err(Error::BadField {
            field: "file size",
            ..
        })
    ));
}

#[test]
fn cue_with_audio_tracks_and_pregaps() {
    let iso = sample_iso();
    let data = synth::raw(&iso, 1);
    let n = iso.len() / 2048;
    let mut one = data.clone();
    one.extend(synth::audio(100, 1));
    one.extend(synth::audio(50, 2));
    let sheet = CueSheet::parse(&format!(
        "FILE \"game.bin\" BINARY\n  TRACK 01 MODE1/2352\n    INDEX 01 00:00:00\n  TRACK 02 AUDIO\n    INDEX 00 {}\n    INDEX 01 {}\n  TRACK 03 AUDIO\n    PREGAP 00:02:00\n    INDEX 01 {}\n",
        mmssff(n),
        mmssff(n + 10),
        mmssff(n + 100)
    ))
    .expect("sheet");
    let disc = Disc::from_sheet(&sheet, vec![mem(one.clone())]).expect("disc");
    let t = disc.tracks();
    assert_eq!(t.len(), 3);
    assert_eq!((t[0].start_lba, t[0].end_lba), (0, n as u32));
    assert_eq!(t[1].pregap_lba, n as u32);
    assert_eq!(t[1].start_lba, n as u32 + 10);
    assert_eq!(t[1].end_lba, n as u32 + 100);
    assert_eq!(t[2].pregap_lba, n as u32 + 100);
    assert_eq!(t[2].start_lba, n as u32 + 100 + 150);
    assert_eq!(disc.sector_count(), n as u32 + 100 + 150 + 50);
    let toc = disc.toc();
    assert_eq!((toc.first_track, toc.last_track), (1, 3));
    assert_eq!(toc.entries[0], (1, TrackKind::Mode1, FAD_OFFSET));
    assert_eq!(toc.entries[2].2, n as u32 + 250 + FAD_OFFSET);
    assert_eq!(toc.lead_out, disc.sector_count() + FAD_OFFSET);

    let mut raw = [0u8; RAW];
    disc.read_raw(t[1].start_lba, &mut raw).expect("audio");
    assert_eq!(&raw[..], &one[(n + 10) * RAW..(n + 11) * RAW]);
    disc.read_raw(t[1].pregap_lba, &mut raw)
        .expect("INDEX 00 audio");
    assert_eq!(&raw[..], &one[n * RAW..(n + 1) * RAW]);
    disc.read_raw(t[2].pregap_lba + 1, &mut raw)
        .expect("virtual pregap");
    assert!(raw.iter().all(|&b| b == 0));
    disc.read_raw(t[2].start_lba, &mut raw).expect("track 3");
    assert_eq!(&raw[..], &one[(n + 100) * RAW..(n + 101) * RAW]);

    let mut user = [0u8; USER];
    assert_eq!(
        disc.read_user(t[1].start_lba, &mut user),
        Err(Error::NotData(t[1].start_lba))
    );
    assert_eq!(
        disc.read_user(disc.sector_count(), &mut user),
        Err(Error::OutOfRange(i64::from(disc.sector_count())))
    );
    disc.read_user(16, &mut user).expect("data");
    assert_eq!(&user[1..6], b"CD001");
    assert!(Volume::mount(&disc).is_ok());
    assert_eq!(disc.track_at(n as u32 + 5).map(|t| t.number), Some(2));
}

fn mmssff(sectors: usize) -> String {
    format!(
        "{:02}:{:02}:{:02}",
        sectors / 4500,
        sectors / 75 % 60,
        sectors % 75
    )
}

#[test]
fn multi_file_cue_numbers_sectors_in_order() {
    let iso = sample_iso();
    let n = (iso.len() / 2048) as u32;
    let sheet = CueSheet::parse(
        "REM synthetic\nFILE \"d.bin\" BINARY\nTRACK 01 MODE1/2048\nINDEX 01 00:00:00\nFILE \"a.bin\" BINARY\nTRACK 02 AUDIO\nINDEX 01 00:00:00\nFILE \"b.bin\" BINARY\nTRACK 03 AUDIO\nINDEX 00 00:00:00\nINDEX 01 00:01:00\n",
    )
    .expect("sheet");
    let a = synth::audio(20, 3);
    let b = synth::audio(90, 4);
    let disc =
        Disc::from_sheet(&sheet, vec![mem(iso), mem(a.clone()), mem(b.clone())]).expect("disc");
    let t = disc.tracks();
    assert_eq!(t[1].start_lba, n);
    assert_eq!(t[2].pregap_lba, n + 20);
    assert_eq!(t[2].start_lba, n + 20 + 75);
    assert_eq!(t[2].file, 2);
    let mut raw = [0u8; RAW];
    disc.read_raw(n + 20 + 75, &mut raw).expect("read");
    assert_eq!(&raw[..], &b[75 * RAW..76 * RAW]);
    assert_eq!(disc.read_raw(0, &mut raw), Err(Error::NoRaw(0)));
    assert!(Header::read(&disc).is_ok());
    assert_eq!(
        Disc::from_sheet(&sheet, vec![mem(vec![])])
            .err()
            .map(|e| e.to_string()),
        Some("unsupported: 1 files given for 3 FILE lines".to_owned())
    );
}

#[test]
fn cue_errors_name_the_line() {
    let cases: &[(&str, &str)] = &[
        ("TRACK 01 AUDIO\n", "line 1"),
        (
            "FILE \"a\" BINARY\nTRACK 01 AUDIO\nINDEX 01 00:00:00\nINDEX 01 00:00:01\n",
            "must ascend",
        ),
        ("FILE \"a\" BINARY\nTRACK 01 AUDIO\nBOGUS\n", "line 3"),
        ("FILE \"a\" BINARY\nTRACK 01 AUDIO\n", "no INDEX 01"),
        (
            "FILE \"a\" BINARY\nTRACK 02 AUDIO\nINDEX 01 00:00:00\nTRACK 01 AUDIO\nINDEX 01 00:00:01\n",
            "out of order",
        ),
    ];
    for (text, want) in cases {
        let e = CueSheet::parse(text).expect_err(text).to_string();
        assert!(e.contains(want), "{text:?}: {e}");
    }
    assert!(matches!(
        CueSheet::parse("FILE \"a.wav\" WAVE\n"),
        Err(Error::Unsupported(_))
    ));
    assert!(matches!(
        CueSheet::parse("FILE \"a\" BINARY\nTRACK 01 MODE2/2336\n"),
        Err(Error::Unsupported(_))
    ));
}

#[test]
fn cue_msf_is_frame_exact_for_every_time() {
    let mut text = String::from("FILE \"a\" BINARY\n");
    let mut want = Vec::new();
    let flush = |text: &mut String, want: &mut Vec<u32>| {
        let sheet = CueSheet::parse(text).expect("sheet");
        let got: Vec<u32> = sheet.files[0]
            .tracks
            .iter()
            .map(|t| t.indexes[0].1)
            .collect();
        assert_eq!(&got, want);
        *text = String::from("FILE \"a\" BINARY\n");
        want.clear();
    };
    let mut track = 0;
    for m in 0..100u32 {
        for s in 0..60u32 {
            for f in 0..75u32 {
                track += 1;
                text.push_str(&format!(
                    "TRACK {track:02} AUDIO\nINDEX 01 {m:02}:{s:02}:{f:02}\n"
                ));
                want.push((m * 60 + s) * 75 + f);
                if track == 99 {
                    flush(&mut text, &mut want);
                    track = 0;
                }
            }
        }
    }
    if track > 0 {
        flush(&mut text, &mut want);
    }
}

#[test]
fn cue_track_beyond_the_file_is_rejected() {
    let sheet =
        CueSheet::parse("FILE \"a\" BINARY\nTRACK 01 AUDIO\nINDEX 01 00:10:00\n").expect("sheet");
    assert!(matches!(
        Disc::from_sheet(&sheet, vec![mem(synth::audio(5, 0))]),
        Err(Error::BadField {
            field: "track extent",
            ..
        })
    ));
}

#[test]
fn files_open_from_disk_and_chd_is_refused() {
    let dir = std::path::PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("saturn-formats-disk");
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).expect("scratch");
    let iso = sample_iso();
    let n = iso.len() / 2048;
    let mut bin = synth::raw(&iso, 1);
    bin.extend(synth::audio(30, 9));
    relift_cache::write_if_changed(&dir.join("disc.bin"), &bin).expect("bin");
    relift_cache::write_if_changed(
        &dir.join("disc.cue"),
        format!("FILE \"disc.bin\" BINARY\n TRACK 01 MODE1/2352\n  INDEX 01 00:00:00\n TRACK 02 AUDIO\n  INDEX 01 {}\n", mmssff(n)).as_bytes(),
    )
    .expect("cue");
    let disc = Disc::open(&dir.join("disc.cue")).expect("cue opens");
    assert_eq!(disc.tracks().len(), 2);
    assert!(Header::read(&disc).is_ok());
    let from_bin = Disc::open(&dir.join("disc.bin")).expect("bin opens");
    assert_eq!(from_bin.tracks().len(), 1);
    relift_cache::write_if_changed(&dir.join("x.iso"), &iso).expect("iso");
    assert!(Volume::mount(&Disc::open(&dir.join("x.iso")).expect("iso opens")).is_ok());
    relift_cache::write_if_changed(&dir.join("x.chd"), b"MComprHD").expect("chd");
    assert!(matches!(
        Disc::open(&dir.join("x.chd")),
        Err(Error::Unsupported(_))
    ));
    relift_cache::write_if_changed(
        &dir.join("esc.cue"),
        b"FILE \"../disc.bin\" BINARY\nTRACK 01 AUDIO\nINDEX 01 00:00:00\n",
    )
    .expect("cue");
    assert!(matches!(
        Disc::open(&dir.join("esc.cue")),
        Err(Error::Unsupported(_))
    ));
    assert!(matches!(
        Disc::open(&dir.join("missing.iso")),
        Err(Error::Io(..))
    ));
}

#[test]
fn system_area_is_sixteen_sectors() {
    let disc = Disc::from_iso_bytes(sample_iso()).expect("iso");
    let area = ip::system_area(&disc).expect("area");
    assert_eq!(area.len(), 16 * 2048);
    assert_eq!(&area[..16], ip::HARDWARE_ID);
}

#[test]
fn mode_two_form_two_is_raw_only() {
    let mut bin = synth::raw(&sample_iso(), 2);
    bin[18] = 0x20;
    bin[22] = 0x20;
    let disc = Disc::from_single(mem(bin)).expect("raw");
    let mut raw = [0; RAW];
    disc.read_raw(0, &mut raw).expect("raw still available");
    assert_eq!(raw[18], 0x20);
    assert!(
        matches!(disc.read_user(0, &mut [0; USER]), Err(Error::Unsupported(s)) if s.contains("Mode 2 form 2"))
    );
}

#[test]
fn an_invalid_extent_rejects_even_an_in_bounds_prefix() {
    let disc = Disc::from_iso_bytes(sample_iso()).expect("iso");
    let vol = Volume::mount(&disc).expect("mount");
    let mut first = vol.first_read_file().expect("first");
    assert_eq!(vol.read_range(&first, 0, 1).expect("prefix"), [0xAA]);
    first.extent = disc.sector_count() - 1;
    first.size = USER as u32 + 1;
    assert!(
        matches!(vol.read_range(&first, 0, 1), Err(Error::Iso(s)) if s.contains("extends past the end"))
    );
}

#[test]
fn tree_walk_refuses_the_entry_after_two_hundred_thousand() {
    let mut iso = synth::iso(&[], &[("X", b"x")]);
    let start = 18 * USER + 68;
    let record = iso[start..start + usize::from(iso[start])].to_vec();
    let sectors = 5001;
    iso.truncate(18 * USER);
    iso.resize((18 + sectors) * USER, 0);
    let size = (sectors * USER) as u32;
    let at = 16 * USER + 156 + 10;
    iso[at..at + 4].copy_from_slice(&size.to_le_bytes());
    iso[at + 4..at + 8].copy_from_slice(&size.to_be_bytes());
    for block in iso[18 * USER..].as_chunks_mut::<USER>().0 {
        for slot in block.chunks_exact_mut(record.len()).take(40) {
            slot.copy_from_slice(&record);
        }
    }
    let last = iso.len() - USER;
    iso[last + record.len()..].fill(0);
    let disc = Disc::from_iso_bytes(iso).expect("iso");
    let vol = Volume::mount(&disc).expect("mount");
    assert!(matches!(vol.walk(), Err(Error::Iso(s)) if s == "more than 200000 directory entries"));
}
