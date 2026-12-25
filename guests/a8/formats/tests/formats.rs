//! The Atari 8-bit media readers against synthetic images.

use relift_a8_formats::atr::{FLAG_WRITE_PROTECT, Header};
use relift_a8_formats::car::{Machine, Source, TYPES, cart_type, checksum};
use relift_a8_formats::cas::{ChunkKind, Control, record, sio_checksum};
use relift_a8_formats::dos2::{self, Link};
use relift_a8_formats::synth::{atx, boot_header, boot_tape, dos2_disk, pattern, xex};
use relift_a8_formats::{Atx, BootLayout, Car, Cas, Density, Disk, Error, Image, Kind, Rom, Xex};

fn atr_bytes(size: u16, count: u32) -> Vec<u8> {
    Disk::blank(size, count, BootLayout::Packed).encode_atr()
}

#[test]
fn atr_header_round_trip() {
    let h = Header {
        paragraphs: 0x1_2345,
        sector_size: 256,
        flags: FLAG_WRITE_PROTECT,
        bad_sector: 0x0102,
        spare: [0; 5],
    };
    let b = h.encode();
    assert_eq!(&b[..2], &[0x96, 0x02]);
    assert_eq!(b[6], 0x01);
    assert_eq!(Header::parse(&b), Ok(h.clone()));
    assert_eq!(h.data_len(), 0x1_2345 * 16);
}

#[test]
fn atr_sizes_and_densities() {
    for (size, count, density, bytes) in [
        (128, 720, Density::Single, 92_160),
        (128, 1040, Density::Enhanced, 133_120),
        (256, 720, Density::Double, 183_936),
        (256, 1440, Density::DoubleSided, 368_256),
    ] {
        let b = atr_bytes(size, count);
        assert_eq!(b.len(), 16 + bytes, "{size}x{count}");
        let d = Disk::parse_atr(&b).expect("a valid ATR");
        assert_eq!((d.count, d.density()), (count, density));
        assert_eq!(d.trailing, 0);
    }
    let d = Disk::parse_atr(&atr_bytes(512, 100)).expect("512-byte sectors");
    assert_eq!((d.count, d.density()), (100, Density::Other));
    assert_eq!(d.sector(100).expect("last sector").len(), 512);
}

#[test]
fn atr_double_density_boot_sectors() {
    let mut d = Disk::blank(256, 720, BootLayout::Packed);
    d.write_sector(1, &[1; 128]).expect("fits");
    d.write_sector(3, &[3; 128]).expect("fits");
    d.write_sector(4, &[4; 256]).expect("fits");
    assert!(d.write_sector(2, &[0; 129]).is_err());
    let packed = Disk::parse_atr(&d.encode_atr()).expect("packed");
    assert_eq!(packed.layout, BootLayout::Packed);
    assert_eq!(packed.sector(3).expect("s3"), &[3; 128][..]);
    assert_eq!(packed.sector(4).expect("s4"), &[4; 256][..]);
    let mut padded = Disk::blank(256, 720, BootLayout::Padded);
    padded.write_sector(1, &[1; 128]).expect("fits");
    padded.write_sector(4, &[4; 256]).expect("fits");
    let b = padded.encode_atr();
    assert_eq!(b.len(), 16 + 720 * 256);
    let p = Disk::parse_atr(&b).expect("padded");
    assert_eq!((p.layout, p.count), (BootLayout::Padded, 720));
    assert_eq!(p.sector(1).expect("s1").len(), 128);
    assert_eq!(p.sector(4).expect("s4"), &[4; 256][..]);
}

