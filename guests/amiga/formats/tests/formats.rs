//! The format readers against synthetic images.

use relift_amiga_formats::adf::{Adf, Density};
use relift_amiga_formats::be::{carry_sum, put_u32, sum_skipping};
use relift_amiga_formats::bootblock::{self, Bootblock, DosType};
use relift_amiga_formats::extadf::{ExtAdf, Track, TrackKind};
use relift_amiga_formats::fs::{self, EntryKind, Volume};
use relift_amiga_formats::hunk::{HunkFile, HunkKind, MemKind};
use relift_amiga_formats::image::{self, Image, Kind};
use relift_amiga_formats::kickstart::{Kickstart, Slot};
use relift_amiga_formats::mfm;
use relift_amiga_formats::rdb::HardDisk;
use relift_amiga_formats::synth::{self, SynthHunk};
use relift_amiga_formats::{Error, hunk};

fn pattern(n: usize, seed: u32) -> Vec<u8> {
    let mut x = seed.wrapping_mul(2_654_435_761) | 1;
    (0..n)
        .map(|_| {
            x ^= x << 13;
            x ^= x >> 17;
            x ^= x << 5;
            x as u8
        })
        .collect()
}

#[test]
fn adf_sizes() {
    assert_eq!(
        Adf::parse(vec![0; 901_120]).unwrap().density,
        Density::Double
    );
    assert_eq!(
        Adf::parse(vec![0; 1_802_240]).unwrap().density,
        Density::High
    );
    assert_eq!(
        Adf::parse(vec![0; 81 * 2 * 11 * 512]).unwrap().cylinders,
        81
    );
    assert!(matches!(
        Adf::parse(vec![0; 1000]),
        Err(Error::NotThisFormat(_))
    ));
    assert_eq!(Adf::parse(Vec::new()), Err(Error::Empty));
    let a = Adf::blank(Density::Double);
    assert_eq!((a.tracks(), a.blocks()), (160, 1760));
}

#[test]
fn bootblock_checksum_matches_the_rule() {
    let adf = synth::boot_floppy(&[0x70, 0x00, 0x4E, 0x75]);
    let b = Bootblock::parse(&adf.data).unwrap();
    assert!(b.bootable && b.checksum_ok);
    assert_eq!(b.dos, Some(DosType::OFS));
    assert_eq!(b.root, 880);
    assert_eq!(&b.code()[..4], &[0x70, 0x00, 0x4E, 0x75]);
    assert_eq!(carry_sum(&adf.data[..1024], usize::MAX), 0xFFFF_FFFF);
    let mut bad = adf.data[..1024].to_vec();
    bad[100] ^= 1;
    assert!(!Bootblock::parse(&bad).unwrap().bootable);
    let mut nondos = adf.data[..1024].to_vec();
    put_u32(&mut nondos, 0, 0x1234_5678);
    bootblock::fix_checksum(&mut nondos);
    let nb = Bootblock::parse(&nondos).unwrap();
    assert!(nb.checksum_ok && !nb.bootable && nb.dos.is_none());
}

#[test]
fn dos_types() {
    for f in 0..8u8 {
        let d = DosType::from_longword(0x444F_5300 | u32::from(f)).unwrap();
        assert_eq!(d.name(), format!("DOS{f}"));
        assert_eq!(d.ffs(), f & 1 == 1);
    }
    assert!(DosType::from_longword(0x444F_5308).is_none());
    assert!(DosType { flags: 3 }.intl());
    assert!(DosType { flags: 5 }.dircache());
}

#[test]
fn hash_is_the_amigados_one() {
    assert_eq!(
        fs::hash(b"s", false, 72),
        (13 + u32::from(b'S')) as usize % 72
    );
    assert_eq!(
        fs::hash(b"Startup", false, 72),
        fs::hash(b"STARTUP", false, 72)
    );
    assert_ne!(fs::upper(0xE9, false), 0xC9);
    assert_eq!(fs::upper(0xE9, true), 0xC9);
    assert_eq!(fs::upper(0xF7, true), 0xF7);
}

fn sample(dos: DosType) -> (Vec<u8>, Vec<u8>, Vec<u8>) {
    let big = pattern(150_000, 7);
    let small = b"echo hello\n".to_vec();
    let v = synth::Volume::floppy(dos, "Synth")
        .dir("s")
        .file("s/startup-sequence", &small)
        .dir("c")
        .dir("c/deep")
        .file("c/deep/big", &big)
        .file("empty", &[])
        .build();
    (v, small, big)
}

