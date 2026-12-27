//! Disc images against synthetic data: CUE sheets, ISO and BIN, CHD, ISO 9660
//! and the Sega header.

use std::sync::Arc;

use relift_cache::write_if_changed;
use relift_segacd_formats::boot::{BootHeader, DiscKind, Region};
use relift_segacd_formats::disc::TrackKind;
use relift_segacd_formats::{
    ByteSource, Disc, Error, Iso, LEAD_IN, Msf, RAW_SIZE, SYNC, USER_SIZE, cue,
};

fn user(seed: u8) -> [u8; USER_SIZE] {
    let mut s = [0u8; USER_SIZE];
    for (i, b) in s.iter_mut().enumerate() {
        *b = seed.wrapping_add(i as u8).wrapping_mul(3);
    }
    s
}

fn raw_mode1(lba: u32, data: &[u8; USER_SIZE]) -> Vec<u8> {
    let mut s = vec![0u8; RAW_SIZE];
    s[..12].copy_from_slice(&SYNC);
    s[12..15].copy_from_slice(&Msf::from_lba(lba).bcd());
    s[15] = 1;
    s[16..16 + USER_SIZE].copy_from_slice(data);
    s[16 + USER_SIZE..].fill(0xEE);
    s
}

fn raw_mode2(lba: u32, data: &[u8; USER_SIZE]) -> Vec<u8> {
    let mut s = vec![0u8; RAW_SIZE];
    s[..12].copy_from_slice(&SYNC);
    s[12..15].copy_from_slice(&Msf::from_lba(lba).bcd());
    s[15] = 2;
    s[18] = 0x08;
    s[22] = 0x08;
    s[24..24 + USER_SIZE].copy_from_slice(data);
    s
}

fn audio_sector(seed: i16) -> Vec<u8> {
    let mut s = Vec::with_capacity(RAW_SIZE);
    for i in 0..588i16 {
        s.extend_from_slice(&(seed + i).to_le_bytes());
        s.extend_from_slice(&(-seed - i).to_le_bytes());
    }
    s
}

fn src(bytes: Vec<u8>) -> Arc<dyn ByteSource> {
    Arc::new(bytes)
}

#[test]
fn msf_and_lba_agree_with_the_lead_in() {
    assert_eq!(LEAD_IN, 150);
    assert_eq!(Msf::from_lba(0).to_string(), "00:02:00");
    assert_eq!(Msf::from_lba(75 * 60).to_string(), "01:02:00");
    for lba in [0, 1, 74, 75, 4499, 4500, 333_000] {
        assert_eq!(Msf::from_lba(lba).to_lba(), Some(lba));
    }
    assert_eq!(Msf::parse("00:01:74").unwrap().to_lba(), None);
    assert_eq!(Msf::parse("12:34:56").unwrap().bcd(), [0x12, 0x34, 0x56]);
    assert_eq!(
        Msf::parse("01:02:03").unwrap().absolute(),
        60 * 75 + 2 * 75 + 3
    );
    assert!(Msf::parse("00:60:00").is_err());
    assert!(Msf::parse("00:00:75").is_err());
    assert!(Msf::parse("00:00").is_err());
}

#[test]
fn cooked_iso_reads_and_synthesizes_raw_sectors() {
    let mut img = Vec::new();
    for n in 0..4u8 {
        img.extend_from_slice(&user(n));
    }
    let disc = Disc::from_image(src(img)).unwrap();
    assert_eq!(disc.tracks().len(), 1);
    assert_eq!(disc.tracks()[0].kind, TrackKind::Mode1);
    assert_eq!(disc.lead_out(), 4);
    assert_eq!(disc.read_sector(2).unwrap(), user(2));
    let raw = disc.read_raw(2).unwrap();
    assert_eq!(raw[..12], SYNC);
    assert_eq!(raw[12..16], [0x00, 0x02, 0x02, 1]);
    assert_eq!(raw[16..16 + USER_SIZE], user(2));
    assert!(raw[16 + USER_SIZE..].iter().all(|&b| b == 0));
    assert!(matches!(disc.read_sector(4), Err(Error::OutOfRange(4))));
    let toc = disc.toc();
    assert_eq!((toc.first(), toc.last()), (1, 1));
    assert_eq!(toc.lead_out_msf.to_string(), "00:02:04");
}