#[test]
fn atr_sector_access_and_errors() {
    let mut d = Disk::blank(128, 720, BootLayout::Uniform);
    d.write_sector(720, &pattern(128, 9)).expect("fits");
    let b = d.encode_atr();
    let back = Disk::parse_atr(&b).expect("valid");
    assert_eq!(back.sector(720).expect("last"), &pattern(128, 9)[..]);
    assert_eq!(
        back.sector(721),
        Err(Error::BadSector {
            sector: 721,
            count: 720
        })
    );
    assert!(back.sector(0).is_err());
    assert_eq!(back.encode_atr(), b);
    let mut bad = b.clone();
    bad[0] = 0;
    assert_eq!(Disk::parse_atr(&bad), Err(Error::Signature("ATR")));
    assert!(matches!(
        Disk::parse_atr(&b[..1000]),
        Err(Error::Short { .. })
    ));
    let mut odd = b.clone();
    odd[4] = 100;
    assert!(matches!(
        Disk::parse_atr(&odd),
        Err(Error::Malformed { .. })
    ));
    let mut wp = b;
    wp[8] = FLAG_WRITE_PROTECT;
    wp.extend_from_slice(&[0; 7]);
    let w = Disk::parse_atr(&wp).expect("trailing bytes are allowed");
    assert!(w.write_protected());
    assert_eq!(w.trailing, 7);
    assert_eq!(w.encode_atr()[8], FLAG_WRITE_PROTECT);
}

#[test]
fn xfd_round_trip() {
    let d = dos2_disk(128, 720, &[("A.TXT", b"hello")]);
    let x = d.encode_xfd();
    assert_eq!(x.len(), 92_160);
    let back = Disk::parse_xfd(&x).expect("valid XFD");
    assert!(back.header.is_none());
    assert_eq!(dos2::find(&back, "a.txt").expect("found").data, b"hello");
    assert!(matches!(
        Disk::parse_xfd(&x[..1000]),
        Err(Error::UnknownSize { .. })
    ));
}

#[test]
fn boot_header_and_image() {
    let mut d = Disk::blank(128, 720, BootLayout::Uniform);
    let mut s1 = boot_header(2, 0x0700, 0x0734).to_vec();
    s1.resize(128, 0xAA);
    d.write_sector(1, &s1).expect("fits");
    d.write_sector(2, &[0xBB; 128]).expect("fits");
    let b = d.boot().expect("a boot header");
    assert_eq!((b.flags, b.sectors, b.load, b.init), (0, 2, 0x0700, 0x0734));
    assert_eq!(b.run(), 0x0706);
    let img = d.boot_image();
    assert_eq!(img.len(), 256);
    assert_eq!(img[128], 0xBB);
}

#[test]
fn dos2_vtoc_directory_and_files() {
    let big = pattern(1000, 3);
    let d = dos2_disk(
        128,
        720,
        &[("FIRST.COM", &big), ("EMPTY", b""), ("NOTE.TXT", b"abc")],
    );
    let v = dos2::vtoc(&d).expect("VTOC");
    assert_eq!(v.dos, 2);
    assert_eq!(v.total, 707);
    assert_eq!(usize::from(v.free), v.free_in_map());
    assert!(!v.is_free(1) && !v.is_free(360) && !v.is_free(4));
    assert!(v.is_free(719));
    let dir = dos2::directory(&d).expect("directory");
    assert_eq!(dir.len(), 3);
    assert_eq!(dir[0].file_name(), "FIRST.COM");
    assert_eq!(dir[0].sectors, 8);
    assert_eq!(dir[1].file_name(), "EMPTY");
    assert!(dir.iter().all(dos2::Entry::in_use));
    let f = dos2::read(&d, &dir[0]).expect("chain");
    assert_eq!(f.data, big);
    assert_eq!(f.chain.len(), 8);
    assert_eq!(dos2::read(&d, &dir[1]).expect("empty").data, b"");
    assert_eq!(dos2::find(&d, "note.txt").expect("found").data, b"abc");
    assert_eq!(dos2::find(&d, "NONE"), Err(Error::NotFound("NONE".into())));
}

