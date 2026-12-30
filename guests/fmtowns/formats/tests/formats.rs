//! The FM Towns readers against synthetic images.

use std::path::PathBuf;
use std::sync::Arc;

use relift_fmtowns_formats::ccd::CcdSheet;
use relift_fmtowns_formats::cue::CueSheet;
use relift_fmtowns_formats::disc::{RAW, SAMPLES_PER_SECTOR, USER};
use relift_fmtowns_formats::exe::{self, Executable, MpHeader, MzHeader, P3Header};
use relift_fmtowns_formats::inventory::{self, Class};
use relift_fmtowns_formats::ipl::{self, Ipl, SignatureAt};
use relift_fmtowns_formats::sector::{RawHeader, SectorMode};
use relift_fmtowns_formats::synth::{self, P3Spec};
use relift_fmtowns_formats::{
    Disc, Error, ImageFormat, Memory, Msf, SectorReader, Storage, TrackKind, Volume,
};

fn mem(v: Vec<u8>) -> Arc<dyn Storage> {
    Arc::new(Memory(v))
}

fn files() -> Vec<(&'static str, Vec<u8>)> {
    vec![
        ("TOWNS.EXP", synth::p3(&[0x90; 100], &P3Spec::default())),
        (
            "DOS/RUN.EXE",
            synth::mz(&[0xC3; 40], &[(1, 2), (3, 4)], (0, 0x10), (0x20, 0x100)),
        ),
        ("OLD.EXP", synth::mp(&[0x90; 70], 0x4000, 0x20)),
        (
            "BOUND.EXP",
            synth::bound(&synth::p3(&[1, 2, 3], &P3Spec::default())),
        ),
        ("TOOL.COM", vec![0xC3; 20]),
        ("DATA/LEVEL.DAT", vec![7; 3000]),
        ("JUNK.EXE", b"MZ\x01".to_vec()),
    ]
}

fn sample_iso() -> Vec<u8> {
    let f = files();
    let refs: Vec<(&str, &[u8])> = f.iter().map(|(n, d)| (*n, d.as_slice())).collect();
    synth::iso(&synth::ipl_sector(), &refs)
}

#[test]
fn msf_round_trips() {
    for lba in [0u32, 1, 74, 75, 4349, 4350, 333_000] {
        let m = Msf::from_lba(lba);
        assert_eq!(m.to_lba(), Some(lba));
        assert_eq!(Msf::from_bcd(m.to_bcd()), Some(m));
    }
    assert_eq!(Msf::from_lba(0).to_string(), "00:02:00");
    assert_eq!(
        Msf {
            minute: 0,
            second: 1,
            frame: 0
        }
        .to_lba(),
        None
    );
    assert_eq!(
        Msf {
            minute: 0,
            second: 61,
            frame: 0
        }
        .to_lba(),
        None
    );
    assert_eq!(Msf::from_bcd([0x1A, 0, 0]), None);
}

#[test]
fn iso_image_opens_and_lists() {
    let disc = Disc::from_iso_bytes(sample_iso()).expect("iso");
    assert_eq!(disc.format(), ImageFormat::Iso);
    assert_eq!(disc.tracks().len(), 1);
    let vol = Volume::mount(&disc).expect("volume");
    assert_eq!(vol.id, "SYNTH_TOWNS");
    let all = vol.walk().expect("walk");
    assert!(all.iter().any(|(p, _)| p == "/DATA/LEVEL.DAT"));
    let e = vol.lookup("data/level.dat").expect("lookup");
    assert_eq!(vol.read_file(&e).expect("read"), vec![7; 3000]);
    assert_eq!(vol.read_range(&e, 2040, 20).expect("range").len(), 20);
    assert_eq!(vol.read_range(&e, 2990, 100).expect("tail").len(), 10);
    assert!(vol.read_range(&e, 5000, 10).expect("past").is_empty());
    assert!(matches!(vol.lookup("NOPE"), Err(Error::NotFound(_))));
}