#[test]
fn ofs_and_ffs_round_trip() {
    for dos in [DosType::OFS, DosType::FFS, DosType { flags: 3 }] {
        let (img, small, big) = sample(dos);
        let vol = Volume::mount(&img, 512).unwrap();
        assert_eq!(vol.name, "Synth");
        assert_eq!(vol.dos, dos);
        assert_eq!(vol.root, 880);
        assert_eq!(vol.created.iso(), "1990-01-01 12:00:00");
        let e = vol.lookup("S/Startup-Sequence").unwrap();
        assert_eq!(e.kind, EntryKind::File);
        assert_eq!(vol.read(&e).unwrap(), small);
        let b = vol.lookup("df0:c/deep/big").unwrap();
        assert_eq!(b.size as usize, big.len());
        assert_eq!(vol.read(&b).unwrap(), big);
        assert_eq!(vol.read(&vol.lookup("empty").unwrap()).unwrap(), b"");
        let paths: Vec<String> = vol.walk().unwrap().into_iter().map(|(p, _)| p).collect();
        assert_eq!(
            paths,
            [
                "c",
                "c/deep",
                "c/deep/big",
                "empty",
                "s",
                "s/startup-sequence"
            ]
        );
        let per = if dos.ffs() { 512 } else { 488 };
        let data = big.len().div_ceil(per) + small.len().div_ceil(per);
        let ext = big.len().div_ceil(per).div_ceil(72) - 1;
        let used = 2 + 1 + 1 + 6 + data + ext;
        assert_eq!(vol.free_blocks(), Some((1760 - used) as u64));
        assert!(matches!(vol.lookup("nope"), Err(Error::NotFound(_))));
    }
}

#[test]
fn every_block_checksum_is_zero_sum() {
    let (img, _, _) = sample(DosType::OFS);
    for n in 2..1760 {
        let b = &img[n * 512..(n + 1) * 512];
        let ty = u32::from_be_bytes([b[0], b[1], b[2], b[3]]);
        if matches!(ty, fs::T_HEADER | fs::T_DATA | fs::T_LIST) {
            assert_eq!(sum_skipping(b, usize::MAX), 0, "block {n}");
        }
    }
}

#[test]
fn corrupt_blocks_are_reported() {
    let (mut img, _, _) = sample(DosType::OFS);
    let vol = Volume::mount(&img, 512).unwrap();
    let e = vol.lookup("s/startup-sequence").unwrap();
    let d = vol.file_blocks(e.block).unwrap()[0] as usize;
    img[d * 512 + 30] ^= 0xFF;
    let vol = Volume::mount(&img, 512).unwrap();
    let e = vol.lookup("s/startup-sequence").unwrap();
    assert!(matches!(vol.read(&e), Err(Error::Malformed(_))));
    img[880 * 512 + 300] ^= 1;
    assert!(matches!(Volume::mount(&img, 512), Err(Error::Malformed(_))));
}

#[test]
fn mfm_sector_round_trip() {
    let data = pattern(11 * 512, 3);
    let track = mfm::encode_track(5, &data);
    assert_eq!(track.len(), mfm::TRACK_DD);
    assert_eq!(&track[4..8], &[0x44, 0x89, 0x44, 0x89]);
    for w in track.windows(1) {
        assert_ne!(w[0] & 0xC0, 0xC0);
    }
    let s = mfm::decode_track(&track, track.len() * 8).unwrap();
    assert_eq!(s.len(), 11);
    assert!(s.iter().all(|x| x.header_ok && x.data_ok && x.track == 5));
    assert_eq!(s[3].to_gap, 8);
    assert_eq!(
        mfm::decode_dos_track(&track, track.len() * 8, 11).unwrap(),
        data
    );
}

#[test]
fn mfm_decodes_at_any_bit_offset_and_wraps() {
    let data = pattern(11 * 512, 9);
    let track = mfm::encode_track(0, &data);
    let bits = track.len() * 8;
    for shift in [1usize, 7, 13, 5000 * 8 + 3] {
        let mut out = vec![0u8; track.len()];
        for i in 0..bits {
            let src = (i + shift) % bits;
            if track[src / 8] >> (7 - src % 8) & 1 == 1 {
                out[i / 8] |= 0x80 >> (i % 8);
            }
        }
        assert_eq!(
            mfm::decode_dos_track(&out, bits, 11).unwrap(),
            data,
            "shift {shift}"
        );
    }
}