#[test]
fn dos2_enhanced_and_double_density() {
    let data = pattern(3000, 5);
    let ed = dos2_disk(128, 1040, &[("BIG.DAT", &data)]);
    let v = dos2::vtoc(&ed).expect("VTOC");
    assert_eq!(v.total, 1010);
    let high = v.free_high.expect("DOS 2.5 second VTOC");
    assert_eq!(
        usize::from(high),
        (720..1024).filter(|n| v.is_free(*n)).count()
    );
    assert_eq!(dos2::find(&ed, "BIG.DAT").expect("found").data, data);
    let dd = dos2_disk(256, 720, &[("BIG.DAT", &data)]);
    let f = dos2::find(&dd, "BIG.DAT").expect("found");
    assert_eq!(f.data, data);
    assert_eq!(f.chain.len(), 3000usize.div_ceil(253));
}

#[test]
fn dos2_broken_chains() {
    let mut d = dos2_disk(128, 720, &[("A", &pattern(300, 1))]);
    let dir = dos2::directory(&d).expect("directory");
    let first = u32::from(dir[0].start);
    let mut s = d.sector(first).expect("first").to_vec();
    s[125..].copy_from_slice(
        &Link {
            file: 5,
            next: 0,
            used: 125,
        }
        .encode(),
    );
    d.write_sector(first, &s).expect("fits");
    assert!(matches!(
        dos2::read(&d, &dir[0]),
        Err(Error::BadChain { .. })
    ));
    s[125..].copy_from_slice(
        &Link {
            file: 0,
            next: first as u16,
            used: 125,
        }
        .encode(),
    );
    d.write_sector(first, &s).expect("fits");
    assert!(matches!(
        dos2::read(&d, &dir[0]),
        Err(Error::BadChain { .. })
    ));
    s[125..].copy_from_slice(
        &Link {
            file: 0,
            next: 1000,
            used: 125,
        }
        .encode(),
    );
    d.write_sector(first, &s).expect("fits");
    assert!(matches!(
        dos2::read(&d, &dir[0]),
        Err(Error::BadChain { .. })
    ));
    let l = Link::of(&s);
    assert_eq!(l.next, 1000);
}

#[test]
fn xex_segments_vectors_and_inits() {
    let b = xex(&[
        (0x2000, &[1, 2, 3, 4], true),
        (0x02E2, &[0x00, 0x20], false),
        (0x3000, &[9; 16], true),
        (0x02E2, &[0x00, 0x30], false),
        (0x02E0, &[0x10, 0x20], false),
    ]);
    let x = Xex::parse(&b).expect("valid XEX");
    assert_eq!(x.segments.len(), 5);
    assert!(x.segments[2].marker && !x.segments[1].marker);
    assert_eq!(x.inits(), vec![(1, 0x2000), (3, 0x3000)]);
    assert_eq!(x.run, Some(0x2010));
    assert_eq!(x.entry(), 0x2010);
    assert!(x.truncated.is_none());
    assert_eq!(x.encode(), b);
}

#[test]
fn xex_no_run_truncation_and_errors() {
    let mut b = xex(&[(0x4000, &[0xEA; 10], true), (0x5000, &[1; 100], false)]);
    let full = Xex::parse(&b).expect("valid");
    assert_eq!(full.run, None);
    assert_eq!(full.entry(), 0x4000);
    b.truncate(b.len() - 40);
    let x = Xex::parse(&b).expect("truncated is reported, not an error");
    let t = x.truncated.expect("truncated");
    assert_eq!((t.segment, t.declared, t.present), (1, 100, 60));
    let mut tail = xex(&[(0x4000, &[1], true)]);
    tail.extend_from_slice(&[0x00, 0x60]);
    assert_eq!(Xex::parse(&tail).expect("valid").trailing, 2);
    assert_eq!(
        Xex::parse(&[0x00, 0x01, 0, 0]),
        Err(Error::Signature("XEX"))
    );
    assert!(matches!(
        Xex::parse(&[0xFF, 0xFF, 0x00, 0x30, 0x00, 0x20]),
        Err(Error::Malformed { .. })
    ));
    assert!(matches!(
        Xex::parse(&[0xFF, 0xFF]),
        Err(Error::Malformed { .. })
    ));
}