#[test]
fn ipl_is_found_at_both_places() {
    let disc = Disc::from_iso_bytes(sample_iso()).expect("iso");
    let i = Ipl::read(&disc).expect("ipl");
    assert_eq!(i.signature, Some(SignatureAt::Start));
    assert_eq!(i.entry(), Some((0xB000, 4)));
    assert_eq!(i.entry_address(), Some(0xB_0004));
    assert_eq!(&i.code()[..4], &[0xFA, 0xF4, 0xEB, 0xFD]);
    assert_eq!(i.bytes.len(), 2048);
    let j = Ipl::parse(&synth::ipl_sector_after_jump());
    assert_eq!(j.signature, Some(SignatureAt::AfterJump));
    assert_eq!(j.entry(), Some((0xB000, 0)));
    assert_eq!(&j.code()[..3], &[0xEB, 0x04, 0x90]);
    let none = Ipl::parse(&[0u8; 2048]);
    assert!(!none.is_bootable());
    assert_eq!(none.entry(), None);
    assert!(!Ipl::parse(b"IP").is_bootable());
    assert_eq!(ipl::LOAD_ADDRESS, u32::from(ipl::LOAD_SEGMENT) << 4);
}

#[test]
fn cue_two_files_with_pregap_and_audio() {
    let iso = sample_iso();
    let set = synth::cue_two_files(&iso, 20);
    let sheet = CueSheet::parse(&set.cue).expect("cue");
    let disc = Disc::from_sheet(
        &sheet,
        set.files.iter().map(|(_, d)| mem(d.clone())).collect(),
    )
    .expect("disc");
    let n = (iso.len() / 2048) as u32;
    let t = disc.tracks();
    assert_eq!(
        (t[0].kind, t[0].start_lba, t[0].end_lba),
        (TrackKind::Mode1, 0, n)
    );
    assert_eq!(t[1].kind, TrackKind::Audio);
    assert_eq!(t[1].pregap_lba, n);
    assert_eq!(t[1].start_lba, n + 150);
    assert_eq!(t[1].end_lba, n + 170);
    assert_eq!(disc.sector_count(), n + 170);
    assert!(disc.read_user(n, &mut [0u8; USER]).is_err());
    let mut raw = [1u8; RAW];
    disc.read_raw(n + 3, &mut raw).expect("pregap is silence");
    assert!(raw.iter().all(|&b| b == 0));
    assert_eq!(disc.lead_out(), Msf::from_lba(n + 170));
    assert_eq!(
        Ipl::read(&disc).expect("ipl").signature,
        Some(SignatureAt::Start)
    );
    let vol = Volume::mount(&disc).expect("vol");
    let e = vol.lookup("TOOL.COM").expect("com");
    assert_eq!(vol.read_file(&e).expect("read"), vec![0xC3; 20]);
    assert_eq!(disc.sector_mode(0).expect("mode"), Some(SectorMode::Mode1));
}

#[test]
fn cue_one_file_with_index_zero() {
    let iso = sample_iso();
    let set = synth::cue_one_file(&iso, 10);
    let sheet = CueSheet::parse(&set.cue).expect("cue");
    let disc = Disc::from_sheet(&sheet, vec![mem(set.files[0].1.clone())]).expect("disc");
    let n = (iso.len() / 2048) as u32;
    let a = &disc.tracks()[1];
    assert_eq!(a.pregap_lba, n);
    assert_eq!(a.start_lba, n + 150);
    assert_eq!(a.sectors(), 10);
}

#[test]
fn cue_cooked_and_mode2_use_the_same_volume() {
    let iso = sample_iso();
    for (mode, bytes) in [
        ("MODE1/2048", iso.clone()),
        ("MODE2/2352", synth::raw(&iso, 2)),
    ] {
        let text = format!("FILE \"data.bin\" BINARY\n TRACK 01 {mode}\n INDEX 01 00:00:00\n");
        let sheet = CueSheet::parse(&text).expect("sheet");
        let disc = Disc::from_sheet(&sheet, vec![mem(bytes)]).expect("track");
        assert_eq!(Volume::mount(&disc).expect("volume").id, "SYNTH_TOWNS");
    }
}