#[test]
fn mfm_bad_data_checksum() {
    let data = pattern(11 * 512, 4);
    let mut track = mfm::encode_track(0, &data);
    track[200] ^= 0x10;
    assert!(mfm::decode_dos_track(&track, track.len() * 8, 11).is_err());
}

#[test]
fn extended_adf_round_trip() {
    let adf = synth::Volume::floppy(DosType::FFS, "X")
        .file("a", &pattern(3000, 1))
        .adf();
    let mut x = ExtAdf::from_adf(&adf);
    let (raw, bits) = x.tracks[0].mfm(0);
    x.tracks[0] = Track {
        kind: TrackKind::Raw { revolutions: 1 },
        bits,
        data: raw,
    };
    x.tracks[1] = Track {
        kind: TrackKind::Raw { revolutions: 1 },
        bits: 100_000,
        data: vec![0xAA; 12_500],
    };
    let bytes = x.to_bytes();
    assert!(ExtAdf::sniff(&bytes));
    let back = ExtAdf::parse(&bytes).unwrap();
    assert_eq!(back, x);
    assert!(matches!(back.to_adf(), Err(Error::Unsupported(_))));
    let mut ok = back.clone();
    ok.tracks[1] = ExtAdf::from_adf(&adf).tracks[1].clone();
    assert_eq!(ok.to_adf().unwrap(), adf);
}

#[test]
fn old_extended_adf() {
    let mut b = b"UAE--ADF".to_vec();
    for t in 0..160u16 {
        let (sync, len) = if t == 1 {
            (0x4124u16, 100u16)
        } else {
            (0, 5632)
        };
        b.extend_from_slice(&sync.to_be_bytes());
        b.extend_from_slice(&len.to_be_bytes());
    }
    for t in 0..160 {
        b.extend(vec![t as u8; if t == 1 { 100 } else { 5632 }]);
    }
    let x = ExtAdf::parse(&b).unwrap();
    assert!(x.old);
    assert_eq!(x.tracks[1].kind, TrackKind::Sync(0x4124));
    assert_eq!(x.tracks[2].data[0], 2);
}

#[test]
fn hunks_parse_and_relocate() {
    let mut code = SynthHunk::code(&[0x4E, 0x71, 0x4E, 0x75, 0, 0, 0, 4, 0, 0, 0, 0]);
    code.relocs = vec![(0, vec![4]), (1, vec![8])];
    code.symbols = vec![("_start".into(), 0)];
    let mut data = SynthHunk::data(&[0, 0, 0, 8, 1, 2, 3, 4]);
    data.mem_bits = 1 << 30;
    data.relocs = vec![(0, vec![0])];
    data.short = true;
    let mut bss = SynthHunk::bss(64);
    bss.mem_bits = 2 << 30;
    let f = synth::hunk_file(&[code, data, bss]);
    let h = HunkFile::parse(&f).unwrap();
    assert_eq!(h.hunks.len(), 3);
    assert_eq!(h.hunks[0].kind, HunkKind::Code);
    assert_eq!(h.hunks[1].mem, MemKind::Chip);
    assert_eq!(h.hunks[2].mem, MemKind::Fast);
    assert_eq!((h.hunks[2].kind, h.hunks[2].alloc), (HunkKind::Bss, 64));
    assert_eq!(h.hunks[0].symbols, vec![("_start".to_string(), 0)]);
    assert_eq!(h.hunks[1].relocs, vec![(0, vec![0])]);
    assert_eq!(h.entry_hunk(), Some(0));
    let m = h.relocate(&[0x1000, 0x2000, 0x3000]).unwrap();
    assert_eq!(&m[0][4..12], &[0, 0, 0x10, 4, 0, 0, 0x20, 0]);
    assert_eq!(&m[1][0..4], &[0, 0, 0x10, 8]);
    assert_eq!(m[2], vec![0; 64]);
}

#[test]
fn hunk_errors() {
    assert!(matches!(
        HunkFile::parse(&[0, 0, 3, 0xE7]),
        Err(Error::NotThisFormat(_))
    ));
    let mut f = synth::hunk_file(&[SynthHunk::code(&[0; 8])]);
    f.truncate(f.len() - 6);
    assert!(matches!(HunkFile::parse(&f), Err(Error::Malformed(_))));
    let mut ov = synth::hunk_file(&[SynthHunk::code(&[0; 8])]);
    ov.extend_from_slice(&hunk::HUNK_OVERLAY.to_be_bytes());
    assert!(matches!(HunkFile::parse(&ov), Err(Error::Unsupported(_))));
    let mut bad = SynthHunk::code(&[0; 8]);
    bad.relocs = vec![(0, vec![6])];
    assert!(matches!(
        HunkFile::parse(&synth::hunk_file(&[bad])),
        Err(Error::Malformed(_))
    ));
}