#[test]
fn cas_chunks_and_boot_file() {
    let prog = pattern(300, 11);
    let tape = boot_tape("demo tape", 0x0700, 0x0780, &prog);
    let bytes = tape.encode();
    let back = Cas::parse(&bytes).expect("valid CAS");
    assert_eq!(back, tape);
    assert_eq!(back.description(), "demo tape");
    let recs = back.records();
    assert_eq!(recs.len(), 4);
    assert!(recs.iter().all(|r| r.checksum_ok && r.baud == 600));
    assert_eq!(recs[0].gap_ms, 20000);
    assert_eq!(recs[3].control, Control::End);
    let boot = back.boot_file().expect("boot file");
    assert_eq!(boot.header.sectors, 3);
    assert_eq!((boot.header.load, boot.header.init), (0x0700, 0x0780));
    assert_eq!(&boot.data[6..306], &prog[..]);
    assert_eq!(boot.records, 4);
}

#[test]
fn cas_checksum_errors_and_raw_chunks() {
    assert_eq!(sio_checksum(&[0xFF, 0x02]), 0x02);
    assert_eq!(sio_checksum(&[0x80, 0x80]), 0x01);
    let r = record(Control::Partial, &[1, 2, 3]);
    assert_eq!((r.len(), r[2], r[130]), (132, 0xFA, 3));
    let tape = boot_tape("", 0x0700, 0x0700, &[0; 10]);
    let mut b = tape.encode();
    let first = tape.chunks[2].offset;
    b[first + 8 + 50] ^= 0x01;
    let bad = Cas::parse(&b).expect("structure is fine");
    assert!(matches!(bad.boot_file(), Err(Error::Checksum { .. })));
    let mut raw = Cas::parse(&tape.encode()).expect("valid");
    for (tag, aux, data) in [
        (*b"fsk ", 273u16, vec![0x00, 0x01, 0x10, 0x01]),
        (*b"pwms", 0x05, vec![0x44, 0xAC]),
        (*b"pwmc", 10, vec![3, 0x20, 0x01]),
        (*b"pwmd", 0x0A05, vec![1, 2, 3]),
        (*b"pwml", 5, vec![1, 0, 2, 0]),
    ] {
        raw.chunks.push(relift_a8_formats::cas::Chunk {
            tag,
            aux,
            data,
            offset: 0,
        });
    }
    let raw = Cas::parse(&raw.encode()).expect("valid");
    let kinds: Vec<ChunkKind> = raw.chunks.iter().map(|c| c.kind()).collect();
    assert!(kinds.ends_with(&[
        ChunkKind::Fsk,
        ChunkKind::Pwms,
        ChunkKind::Pwmc,
        ChunkKind::Pwmd,
        ChunkKind::Pwml
    ]));
    let n = raw.chunks.len();
    assert_eq!(raw.chunks[n - 5].words(), vec![256, 272]);
    let s = raw.chunks[n - 4].pwm_settings().expect("pwms");
    assert_eq!((s.pulse_type, s.msb_first, s.sample_rate), (1, true, 44100));
    assert_eq!(raw.chunks[n - 3].signals(), vec![(3, 0x0120)]);
    assert_eq!(raw.chunks[n - 2].pwm_pulses(), (5, 10));
    assert_eq!(Cas::parse(b"FUJX\0\0\0\0"), Err(Error::Signature("CAS")));
    let mut short = tape.encode();
    short.truncate(short.len() - 3);
    assert!(matches!(Cas::parse(&short), Err(Error::Short { .. })));
}