#[test]
fn mode2_raw_sectors_read_user_data() {
    let iso = sample_iso();
    let bin = synth::raw(&iso, 2);
    let disc = Disc::from_single(mem(bin)).expect("raw");
    assert_eq!(disc.format(), ImageFormat::RawBin);
    assert_eq!(disc.tracks()[0].kind, TrackKind::Mode2);
    assert_eq!(
        disc.sector_mode(0).expect("m"),
        Some(SectorMode::Mode2Form1)
    );
    let vol = Volume::mount(&disc).expect("vol");
    assert_eq!(vol.id, "SYNTH_TOWNS");
    let mut bin = synth::raw(&iso, 2);
    bin[18] = 0x20;
    let form2 = Disc::from_single(mem(bin)).expect("raw");
    assert_eq!(
        form2.sector_mode(0).expect("m"),
        Some(SectorMode::Mode2Form2)
    );
    assert!(matches!(
        form2.read_user(0, &mut [0u8; USER]),
        Err(Error::Unsupported(_))
    ));
}

#[test]
fn raw_header_decodes() {
    let bin = synth::raw(&sample_iso(), 1);
    let h = RawHeader::parse(&bin[2352..2352 + 24]).expect("header");
    assert_eq!(h.mode, SectorMode::Mode1);
    assert_eq!(h.msf, Some(Msf::from_lba(1)));
    assert!(RawHeader::parse(&[0u8; 24]).is_none());
    let mut bad = bin[..24].to_vec();
    bad[15] = 9;
    assert!(RawHeader::parse(&bad).is_none());
}

#[test]
fn audio_samples_read_by_track() {
    let iso = sample_iso();
    let set = synth::cue_two_files(&iso, 4);
    let sheet = CueSheet::parse(&set.cue).expect("cue");
    let disc = Disc::from_sheet(
        &sheet,
        set.files.iter().map(|(_, d)| mem(d.clone())).collect(),
    )
    .expect("disc");
    let raw = synth::audio(4, 3);
    let mut out = [[0i16; 2]; 4];
    let got = disc
        .read_audio(2, SAMPLES_PER_SECTOR as u64 - 2, &mut out)
        .expect("audio");
    assert_eq!(got, 4);
    let base = (SAMPLES_PER_SECTOR - 2) * 4;
    assert_eq!(
        out[0],
        [
            i16::from_le_bytes([raw[base], raw[base + 1]]),
            i16::from_le_bytes([raw[base + 2], raw[base + 3]]),
        ]
    );
    assert_eq!(
        out[2],
        [
            i16::from_le_bytes([raw[RAW], raw[RAW + 1]]),
            i16::from_le_bytes([raw[RAW + 2], raw[RAW + 3]]),
        ]
    );
    let mut all = vec![[0i16; 2]; 4 * SAMPLES_PER_SECTOR + 10];
    assert_eq!(
        disc.read_audio(2, 0, &mut all).expect("all"),
        4 * SAMPLES_PER_SECTOR
    );
    assert!(matches!(
        disc.read_audio(1, 0, &mut out),
        Err(Error::NotAudio(1))
    ));
    assert!(matches!(
        disc.read_audio(9, 0, &mut out),
        Err(Error::NoTrack(9))
    ));
}