#[test]
fn raw_mode1_bin_keeps_its_bytes() {
    let mut img = Vec::new();
    for n in 0..3u32 {
        img.extend(raw_mode1(n, &user(n as u8)));
    }
    let disc = Disc::from_image(src(img.clone())).unwrap();
    assert_eq!(disc.tracks()[0].kind, TrackKind::Mode1);
    assert_eq!(disc.read_sector(1).unwrap(), user(1));
    assert_eq!(
        disc.read_raw(1).unwrap().to_vec(),
        img[RAW_SIZE..2 * RAW_SIZE]
    );
}

#[test]
fn raw_mode2_reads_form_one_data() {
    let mut img = Vec::new();
    for n in 0..2u32 {
        img.extend(raw_mode2(n, &user(n as u8 + 9)));
    }
    let disc = Disc::from_image(src(img)).unwrap();
    assert_eq!(disc.tracks()[0].kind, TrackKind::Mode2);
    assert_eq!(disc.read_sector(1).unwrap(), user(10));
}

#[test]
fn headerless_raw_image_is_audio() {
    let mut img = audio_sector(5);
    img.extend(audio_sector(900));
    let disc = Disc::from_image(src(img)).unwrap();
    assert_eq!(disc.tracks()[0].kind, TrackKind::Audio);
    assert!(matches!(disc.read_sector(0), Err(Error::NotData(0))));
    let pcm = disc.read_audio(1).unwrap();
    assert_eq!(pcm[0], [900, -900]);
    assert_eq!(pcm[587], [1487, -1487]);
}

#[test]
fn unknown_sizes_are_rejected() {
    assert!(matches!(
        Disc::from_image(src(vec![0; 1000])),
        Err(Error::UnknownFormat)
    ));
}