#[test]
fn car_round_trip_and_checksum() {
    let rom = pattern(16384, 2);
    let car = Car::new(2, &rom);
    let b = car.encode();
    assert_eq!(&b[..4], b"CART");
    assert_eq!(&b[4..8], &[0, 0, 0, 2]);
    let back = Car::parse(&b).expect("valid CAR");
    assert_eq!(back.stored, checksum(&rom));
    let t = back.verify().expect("verifies");
    assert_eq!((t.id, t.kib, t.machine), (2, 16, Machine::Computer));
    assert_eq!(back.encode(), b);
    let mut bad = b.clone();
    bad[100] ^= 1;
    assert!(matches!(
        Car::parse(&bad).expect("parses").verify(),
        Err(Error::Checksum { .. })
    ));
    let wrong = Car::new(1, &rom);
    assert!(matches!(wrong.verify(), Err(Error::Malformed { .. })));
    assert_eq!(
        Car::new(9999, &rom).verify(),
        Err(Error::UnknownCartType(9999))
    );
    assert_eq!(
        Car::parse(b"CARX"),
        Err(Error::Short {
            format: "CAR",
            need: 16,
            have: 4
        })
    );
    let mut sig = b;
    sig[0] = b'K';
    assert_eq!(Car::parse(&sig), Err(Error::Signature("CAR")));
}

#[test]
fn car_type_table() {
    for (id, kib, machine) in [
        (1, 8, Machine::Computer),
        (4, 32, Machine::A5200),
        (7, 40, Machine::A5200),
        (12, 32, Machine::Computer),
        (21, 8, Machine::Atari800),
        (25, 1024, Machine::Computer),
        (33, 32, Machine::Computer),
        (42, 1024, Machine::Computer),
        (61, 2048, Machine::Computer),
        (62, 131_072, Machine::Computer),
        (112, 512, Machine::Computer),
        (160, 64, Machine::Computer),
    ] {
        let t = cart_type(id).expect("listed");
        assert_eq!((t.kib, t.machine), (kib, machine), "type {id}");
    }
    assert_eq!(TYPES.len(), 114);
    let mut ids: Vec<u32> = TYPES.iter().map(|t| t.id).collect();
    ids.dedup();
    assert_eq!(ids.len(), TYPES.len());
    assert!(ids.windows(2).all(|w| w[0] < w[1]));
    assert!(cart_type(113).is_none());
}

#[test]
fn raw_rom_guess() {
    let r = Rom::guess(&pattern(8192, 0), None).expect("8 KiB");
    assert_eq!(r.chosen.map(|t| t.id), Some(1));
    assert_eq!(r.source, Source::Size);
    assert!(r.ambiguous);
    assert!(r.candidates.iter().all(|t| t.kib == 8));
    let r = Rom::guess(&pattern(16384, 0), None).expect("16 KiB");
    assert_eq!(r.chosen.map(|t| t.id), Some(2));
    let r = Rom::guess(&pattern(16384, 0), Some(15)).expect("override");
    assert_eq!(
        (r.chosen.map(|t| t.id), r.source, r.ambiguous),
        (Some(15), Source::Override, false)
    );
    assert!(matches!(
        Rom::guess(&pattern(16384, 0), Some(1)),
        Err(Error::Malformed { .. })
    ));
    let r = Rom::guess(&pattern(65536, 0), None).expect("64 KiB");
    assert!(r.chosen.is_none() && r.ambiguous && r.candidates.len() > 1);
    let r = Rom::guess(&pattern(777, 0), None).expect("odd size");
    assert!(r.candidates.is_empty());
    assert!(Rom::guess(&[], None).is_err());
}

