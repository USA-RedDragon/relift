//! The QL media readers against synthetic images.

use relift_ql_formats::header::{HEADER_LEN, ZIP_QDOS_ID, with_xtcc};
use relift_ql_formats::mdv::{self, IMAGE_LEN, RECORD_LEN, checksum};
use relift_ql_formats::synth::{self, Density, File};
use relift_ql_formats::{
    Error, FileHeader, FileType, Floppy, Group, Job, Mdv, Rom, SystemRom, Variant, xtcc, zip_extra,
};

fn code(n: usize) -> Vec<u8> {
    (0..n).map(|i| (i * 7 + 3) as u8).collect()
}

fn files<'a>(big: &'a [u8], small: &'a [u8]) -> Vec<File<'a>> {
    vec![
        File {
            name: "boot",
            kind: FileType::Data,
            data_space: 0,
            data: small,
        },
        File {
            name: "prog_exe",
            kind: FileType::Exec,
            data_space: 0x1000,
            data: big,
        },
    ]
}

#[test]
fn a_microdrive_reads_back_its_files() {
    let big = code(3000);
    let small = b"10 PRINT 1\n".to_vec();
    let img = synth::mdv("SYNTH", 0x1234, &files(&big, &small));
    assert_eq!(img.len(), IMAGE_LEN);
    let m = Mdv::parse(&img).expect("the image reads");
    assert_eq!(m.name_text(), "SYNTH");
    assert_eq!(m.random, 0x1234);
    assert_eq!(m.sectors.len(), 255);
    assert_eq!(m.unformatted, 0);
    assert_eq!(m.bad_headers, 0);
    let used = 1 + 1 + 1 + (3000 + HEADER_LEN).div_ceil(512);
    assert_eq!(m.used_sectors(), used);
    assert_eq!(m.free_sectors(), 255 - used);
    let es = m.entries().expect("the directory reads");
    assert_eq!(es.len(), 2);
    assert_eq!(es[1].file, 2);
    assert_eq!(es[1].header.name_text(), "prog_exe");
    assert_eq!(es[1].header.kind, FileType::Exec);
    assert_eq!(es[1].header.data_space, 0x1000);
    assert_eq!(es[1].header.data_len(), 3000);
    let (_, data) = m.read("PROG_EXE").expect("the file reads");
    assert_eq!(data, big);
    let (_, data) = m.read("boot").expect("the file reads");
    assert_eq!(data, small);
    assert!(matches!(m.read("nothing"), Err(Error::NotFound(_))));
}

#[test]
fn microdrive_checksums_are_the_drivers() {
    assert_eq!(checksum(&[]), 0x0f0f);
    assert_eq!(checksum(&[1, 2, 0xff]), 0x0f0f + 0x102);
    let img = synth::mdv("C", 0, &[]);
    let r = &img[..RECORD_LEN];
    let s = checksum(&r[12..26]).to_le_bytes();
    assert_eq!(&r[26..28], &s);
}

#[test]
fn a_bad_data_checksum_breaks_only_that_file() {
    let big = code(1500);
    let small = b"x".to_vec();
    let mut img = synth::mdv("SYNTH", 1, &files(&big, &small));
    let m = Mdv::parse(&img).expect("the image reads");
    let rec = m
        .sectors
        .iter()
        .find(|s| s.block == Some((2, 1)))
        .expect("block 1 of file 2")
        .record;
    img[rec * RECORD_LEN + 52 + 100] ^= 0x55;
    let e = Mdv::parse(&img).expect_err("the map names a sector that does not read");
    assert!(matches!(e, Error::BadMap(_)), "{e}");
}

#[test]
fn a_bad_header_checksum_is_counted() {
    let mut img = synth::mdv("SYNTH", 1, &[]);
    img[14] ^= 1;
    let m = Mdv::parse(&img).expect("the image reads");
    assert_eq!(m.bad_headers, 1);
    assert_eq!(m.sectors.len(), 254);
}