#[test]
fn ccd_set_with_sub_channel() {
    let iso = sample_iso();
    let set = synth::ccd_set(&iso, 6, true);
    let sheet = CcdSheet::parse(&set.ccd).expect("ccd");
    assert_eq!(sheet.entries.len(), 5);
    assert_eq!(sheet.tracks.len(), 2);
    assert!(sheet.entry(1).expect("t1").is_data());
    assert!(!sheet.entry(2).expect("t2").is_data());
    let disc =
        Disc::from_ccd(&sheet, mem(set.img.clone()), set.sub.clone().map(mem)).expect("disc");
    let n = (iso.len() / 2048) as u32;
    assert_eq!(disc.format(), ImageFormat::CloneCd);
    assert_eq!(disc.tracks()[0].kind, TrackKind::Mode1);
    assert_eq!(disc.tracks()[1].start_lba, n);
    assert_eq!(disc.tracks()[1].sectors(), 6);
    assert!(disc.has_subchannel());
    let q = disc.sub_q(n + 2).expect("q").expect("some");
    assert_eq!((q.track, q.index, q.control, q.adr), (2, 1, 0, 1));
    assert_eq!(q.relative, Some(Msf::from_frames(2)));
    assert_eq!(q.absolute, Some(Msf::from_lba(n + 2)));
    assert!(q.crc_ok);
    let q0 = disc.sub_q(0).expect("q").expect("some");
    assert_eq!((q0.track, q0.control), (1, 4));
    assert!(disc.sub_q(n + 6).is_err());
    assert_eq!(
        Ipl::read(&disc).expect("ipl").signature,
        Some(SignatureAt::Start)
    );
    let no_sub = synth::ccd_set(&iso, 6, false);
    let plain = Disc::from_ccd(&sheet, mem(no_sub.img), None).expect("disc");
    assert!(!plain.has_subchannel());
    assert_eq!(plain.sub_q(0).expect("q"), None);
    let short = Disc::from_ccd(&sheet, mem(set.img), Some(mem(vec![0; 96])));
    assert!(matches!(
        short,
        Err(Error::BadField {
            field: "sub-channel size",
            ..
        })
    ));
}

#[test]
fn ccd_errors_are_clear() {
    assert!(matches!(
        CcdSheet::parse("[Disc]\nSessions=1\n"),
        Err(Error::Ccd { .. })
    ));
    assert!(matches!(
        CcdSheet::parse("[CloneCD]\nVersion=3\n[Entry 0\n"),
        Err(Error::Ccd { line: 3, .. })
    ));
    assert!(matches!(
        CcdSheet::parse("[CloneCD]\nVersion=x\n"),
        Err(Error::Ccd { line: 2, .. })
    ));
    assert!(matches!(
        CcdSheet::parse("[CloneCD]\nVersion 3\n"),
        Err(Error::Ccd { line: 2, .. })
    ));
    let scrambled = CcdSheet::parse("[CloneCD]\n[Disc]\nDataTracksScrambled=1\n").expect("p");
    assert!(matches!(scrambled.to_cue(), Err(Error::Unsupported(_))));
    let none = CcdSheet::parse("[CloneCD]\nVersion=3\n").expect("p");
    assert!(none.to_cue().is_err());
    let dup = "[CloneCD]\n[TRACK 1]\nMODE=1\n[TRACK 1]\n";
    assert!(CcdSheet::parse(dup).is_err());
}

#[test]
fn mz_header_fields() {
    let b = synth::mz(&[0xC3; 40], &[(1, 2), (3, 4)], (0x12, 0x34), (0x56, 0x78));
    let Some(Executable::Mz(m)) = Executable::from_bytes(&b, "RUN.EXE").expect("mz") else {
        panic!("mz");
    };
    assert_eq!(m.entry(), (0x12, 0x34));
    assert_eq!(m.stack(), (0x56, 0x78));
    assert_eq!(m.relocs, vec![(1, 2), (3, 4)]);
    assert_eq!(m.header_bytes(), 48);
    assert_eq!(m.image_size() as usize, b.len());
    assert_eq!(m.load_size(), 40);
    assert!(m.extender.is_none());
    assert!(MzHeader::parse(&b[..10]).is_err());
}

#[test]
fn mp_header_fields() {
    let b = synth::mp(&[0x90; 70], 0x4000, 0x20);
    let h = MpHeader::parse(&b).expect("mp");
    assert_eq!((h.esp, h.eip), (0x4000, 0x20));
    assert_eq!(
        (h.relocations.0, h.relocations.1, h.trailer.1),
        (0, 0x1E, 1)
    );
    assert_eq!(h.header_bytes(), 32);
    assert_eq!(h.image_size() as usize, b.len());
    assert_eq!(h.load_size(), 70);
    assert!(matches!(
        MpHeader::parse(&b[..20]),
        Err(Error::Truncated { .. })
    ));
}