fn two_file_cue(data_tracks: &str) -> (String, Vec<(&'static str, Vec<u8>)>) {
    let mut data = Vec::new();
    for n in 0..6u32 {
        data.extend(raw_mode1(n, &user(n as u8)));
    }
    let mut a1 = Vec::new();
    for n in 0..5i16 {
        a1.extend(audio_sector(n * 10));
    }
    let mut a2 = Vec::new();
    for n in 0..3i16 {
        a2.extend(audio_sector(1000 + n));
    }
    let text = format!(
        "{data_tracks}FILE \"a1.bin\" BINARY\n  TRACK 02 AUDIO\n    INDEX 00 00:00:00\n    INDEX 01 00:00:02\nFILE \"a2.bin\" BINARY\n  TRACK 03 AUDIO\n    PREGAP 00:00:03\n    INDEX 01 00:00:00\n    POSTGAP 00:00:01\n"
    );
    (
        text,
        vec![("data.bin", data), ("a1.bin", a1), ("a2.bin", a2)],
    )
}

fn open_with(text: &str, files: Vec<(&'static str, Vec<u8>)>) -> Result<Disc, Error> {
    cue::parse(text, &mut |name| {
        files
            .iter()
            .find(|(n, _)| *n == name)
            .map(|(_, b)| src(b.clone()))
            .ok_or_else(|| Error::Cue(format!("no file {name}")))
    })
}

#[test]
fn multi_file_cue_lays_out_pregaps_and_indexes() {
    let (text, files) =
        two_file_cue("FILE \"data.bin\" BINARY\n  TRACK 01 MODE1/2352\n    INDEX 01 00:00:00\n");
    let disc = open_with(&text, files).unwrap();
    let t = disc.tracks();
    assert_eq!(t.len(), 3);
    assert_eq!((t[0].start, t[0].length), (0, 6));
    assert_eq!((t[1].index0, t[1].start, t[1].length), (Some(6), 8, 3));
    assert_eq!(t[2].pregap, 3);
    assert_eq!((t[2].start, t[2].length, t[2].postgap), (14, 4, 1));
    assert_eq!(disc.lead_out(), 6 + 5 + 3 + 3 + 1);
    assert_eq!(disc.track_at(9).unwrap().number, 2);
    assert_eq!(disc.track(3).unwrap().kind, TrackKind::Audio);
    assert_eq!(disc.read_sector(4).unwrap(), user(4));
    assert_eq!(disc.read_audio(8).unwrap()[0], [20, -20]);
    assert_eq!(disc.read_audio(7).unwrap()[0], [10, -10]);
    assert_eq!(disc.read_audio(12).unwrap()[0], [0, 0]);
    assert_eq!(disc.read_audio(14).unwrap()[0], [1000, -1000]);
    assert_eq!(disc.read_audio(17).unwrap()[0], [0, 0]);
    assert!(disc.read_audio(18).is_err());
    assert_eq!(disc.toc().entries[1].msf, Msf::from_lba(8));
}

#[test]
fn cue_mode1_2048_and_mode2_2352_tracks() {
    let mut cooked = Vec::new();
    for n in 0..3u8 {
        cooked.extend_from_slice(&user(n));
    }
    let text = "FILE \"c.iso\" BINARY\n TRACK 01 MODE1/2048\n  INDEX 01 00:00:00\n";
    let disc = open_with(text, vec![("c.iso", cooked)]).unwrap();
    assert_eq!(disc.lead_out(), 3);
    assert_eq!(disc.read_sector(2).unwrap(), user(2));
    assert_eq!(disc.read_raw(0).unwrap()[15], 1);

    let m2: Vec<u8> = (0..2u32)
        .flat_map(|n| raw_mode2(n, &user(40 + n as u8)))
        .collect();
    let text = "FILE \"m.bin\" BINARY\n TRACK 01 MODE2/2352\n  INDEX 01 00:00:00\n";
    let disc = open_with(text, vec![("m.bin", m2)]).unwrap();
    assert_eq!(disc.tracks()[0].kind, TrackKind::Mode2);
    assert_eq!(disc.read_sector(1).unwrap(), user(41));
    assert_eq!(disc.read_raw(1).unwrap()[15], 2);
}

#[test]
fn single_file_cue_with_data_and_audio() {
    let mut bin: Vec<u8> = (0..2u32)
        .flat_map(|n| raw_mode1(n, &user(n as u8)))
        .collect();
    bin.extend(audio_sector(7));
    bin.extend(audio_sector(8));
    let text = "FILE \"x.bin\" BINARY\n TRACK 01 MODE1/2352\n  INDEX 01 00:00:00\n TRACK 02 AUDIO\n  INDEX 00 00:00:02\n  INDEX 01 00:00:03\n";
    let disc = open_with(text, vec![("x.bin", bin)]).unwrap();
    let t = disc.tracks();
    assert_eq!((t[0].start, t[0].length), (0, 2));
    assert_eq!((t[1].index0, t[1].start, t[1].length), (Some(2), 3, 1));
    assert_eq!(disc.lead_out(), 4);
    assert_eq!(disc.read_audio(3).unwrap()[0], [8, -8]);
}

#[test]
fn big_endian_audio_files_are_swapped() {
    let mut be = audio_sector(0x0102);
    for pair in be.as_chunks_mut::<2>().0 {
        pair.swap(0, 1);
    }
    let text = "FILE \"b.raw\" MOTOROLA\n TRACK 01 AUDIO\n  INDEX 01 00:00:00\n";
    let disc = open_with(text, vec![("b.raw", be)]).unwrap();
    assert_eq!(disc.read_audio(0).unwrap()[0], [0x0102, -0x0102]);
}

#[test]
fn bad_cue_sheets_are_errors() {
    let f = vec![("x.bin", vec![0u8; RAW_SIZE])];
    let text = "FILE \"x.bin\" BINARY\n TRACK 01 CDG\n  INDEX 01 00:00:00\n";
    assert!(matches!(
        open_with(text, f.clone()),
        Err(Error::UnsupportedTrack(_))
    ));
    let text = "FILE \"x.bin\" BINARY\n TRACK 01 AUDIO\n  INDEX 00 00:00:00\n";
    assert!(matches!(
        open_with(text, f.clone()),
        Err(Error::MissingIndex(1))
    ));
    let text = "FILE \"x.bin\" BINARY\n TRACK 01 AUDIO\n  INDEX 01 00:00:09\n";
    assert!(matches!(open_with(text, f.clone()), Err(Error::Cue(_))));
    let text = "FILE \"x.bin\" BINARY\n TRACK 01 AUDIO\n  INDEX 01 00:00:00\n TRACK 02 MODE1/2048\n  INDEX 01 00:00:00\n";
    assert!(matches!(
        open_with(text, f.clone()),
        Err(Error::MixedSectorSizes)
    ));
    assert!(matches!(open_with("", f), Err(Error::NoTracks)));
}

fn both32(v: u32) -> [u8; 8] {
    let mut o = [0u8; 8];
    o[..4].copy_from_slice(&v.to_le_bytes());
    o[4..].copy_from_slice(&v.to_be_bytes());
    o
}

fn dir_record(extent: u32, size: u32, dir: bool, id: &[u8]) -> Vec<u8> {
    let len = (33 + id.len() + (id.len() + 1) % 2) as u8;
    let mut r = vec![0u8; len as usize];
    r[0] = len;
    r[2..10].copy_from_slice(&both32(extent));
    r[10..18].copy_from_slice(&both32(size));
    r[18..25].copy_from_slice(&[126, 1, 1, 0, 0, 0, 0]);
    r[25] = if dir { 2 } else { 0 };
    r[28..32].copy_from_slice(&[1, 0, 0, 1]);
    r[32] = id.len() as u8;
    r[33..33 + id.len()].copy_from_slice(id);
    r
}

fn pad(s: &mut [u8], at: usize, text: &str) {
    s[at..]
        .iter_mut()
        .take(text.len())
        .zip(text.bytes())
        .for_each(|(d, b)| *d = b);
}

fn volume(files: &[(&str, &[u8])]) -> Vec<[u8; USER_SIZE]> {
    let mut sectors = vec![[0u8; USER_SIZE]; 20];
    let mut root = Vec::new();
    root.extend(dir_record(18, 2048, true, &[0]));
    root.extend(dir_record(18, 2048, true, &[1]));
    root.extend(dir_record(19, 2048, true, b"DATA"));
    let mut sub = Vec::new();
    sub.extend(dir_record(19, 2048, true, &[0]));
    sub.extend(dir_record(18, 2048, true, &[1]));
    let mut next = 20u32;
    for (i, (name, body)) in files.iter().enumerate() {
        let rec = dir_record(
            next,
            body.len() as u32,
            false,
            format!("{name};1").as_bytes(),
        );
        if i == 0 {
            root.extend(rec);
        } else {
            sub.extend(rec);
        }
        for chunk in body.chunks(USER_SIZE) {
            let mut s = [0u8; USER_SIZE];
            s[..chunk.len()].copy_from_slice(chunk);
            sectors.push(s);
            next += 1;
        }
    }
    sectors[18][..root.len()].copy_from_slice(&root);
    sectors[19][..sub.len()].copy_from_slice(&sub);
    let mut pvd = [0u8; USER_SIZE];
    pvd[0] = 1;
    pvd[1..6].copy_from_slice(b"CD001");
    pvd[6] = 1;
    pad(&mut pvd, 8, "SEGA");
    pvd[8..40].iter_mut().skip(4).for_each(|b| *b = b' ');
    pad(&mut pvd, 40, "TESTDISC");
    pvd[48..72].fill(b' ');
    pvd[80..88].copy_from_slice(&both32(next));
    for (at, v) in [(120usize, 1u16), (124, 1), (128, 2048)] {
        pvd[at..at + 2].copy_from_slice(&v.to_le_bytes());
        pvd[at + 2..at + 4].copy_from_slice(&v.to_be_bytes());
    }
    pvd[156..156 + 34].copy_from_slice(&dir_record(18, 2048, true, &[0])[..34]);
    pvd[190..318].fill(b' ');
    pad(&mut pvd, 190, "SET");
    for at in [813usize, 830, 847, 864] {
        pvd[at..at + 16].copy_from_slice(b"0000000000000000");
    }
    pvd[881] = 1;
    sectors[16] = pvd;
    let mut term = [0u8; USER_SIZE];
    term[0] = 255;
    term[1..6].copy_from_slice(b"CD001");
    term[6] = 1;
    sectors[17] = term;
    sectors
}

fn sega_sector0() -> [u8; USER_SIZE] {
    let mut s = [0u8; USER_SIZE];
    pad(&mut s, 0, "SEGADISCSYSTEM  ");
    pad(&mut s, 0x10, "TESTVOLUME  ");
    pad(&mut s, 0x20, "TESTSYSTEM  ");
    for (at, v) in [
        (0x30usize, 0x200u32),
        (0x34, 0x600),
        (0x38, 0),
        (0x3C, 0),
        (0x40, 0x800),
        (0x44, 0x1000),
        (0x48, 0x10),
        (0x4C, 0x20),
    ] {
        s[at..at + 4].copy_from_slice(&v.to_be_bytes());
    }
    pad(&mut s, 0x100, "SEGA MEGA DRIVE ");
    pad(&mut s, 0x180, "GM 00000000-00");
    pad(&mut s, 0x190, "JC");
    s[0x1F0..0x200].fill(b' ');
    pad(&mut s, 0x1F0, "JUE");
    s
}

fn disc_with_sega_volume(base: u32) -> Arc<Disc> {
    let big: Vec<u8> = (0..3000u32).map(|i| (i % 251) as u8).collect();
    let sectors = volume(&[("BOOT.BIN", &big[..100]), ("BIG.DAT", &big)]);
    let mut img = Vec::new();
    for _ in 0..base {
        img.extend_from_slice(&[0u8; USER_SIZE]);
    }
    for s in sectors {
        img.extend_from_slice(&s);
    }
    if base == 0 {
        img[..USER_SIZE].copy_from_slice(&sega_sector0());
    }
    Arc::new(Disc::from_image(src(img)).unwrap())
}

#[test]
fn iso_9660_lookup_list_and_extents() {
    let disc = disc_with_sega_volume(0);
    let iso = Iso::open(disc.clone(), 0).unwrap();
    assert_eq!(iso.volume_id(), "TESTDISC");
    let root = iso.list("").unwrap();
    let names: Vec<_> = root.iter().map(|e| (e.path.as_str(), e.is_dir)).collect();
    assert!(names.contains(&("BOOT.BIN", false)));
    assert!(names.contains(&("DATA", true)));
    let boot = iso.lookup("boot.bin").unwrap().unwrap();
    assert_eq!((boot.lba, boot.size), (20, 100));
    let big = iso.lookup("/data/big.dat").unwrap().unwrap();
    assert_eq!((big.lba, big.size), (21, 3000));
    assert!(iso.lookup("MISSING.BIN").unwrap().is_none());
    let all = iso.files().unwrap();
    assert_eq!(
        all.iter().map(|e| e.path.as_str()).collect::<Vec<_>>(),
        ["BOOT.BIN", "DATA/BIG.DAT"]
    );
    let bytes = iso.read(&big).unwrap();
    assert_eq!(bytes.len(), 3000);
    assert!(bytes.iter().enumerate().all(|(i, &b)| b == (i % 251) as u8));
    assert_eq!(iso.list("DATA").unwrap().len(), 1);
    assert!(iso.list("BOOT.BIN").is_err());
}

#[test]
fn iso_volume_on_a_later_track_uses_disc_sectors() {
    let disc = disc_with_sega_volume(7);
    assert!(Iso::open(disc.clone(), 0).is_err());
    let iso = Iso::open(disc, 7).unwrap();
    let boot = iso.lookup("BOOT.BIN").unwrap().unwrap();
    assert_eq!(boot.lba, 27);
    assert_eq!(iso.read(&boot).unwrap().len(), 100);
}

#[test]
fn boot_header_fields() {
    let disc = disc_with_sega_volume(0);
    let h = disc.boot_header().unwrap();
    assert_eq!(h.kind, DiscKind::System);
    assert_eq!(h.volume_name, "TESTVOLUME");
    assert_eq!(h.system_name, "TESTSYSTEM");
    assert_eq!((h.ip.offset, h.ip.size), (0x200, 0x600));
    assert_eq!(
        (h.sp.offset, h.sp.size, h.sp.entry, h.sp.work_ram),
        (0x800, 0x1000, 0x10, 0x20)
    );
    assert_eq!(h.system_type, "SEGA MEGA DRIVE");
    assert_eq!(h.serial, "GM 00000000-00");
    assert_eq!(h.devices, "JC");
    assert_eq!(h.regions, [Region::Japan, Region::Usa, Region::Europe]);
}

#[test]
fn boot_header_variants_and_rejects() {
    let mut s = sega_sector0();
    pad(&mut s, 0, "SEGABOOTDISC    ");
    s[0x1F0..0x200].fill(b' ');
    pad(&mut s, 0x1F0, "E");
    let h = BootHeader::parse(&s).unwrap();
    assert_eq!(h.kind, DiscKind::Boot);
    assert_eq!(h.regions, [Region::Europe]);
    let mut s = sega_sector0();
    s[0] = b'X';
    assert!(matches!(BootHeader::parse(&s), Err(Error::NotSegaDisc)));
    let audio = Disc::from_image(src(audio_sector(1))).unwrap();
    assert!(audio.boot_header().is_err());
}

fn chd_of(tracks: &[(&str, u32, &[u8])]) -> Vec<u8> {
    const FRAME: usize = 2448;
    const HUNK: usize = FRAME * 8;
    let mut frames: Vec<u8> = Vec::new();
    let mut metas = Vec::new();
    for (i, (ty, count, body)) in tracks.iter().enumerate() {
        metas.push(format!(
            "TRACK:{} TYPE:{ty} SUBTYPE:NONE FRAMES:{count} PREGAP:0 PGTYPE:MODE1 PGSUB:NONE POSTGAP:0\0",
            i + 1
        ));
        frames.extend_from_slice(body);
        let padded = (*count as usize).div_ceil(4) * 4;
        frames.resize(frames.len() + (padded - *count as usize) * FRAME, 0);
    }
    let hunks = frames.len().div_ceil(HUNK);
    frames.resize(hunks * HUNK, 0);
    let map_off = 124usize;
    let meta_off = map_off + hunks * 4;
    let mut meta = Vec::new();
    let mut at = meta_off;
    for (i, m) in metas.iter().enumerate() {
        let next = if i + 1 < metas.len() {
            at + 16 + m.len()
        } else {
            0
        };
        meta.extend_from_slice(b"CHT2");
        meta.push(1);
        meta.extend_from_slice(&(m.len() as u32).to_be_bytes()[1..]);
        meta.extend_from_slice(&(next as u64).to_be_bytes());
        meta.extend_from_slice(m.as_bytes());
        at = next;
    }
    let data_off = (meta_off + meta.len()).div_ceil(HUNK) * HUNK;
    let mut out = Vec::new();
    out.extend_from_slice(b"MComprHD");
    out.extend_from_slice(&124u32.to_be_bytes());
    out.extend_from_slice(&5u32.to_be_bytes());
    out.extend_from_slice(&[0u8; 16]);
    out.extend_from_slice(&((hunks * HUNK) as u64).to_be_bytes());
    out.extend_from_slice(&(map_off as u64).to_be_bytes());
    out.extend_from_slice(&(meta_off as u64).to_be_bytes());
    out.extend_from_slice(&(HUNK as u32).to_be_bytes());
    out.extend_from_slice(&(FRAME as u32).to_be_bytes());
    out.extend_from_slice(&[0u8; 60]);
    assert_eq!(out.len(), 124);
    for h in 0..hunks {
        out.extend_from_slice(&((data_off / HUNK + h) as u32).to_be_bytes());
    }
    out.extend_from_slice(&meta);
    out.resize(data_off, 0);
    out.extend_from_slice(&frames);
    out
}

fn frame2448(raw: &[u8]) -> Vec<u8> {
    let mut f = raw.to_vec();
    f.resize(2448, 0);
    f
}

#[test]
fn chd_with_data_and_audio_tracks() {
    let mut data = Vec::new();
    for n in 0..3u32 {
        data.extend(frame2448(&raw_mode1(n, &user(n as u8 + 1))));
    }
    let mut audio = Vec::new();
    for n in 0..2i16 {
        let mut be = audio_sector(100 + n);
        for pair in be.as_chunks_mut::<2>().0 {
            pair.swap(0, 1);
        }
        audio.extend(frame2448(&be));
    }
    let image = chd_of(&[("MODE1_RAW", 3, &data), ("AUDIO", 2, &audio)]);
    let dir = std::env::temp_dir().join(format!("segacd-chd-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let path = dir.join("t.chd");
    write_if_changed(&path, &image).unwrap();
    let disc = Disc::open(&path).unwrap();
    std::fs::remove_dir_all(&dir).unwrap();
    let t = disc.tracks();
    assert_eq!(t.len(), 2);
    assert_eq!(
        (t[0].kind, t[0].start, t[0].length),
        (TrackKind::Mode1, 0, 3)
    );
    assert_eq!(
        (t[1].kind, t[1].start, t[1].length),
        (TrackKind::Audio, 3, 2)
    );
    assert_eq!(disc.read_sector(2).unwrap(), user(3));
    assert_eq!(disc.read_audio(4).unwrap()[0], [101, -101]);
}

#[test]
fn files_open_by_extension_and_content() {
    let dir = std::env::temp_dir().join(format!("segacd-open-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let iso: Vec<u8> = [user(1), user(2)].concat();
    write_if_changed(&dir.join("a.iso"), &iso).unwrap();
    write_if_changed(&dir.join("a.img"), &iso).unwrap();
    let bin: Vec<u8> = (0..2u32)
        .flat_map(|n| raw_mode1(n, &user(n as u8)))
        .collect();
    write_if_changed(&dir.join("b.bin"), &bin).unwrap();
    write_if_changed(
        &dir.join("b.cue"),
        "FILE \"b.bin\" BINARY\r\n  TRACK 01 MODE1/2352\r\n    INDEX 01 00:00:00\r\n".as_bytes(),
    )
    .unwrap();
    let a = Disc::open(&dir.join("a.iso")).unwrap();
    assert_eq!(a.read_sector(1).unwrap(), user(2));
    let a = Disc::open(&dir.join("a.img")).unwrap();
    assert_eq!(a.lead_out(), 2);
    let b = Disc::open(&dir.join("b.cue")).unwrap();
    assert_eq!(b.read_sector(1).unwrap(), user(1));
    assert_eq!(b.read_subcode(1).unwrap(), None);
    assert!(Disc::open(&dir.join("missing.cue")).is_err());
    write_if_changed(&dir.join("b.sub"), &[0; 191]).unwrap();
    assert!(matches!(
        Disc::open(&dir.join("b.cue")),
        Err(Error::Truncated)
    ));

    let mut channel_major = [0; 192];
    channel_major[0] = 0x80;
    channel_major[12] = 0x40;
    channel_major[84] = 0x80;
    channel_major[96 + 35] = 0x01;
    channel_major[96 + 84] = 0x80;
    write_if_changed(&dir.join("b.sub"), &channel_major).unwrap();
    let b = Disc::open(&dir.join("b.cue")).unwrap();
    let mut first = [0; 96];
    first[0] = 0x81;
    first[1] = 0x40;
    let mut second = [0; 96];
    second[0] = 0x01;
    second[95] = 0x20;
    assert_eq!(b.read_subcode(1).unwrap(), Some(second));
    assert_eq!(b.read_subcode(0).unwrap(), Some(first));
    assert!(matches!(b.read_subcode(2), Err(Error::OutOfRange(2))));
    drop(b);
    std::fs::remove_dir_all(&dir).unwrap();
}