#[test]
fn malformed_microdrives_are_rejected() {
    assert_eq!(Mdv::parse(&[]), Err(Error::Empty));
    assert!(matches!(
        Mdv::parse(&[0u8; 1000]),
        Err(Error::BadSize { len: 1000, .. })
    ));
    assert_eq!(Mdv::parse(&vec![0u8; IMAGE_LEN]), Err(Error::Unformatted));
    let mut img = synth::mdv("SYNTH", 1, &[]);
    let rec = 254 * RECORD_LEN;
    img[rec + mdv::OFF_BLOCK] = 0xfd;
    assert_eq!(Mdv::parse(&img), Err(Error::NoMap));
}

#[test]
fn a_double_density_floppy_reads_back() {
    let big = code(5000);
    let small = b"hello".to_vec();
    let img = synth::floppy(Density::Double, "FLP1", 7, &files(&big, &small));
    assert_eq!(img.len(), 737_280);
    let f = Floppy::parse(&img).expect("the floppy reads");
    assert_eq!(f.variant, Variant::Ql5a);
    assert_eq!(f.name_text(), "FLP1");
    assert_eq!((f.per_track, f.per_cylinder, f.cylinders), (9, 18, 80));
    assert_eq!(f.per_group, 3);
    assert_eq!(f.skew, 5);
    assert_eq!(f.groups.len(), 480);
    assert_eq!(f.groups[0], Group::Map(0));
    assert_eq!(f.groups[1], Group::File { file: 0, block: 0 });
    assert_eq!(f.directory_len(), 3 * HEADER_LEN);
    let es = f.entries().expect("the directory reads");
    assert_eq!(es.len(), 2);
    let (e, data) = f.read("prog_exe").expect("the file reads");
    assert_eq!(e.file, 2);
    assert_eq!(data, big);
    let (_, data) = f.read("BOOT").expect("the file reads");
    assert_eq!(data, small);
}

#[test]
fn the_sector_translation_follows_the_table_and_skew() {
    let img = synth::floppy(Density::Double, "T", 0, &[]);
    let f = Floppy::parse(&img).expect("the floppy reads");
    assert_eq!(f.offset(0), 0);
    assert_eq!(f.offset(1), 3 * 512);
    assert_eq!(f.offset(3), 9 * 512);
    assert_eq!(f.offset(18), (18 + 5) * 512);
    assert_eq!(f.offset(18 + 3), (27 + 5) * 512);
}

#[test]
fn a_high_density_floppy_reads_back() {
    let big = code(20_000);
    let small = b"y".to_vec();
    let img = synth::floppy(Density::High, "HD", 9, &files(&big, &small));
    assert_eq!(img.len(), 1_474_560);
    let f = Floppy::parse(&img).expect("the floppy reads");
    assert_eq!(f.variant, Variant::Ql5b);
    assert_eq!(f.groups.len(), 960);
    assert_eq!(f.groups[1], Group::Map(1));
    let (_, data) = f.read("prog_exe").expect("the file reads");
    assert_eq!(data, big);
}

#[test]
fn malformed_floppies_are_rejected() {
    assert_eq!(Floppy::parse(&[]), Err(Error::Empty));
    assert!(matches!(
        Floppy::parse(&[0u8; 700]),
        Err(Error::BadSize { .. })
    ));
    assert_eq!(Floppy::parse(&[0u8; 1024]), Err(Error::NotQl5));
    let mut img = synth::floppy(Density::Double, "T", 0, &[]);
    img[0x1c] = 0;
    img[0x1d] = 7;
    assert!(matches!(Floppy::parse(&img), Err(Error::BadGeometry(_))));
    let mut img = synth::floppy(Density::Double, "T", 0, &[]);
    img.truncate(img.len() - 512);
    assert!(matches!(Floppy::parse(&img), Err(Error::BadGeometry(_))));
}

#[test]
fn file_headers_round_trip() {
    let h = FileHeader {
        length: 1234,
        access: 0,
        kind: FileType::Exec,
        data_space: 0x2000,
        extra: 5,
        name: b"win1_prog".to_vec(),
        update: 0x1122_3344,
        version: 3,
        file_id: 9,
        backup: 7,
    };
    let b = h.to_bytes();
    assert_eq!(&b[0x0e..0x10], &[0, 9]);
    assert_eq!(FileHeader::parse(&b), Ok(h.clone()));
    let mut bad = b;
    bad[0x0f] = 37;
    assert!(matches!(FileHeader::parse(&bad), Err(Error::BadHeader(_))));
    assert!(matches!(
        FileHeader::parse(&b[..10]),
        Err(Error::BadHeader(_))
    ));
}