#[test]
fn atx_round_trip_and_sectors() {
    let mut a = atx(3, &[(1, 5)]);
    a.tracks[2].sectors[3].weak_offset = Some(64);
    a.tracks[2].sectors[4].size_code = Some(2);
    a.tracks[2].sectors[6].status = 0x10;
    a.tracks[2].sectors[6].data = None;
    let b = a.encode();
    assert_eq!(&b[..4], b"AT8X");
    let back = Atx::parse(&b).expect("valid ATX");
    assert_eq!(back.tracks.len(), 3);
    assert_eq!(back.header.density_name(), "single (SD)");
    assert_eq!(back.encode(), b);
    let s = back.sector(1);
    assert_eq!(s.len(), 1);
    assert_eq!(s[0].data.as_deref(), Some(&[1u8; 128][..]));
    assert_eq!(s[0].position, 0);
    let dup = back.sector(18 + 5);
    assert_eq!(dup.len(), 2);
    assert!(dup[1].crc_error() && !dup[0].crc_error());
    assert_eq!(back.duplicates(), vec![(1, 5, 2)]);
    let t2 = &back.tracks[2];
    assert_eq!(t2.sectors[3].weak_offset, Some(64));
    assert_eq!(t2.sectors[4].size_code, Some(2));
    assert!(t2.sectors[6].missing() && t2.sectors[6].data.is_none());
    assert!(back.sector(0).is_empty());
    assert!(back.sector(18 * 3 + 1).is_empty());
}

#[test]
fn atx_errors() {
    let b = atx(1, &[]).encode();
    let mut sig = b.clone();
    sig[3] = b'Y';
    assert_eq!(Atx::parse(&sig), Err(Error::Signature("ATX")));
    assert!(matches!(Atx::parse(&b[..40]), Err(Error::Short { .. })));
    assert!(matches!(Atx::parse(&b[..200]), Err(Error::Short { .. })));
    let mut far = b.clone();
    far[28..32].copy_from_slice(&100_000u32.to_le_bytes());
    assert!(matches!(Atx::parse(&far), Err(Error::Malformed { .. })));
    let mut bad_data = b.clone();
    let list = 48 + 32 + 8;
    bad_data[list + 4..list + 8].copy_from_slice(&60_000u32.to_le_bytes());
    assert!(matches!(
        Atx::parse(&bad_data),
        Err(Error::Malformed { .. })
    ));
    let mut bad_chunk = b;
    bad_chunk[48 + 32..48 + 36].copy_from_slice(&4u32.to_le_bytes());
    assert!(matches!(
        Atx::parse(&bad_chunk),
        Err(Error::Malformed { .. })
    ));
}

#[test]
fn detection() {
    let atr = atr_bytes(128, 720);
    let car = Car::new(1, &pattern(8192, 0)).encode();
    let atxb = atx(1, &[]).encode();
    let cas = boot_tape("", 0x700, 0x700, &[1]).encode();
    let x = xex(&[(0x2000, &[0], true)]);
    let xfd = Disk::blank(128, 720, BootLayout::Uniform).encode_xfd();
    let rom = pattern(16384, 0);
    for (bytes, kind) in [
        (&atr, Kind::Atr),
        (&car, Kind::Car),
        (&atxb, Kind::Atx),
        (&cas, Kind::Cas),
        (&x, Kind::Xex),
        (&xfd, Kind::Xfd),
        (&rom, Kind::Rom),
    ] {
        assert_eq!(Kind::guess(bytes, None), Ok(kind));
        let (k, _) = Image::parse(bytes, None, None).expect("parses");
        assert_eq!(k, kind);
    }
    assert_eq!(Kind::guess(&rom, Some("XFD")), Ok(Kind::Xfd));
    assert_eq!(Kind::guess(&[1, 2, 3], Some("com")), Ok(Kind::Xex));
    assert_eq!(Kind::guess(&[1, 2, 3], None), Err(Error::Unknown));
    assert_eq!(Kind::from_name("ATX"), Some(Kind::Atx));
    assert!(matches!(
        Image::parse(&rom, Some(Kind::Atr), None),
        Err(Error::Signature("ATR"))
    ));
}