#[test]
fn p3_header_fields() {
    let spec = P3Spec {
        eip: 0x1234,
        esp: 0x9000,
        format_level: 2,
        packed: true,
        min_extra: 0x2000,
        max_extra: 0x8000,
    };
    let b = synth::p3(&[0x90; 100], &spec);
    let h = P3Header::parse(&b).expect("p3");
    assert_eq!((h.eip, h.esp, h.cs, h.ss), (0x1234, 0x9000, 0x0F, 0x17));
    assert_eq!((h.min_extra, h.max_extra), (0x2000, 0x8000));
    assert!(h.is_packed() && !h.is_flat());
    assert_eq!((h.header_size, h.file_size as usize), (0x80, b.len()));
    assert_eq!((h.load.offset, h.load.size), (0x98, 100));
    assert_eq!(h.stack_size, 0x4000);
    let r = h.rtp_block.as_ref().expect("rtp");
    assert_eq!(r.paragraphs, (0x10, 0x20));
    assert_eq!(r.buffer_kib, (4, 8));
    assert_eq!((r.stacks, r.buffers), ((2, 0x400), 1));
    h.check_extents(b.len() as u64).expect("fits");
    assert!(h.check_extents(0x90).is_err());
    let mut bad = b.clone();
    bad[2] = 7;
    assert!(matches!(
        P3Header::parse(&bad),
        Err(Error::BadField {
            field: "format level",
            ..
        })
    ));
    assert_eq!(exe::P3_SIZE, 0x80);
}

#[test]
fn bound_extender_is_found_behind_the_stub() {
    let b = synth::bound(&synth::p3(&[1, 2, 3], &P3Spec::default()));
    let Some(Executable::Mz(m)) = Executable::from_bytes(&b, "X.EXP").expect("mz") else {
        panic!("mz");
    };
    assert_eq!(m.extender_offset, 512);
    assert!(matches!(m.extender.as_deref(), Some(Executable::P3(_))));
    assert_eq!(
        Executable::from_bytes(&b, "X.EXP")
            .expect("e")
            .expect("some")
            .kind(),
        "mz+p3"
    );
}

#[test]
fn inventory_classifies_every_file() {
    let disc = Disc::from_iso_bytes(sample_iso()).expect("iso");
    let vol = Volume::mount(&disc).expect("vol");
    let items = inventory::inventory(&vol).expect("inv");
    let class = |p: &str| items.iter().find(|i| i.path == p).expect(p).class;
    assert_eq!(class("/TOWNS.EXP"), Class::P3);
    assert_eq!(class("/DOS/RUN.EXE"), Class::Mz);
    assert_eq!(class("/OLD.EXP"), Class::Mp);
    assert_eq!(class("/BOUND.EXP"), Class::P3);
    assert_eq!(class("/TOOL.COM"), Class::Com);
    assert_eq!(class("/DATA/LEVEL.DAT"), Class::Other);
    let bound = items.iter().find(|i| i.path == "/BOUND.EXP").expect("b");
    assert!(bound.bound);
    let junk = items.iter().find(|i| i.path == "/JUNK.EXE").expect("j");
    assert_eq!(junk.class, Class::Other);
    assert!(junk.problem.is_some());
    assert_eq!(items.len(), 7);
}