#[test]
fn the_xtcc_trailer_carries_the_data_space() {
    let v = with_xtcc(b"code", 0x4000);
    assert_eq!(&v[4..8], b"XTcc");
    assert_eq!(xtcc(&v), Some(0x4000));
    assert_eq!(xtcc(b"code"), None);
}

#[test]
fn the_zip_extra_field_carries_a_header() {
    let h = synth::header(&File {
        name: "game_exe",
        kind: FileType::Exec,
        data_space: 0x800,
        data: &[0; 10],
    });
    let mut extra = vec![0x55, 0x54, 1, 0, 0];
    for (sig, more) in [(&b"QZHD"[..], &[][..]), (&b"QDOS"[..], &b"02\0\0"[..])] {
        let mut e = extra.clone();
        e.extend_from_slice(&ZIP_QDOS_ID.to_le_bytes());
        e.extend_from_slice(&((4 + more.len() + 64) as u16).to_le_bytes());
        e.extend_from_slice(sig);
        e.extend_from_slice(more);
        e.extend_from_slice(&h.to_bytes());
        assert_eq!(zip_extra(&e), Ok(Some(h.clone())));
    }
    assert_eq!(zip_extra(&extra), Ok(None));
    extra.extend_from_slice(&ZIP_QDOS_ID.to_le_bytes());
    extra.extend_from_slice(&68u16.to_le_bytes());
    extra.extend_from_slice(b"ABCD");
    extra.extend_from_slice(&[0; 64]);
    assert!(matches!(zip_extra(&extra), Err(Error::BadHeader(_))));
}

#[test]
fn a_job_header_names_the_job() {
    let j = synth::job("Synth Job", &[0x4e, 0x75]);
    assert_eq!(&j[0..2], &[0x60, 18]);
    assert_eq!(&j[20..22], &[0x4e, 0x75]);
    assert_eq!(
        Job::parse(&j),
        Ok(Job {
            name: "Synth Job".into()
        })
    );
    assert!(matches!(Job::parse(&[0u8; 12]), Err(Error::BadJob(_))));
    let mut short = j.clone();
    short[9] = 200;
    assert!(matches!(Job::parse(&short), Err(Error::BadJob(_))));
}

#[test]
fn a_rom_header_lists_its_procedures() {
    let r = synth::rom(
        "SYNTH ROM",
        0x4000,
        &[("PLOT_IT", 0x200), ("CLS2", 0x220)],
        &[("PEEK2", 0x300)],
    );
    let h = Rom::parse(&r).expect("the ROM reads");
    assert_eq!(h.name, "SYNTH ROM");
    assert_eq!(h.procs_at, 20);
    assert_eq!(h.procs.len(), 2);
    assert_eq!(h.procs[0].name, "PLOT_IT");
    assert_eq!(h.procs[0].entry, 0x200);
    assert_eq!(h.procs[1].entry, 0x220);
    assert_eq!(h.functions.len(), 1);
    assert_eq!(h.functions[0].name, "PEEK2");
    assert_eq!(h.functions[0].entry, 0x300);
    let bare = synth::rom("X", 0x4000, &[], &[]);
    assert_eq!(Rom::parse(&bare).expect("reads").procs_at, 0);
    assert!(matches!(Rom::parse(&[0u8; 16]), Err(Error::BadRom(_))));
    let mut cut = r.clone();
    cut.truncate(30);
    assert!(matches!(Rom::parse(&cut), Err(Error::BadRom(_))));
}

#[test]
fn system_roms_give_their_vectors() {
    let mut r = vec![0u8; 0xc000];
    r[0..8].copy_from_slice(&[0, 3, 0x80, 0, 0, 0, 0x01, 0x2a]);
    let s = SystemRom::parse(&r).expect("the ROM reads");
    assert_eq!((s.ssp, s.pc, s.len), (0x38000, 0x12a, 0xc000));
    assert!(matches!(
        SystemRom::parse(&r[..0x8000]),
        Err(Error::BadSize { .. })
    ));
    r[4] = 1;
    assert!(matches!(SystemRom::parse(&r), Err(Error::BadRom(_))));
}