#[test]
fn hard_disk_with_rdb() {
    let mut a = synth::Volume::floppy(DosType::FFS, "Work").file("f", b"hd data");
    a.blocks = 4000;
    let b = synth::Volume::floppy(DosType::OFS, "Two");
    let img = synth::hard_disk(&[("DH0", a), ("DH1", b)]);
    let hd = HardDisk::parse(&img).unwrap();
    assert_eq!(hd.rdb_block, Some(0));
    assert_eq!(hd.partitions.len(), 2);
    assert_eq!(hd.partitions[0].name, "DH0");
    assert_eq!(hd.partitions[0].start, 64);
    assert_eq!(hd.partitions[0].blocks, 4000u64.div_ceil(32) * 32);
    assert_eq!(hd.partitions[1].dos(), Some(DosType::OFS));
    let p = hd.partition_bytes(&img, 0).unwrap();
    let vol = Volume::mount(p, 512).unwrap();
    assert_eq!(vol.name, "Work");
    assert_eq!(vol.read(&vol.lookup("f").unwrap()).unwrap(), b"hd data");
    let bare = synth::Volume::floppy(DosType::FFS, "Bare").build();
    let hd2 = HardDisk::parse(&bare).unwrap();
    assert_eq!((hd2.rdb_block, hd2.partitions.len()), (None, 1));
}

#[test]
fn kickstart_identification() {
    let r = synth::rom(0x8_0000, 0xF8_0000, (40, 68), b"synthetic");
    let k = Kickstart::identify(&r).unwrap();
    assert_eq!(
        (k.slot, k.base, k.version),
        (Slot::Main, 0xF8_0000, (40, 68))
    );
    assert!(k.checksum_ok && !k.aros);
    let small = synth::rom(0x4_0000, 0xFC_0000, (34, 5), b"x");
    let k = Kickstart::identify(&small).unwrap();
    assert_eq!((k.slot, k.base), (Slot::Main, 0xFC_0000));
    let ext = synth::rom(0x8_0000, 0xE0_0000, (40, 1), b"AROS");
    let k = Kickstart::identify(&ext).unwrap();
    assert_eq!(k.slot, Slot::Extended);
    assert!(k.aros);
    let mut bad = r.clone();
    bad[1000] ^= 1;
    assert!(!Kickstart::identify(&bad).unwrap().checksum_ok);
    let mut enc = b"AMIROMTYPE1".to_vec();
    enc.resize(0x8_0000 + 11, 0);
    assert_eq!(Kickstart::identify(&enc), Err(Error::EncryptedRom));
    let mut swapped = r.clone();
    swapped.swap(0, 1);
    assert!(matches!(
        Kickstart::identify(&swapped),
        Err(Error::NotThisFormat(_))
    ));
}

#[test]
fn sniffing() {
    let adf = synth::Volume::floppy(DosType::OFS, "S").adf();
    assert_eq!(image::sniff(&adf.data, Some("adf")).unwrap(), Kind::Adf);
    let x = ExtAdf::from_adf(&adf).to_bytes();
    assert_eq!(image::sniff(&x, None).unwrap(), Kind::ExtAdf);
    let h = synth::hunk_file(&[SynthHunk::code(&[0x4E, 0x75])]);
    assert_eq!(image::sniff(&h, None).unwrap(), Kind::Hunk);
    let r = synth::rom(0x8_0000, 0xF8_0000, (1, 1), b"");
    assert_eq!(image::sniff(&r, None).unwrap(), Kind::Rom);
    assert_eq!(image::sniff(b"DMS!xxxx", None).unwrap(), Kind::Dms);
    assert_eq!(image::sniff(&[1, 2, 3], Some("CUE")).unwrap(), Kind::Disc);
    let hd = synth::hard_disk(&[("DH0", synth::Volume::floppy(DosType::FFS, "W"))]);
    assert_eq!(image::sniff(&hd, None).unwrap(), Kind::HardDisk);
    assert!(matches!(
        image::open(&adf.data, None).unwrap(),
        Image::Floppy(_)
    ));
    assert!(matches!(
        image::open(b"DMS!", None),
        Err(Error::Unsupported(_))
    ));
}