#[test]
fn malformed_inputs_never_panic() {
    let good_iso = sample_iso();
    for cut in [
        0,
        1,
        100,
        2047,
        2048,
        16 * 2048,
        16 * 2048 + 6,
        17 * 2048,
        19 * 2048 + 50,
    ] {
        if let Ok(d) = Disc::from_iso_bytes(good_iso[..cut.min(good_iso.len())].to_vec()) {
            let _ = Ipl::read(&d);
            if let Ok(v) = Volume::mount(&d) {
                let _ = inventory::inventory(&v);
            }
        }
    }
    let mut seed = 0x1234_5678u32;
    let mut rnd = || {
        seed ^= seed << 13;
        seed ^= seed >> 17;
        seed ^= seed << 5;
        seed
    };
    let samples = [
        synth::mz(&[1; 30], &[(1, 2)], (1, 2), (3, 4)),
        synth::mp(&[1; 30], 1, 2),
        synth::p3(&[1; 30], &P3Spec::default()),
        synth::bound(&synth::p3(&[1; 30], &P3Spec::default())),
    ];
    for s in &samples {
        for _ in 0..400 {
            let mut b = s.clone();
            for _ in 0..4 {
                let i = rnd() as usize % b.len();
                b[i] = rnd() as u8;
            }
            let cut = rnd() as usize % (b.len() + 1);
            let _ = Executable::from_bytes(&b[..cut], "X.EXP");
            let _ = Executable::from_bytes(&b, "X.EXP");
        }
    }
    let ccd = synth::ccd_set(&good_iso, 2, false).ccd;
    for _ in 0..400 {
        let mut b = ccd.clone().into_bytes();
        for _ in 0..3 {
            let i = rnd() as usize % b.len();
            b[i] = (rnd() as u8) % 128;
        }
        let text = String::from_utf8_lossy(&b).into_owned();
        if let Ok(sheet) = CcdSheet::parse(&text) {
            let _ = sheet.to_cue();
        }
    }
    for junk in [
        "",
        "\0\0",
        "FILE",
        "FILE \"a\" BINARY\nTRACK 1 AUDIO\n",
        "TRACK 01 AUDIO\nINDEX 01 99:99:99",
    ] {
        let _ = CueSheet::parse(junk);
    }
    let mut dir = good_iso.clone();
    dir[18 * 2048 + 2..18 * 2048 + 6].copy_from_slice(&[0xFF; 4]);
    if let Ok(d) = Disc::from_iso_bytes(dir)
        && let Ok(v) = Volume::mount(&d)
    {
        let _ = v.walk();
    }
    let mut huge = good_iso.clone();
    let root = 18 * 2048;
    let first_file = root + 68;
    huge[first_file + 10..first_file + 14].copy_from_slice(&0x7FFF_0000u32.to_le_bytes());
    if let Ok(d) = Disc::from_iso_bytes(huge)
        && let Ok(v) = Volume::mount(&d)
    {
        for (_, e) in v.walk().unwrap_or_default() {
            let _ = v.read_file(&e);
        }
    }
}

#[test]
fn files_open_from_disk() {
    let dir = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("fmtowns-formats-disk");
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).expect("scratch");
    let iso = sample_iso();
    let w = |n: &str, d: &[u8]| relift_cache::write_if_changed(&dir.join(n), d).expect(n);
    let set = synth::cue_two_files(&iso, 5);
    for (n, d) in &set.files {
        w(n, d);
    }
    w("disc.cue", set.cue.as_bytes());
    let disc = Disc::open(&dir.join("disc.cue")).expect("cue");
    assert_eq!(disc.tracks().len(), 2);
    let ccd = synth::ccd_set(&iso, 5, true);
    w("set.ccd", ccd.ccd.as_bytes());
    w("set.img", &ccd.img);
    w("set.sub", ccd.sub.as_deref().expect("sub"));
    let c = Disc::open(&dir.join("set.ccd")).expect("ccd");
    assert!(c.has_subchannel());
    let c2 = Disc::open(&dir.join("set.img")).expect("img via ccd");
    assert_eq!(c2.format(), ImageFormat::CloneCd);
    w("x.iso", &iso);
    assert!(Volume::mount(&Disc::open(&dir.join("x.iso")).expect("iso")).is_ok());
    w("x.chd", b"MComprHD");
    assert!(matches!(
        Disc::open(&dir.join("x.chd")),
        Err(Error::Unsupported(_))
    ));
    w(
        "esc.cue",
        b"FILE \"../disc.bin\" BINARY\nTRACK 01 AUDIO\nINDEX 01 00:00:00\n",
    );
    assert!(matches!(
        Disc::open(&dir.join("esc.cue")),
        Err(Error::Unsupported(_))
    ));
    assert!(matches!(
        Disc::open(&dir.join("missing.iso")),
        Err(Error::Io(..))
    ));
    w("lonely.ccd", ccd.ccd.as_bytes());
    assert!(matches!(
        Disc::open(&dir.join("lonely.ccd")),
        Err(Error::NotFound(_))
    ));
}
