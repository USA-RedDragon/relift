//! The Atari ST readers against synthetic inputs.

use relift_atarist_formats::boot::{BootSector, EXECUTABLE_SUM, word_sum};
use relift_atarist_formats::rom::{self, CartKind};
use relift_atarist_formats::synth::{self, floppy, make_bootable, program};
use relift_atarist_formats::{Error, Fat, Geometry, Image, Kind, Program, Sectors, Volume, detect};

const DSDD: Geometry = Geometry {
    tracks: 80,
    sides: 2,
    sectors: 9,
};
const SSDD: Geometry = Geometry {
    tracks: 80,
    sides: 1,
    sectors: 9,
};

fn pattern(n: usize, seed: u8) -> Vec<u8> {
    (0..n)
        .map(|i| (i as u8).wrapping_mul(31).wrapping_add(seed))
        .collect()
}

#[test]
fn boot_sector_parameter_block_and_executable_sum() {
    let mut raw = floppy(DSDD, &[]);
    let b = BootSector::parse(&raw).expect("512 bytes");
    assert_eq!(b.bpb.bytes_per_sector, 512);
    assert_eq!(b.bpb.sectors_per_track, 9);
    assert_eq!(b.bpb.sides, 2);
    assert_eq!(b.bpb.total_sectors, 1440);
    assert_eq!(b.bpb.geometry(), Some(DSDD));
    assert_eq!(b.serial, 0x56_3412);
    assert!(!b.executable);
    make_bootable(&mut raw, &[0x4E, 0x75]);
    let b = BootSector::parse(&raw).expect("512 bytes");
    assert!(b.executable);
    assert_eq!(word_sum(&raw[..512]), EXECUTABLE_SUM);
    assert_eq!(b.branch, Some(0x1E));
    assert_eq!(&raw[0x1E..0x20], &[0x4E, 0x75]);
    assert!(BootSector::parse(&raw[..100]).is_err());
}

#[test]
fn fat12_lists_and_reads_files_across_clusters_and_directories() {
    let big = pattern(5000, 3);
    let small = b"hello".to_vec();
    let prg = program(&[0x4E, 0x75], &[], 0, &[]);
    let raw = floppy(
        DSDD,
        &[
            ("README.TXT", &small),
            ("DATA.BIN", &big),
            ("AUTO/START.PRG", &prg),
            ("EMPTY.DAT", &[]),
        ],
    );
    let v = Volume::new(&raw).expect("a volume");
    let fs = Fat::open(&v, v.geometry.tracks).expect("FAT12");
    let names: Vec<_> = fs
        .root()
        .expect("root")
        .into_iter()
        .map(|e| e.name)
        .collect();
    assert_eq!(names, ["README.TXT", "DATA.BIN", "EMPTY.DAT", "AUTO"]);
    assert_eq!(fs.read("readme.txt").expect("file"), small);
    assert_eq!(fs.read("DATA.BIN").expect("file"), big);
    assert_eq!(fs.read("auto/start.prg").expect("file"), prg);
    assert_eq!(fs.read("EMPTY.DAT").expect("file"), Vec::<u8>::new());
    assert!(matches!(fs.read("NOPE.TXT"), Err(Error::NotFound(_))));
    assert!(matches!(fs.read("NOPE/X.PRG"), Err(Error::NotFound(_))));
    let walk: Vec<_> = fs
        .walk()
        .expect("walk")
        .into_iter()
        .map(|(p, _)| p)
        .collect();
    assert_eq!(
        walk,
        [
            "README.TXT",
            "DATA.BIN",
            "EMPTY.DAT",
            "AUTO",
            "AUTO/START.PRG"
        ]
    );
    assert_eq!(
        fs.chain(3).expect("chain").len(),
        5,
        "5000 bytes in 1 KiB clusters"
    );
}

#[test]
fn fat12_rejects_a_looping_chain() {
    let raw = floppy(SSDD, &[("A.BIN", &pattern(3000, 1))]);
    let mut bad = raw.clone();
    let fat = 512;
    bad[fat + 3] = 0x02;
    bad[fat + 4] &= 0xF0;
    let v = Volume::new(&bad).expect("a volume");
    let fs = Fat::open(&v, v.geometry.tracks).expect("FAT12");
    assert_eq!(fs.next(2), 2);
    assert!(fs.read("A.BIN").is_err());
}

#[test]
fn prg_header_and_relocation() {
    let mut text = vec![0u8; 600];
    text[0..2].copy_from_slice(&[0x4E, 0xF9]);
    text[2..6].copy_from_slice(&0x10u32.to_be_bytes());
    text[400..404].copy_from_slice(&0x20u32.to_be_bytes());
    let data = 0x24u32.to_be_bytes();
    let file = program(&text, &data, 100, &[2, 400, 600]);
    assert_eq!(detect::kind(&file).expect("detect"), Kind::Program);
    let p = Program::parse(&file).expect("a program");
    assert_eq!((p.text_len, p.data_len, p.bss_len), (600, 4, 100));
    assert!(!p.absolute);
    assert_eq!(p.relocations, [2, 400, 600]);
    let r = p.relocate(0x1_0000);
    assert_eq!(&r[2..6], &0x1_0010u32.to_be_bytes());
    assert_eq!(&r[400..404], &0x1_0020u32.to_be_bytes());
    assert_eq!(&r[600..604], &0x1_0024u32.to_be_bytes());
    let none = program(&[0x4E, 0x75], &[], 0, &[]);
    assert!(
        Program::parse(&none)
            .expect("no fixups")
            .relocations
            .is_empty()
    );
}

#[test]
fn prg_rejects_bad_tables() {
    let good = program(&[0; 8], &[], 0, &[2, 4]);
    assert_eq!(Program::parse(&good).expect("good").relocations, [2, 4]);
    let mut odd = good.clone();
    let last = odd.len() - 2;
    odd[last] = 3;
    assert!(matches!(Program::parse(&odd), Err(Error::Invalid { .. })));
    let outside = program(&[0; 8], &[], 0, &[6]);
    assert!(matches!(
        Program::parse(&outside),
        Err(Error::Invalid { .. })
    ));
    let mut unended = good.clone();
    unended.pop();
    assert!(matches!(
        Program::parse(&unended),
        Err(Error::Truncated { .. })
    ));
    let mut long = good.clone();
    long[2..6].copy_from_slice(&0x1000u32.to_be_bytes());
    assert!(matches!(
        Program::parse(&long),
        Err(Error::Truncated { .. })
    ));
    assert!(matches!(
        Program::parse(&[0x60, 0x1B, 0, 0]),
        Err(Error::Truncated { .. })
    ));
    let mut bad = good;
    bad[1] = 0x1B;
    assert!(matches!(Program::parse(&bad), Err(Error::BadMagic { .. })));
}

#[test]
fn tos_rom_header() {
    let r = synth::tos_rom(192 << 10, 0x00FC_0000, 0x0104, true);
    assert_eq!(detect::kind(&r).expect("detect"), Kind::Tos);
    let h = rom::tos(&r).expect("a header");
    assert_eq!(
        (h.version, h.base, h.reset),
        (0x0104, 0x00FC_0000, 0x00FC_0030)
    );
    assert!(h.pal());
    assert_eq!(h.country(), 0);
    let r = synth::tos_rom(256 << 10, 0x00E0_0000, 0x0206, false);
    assert!(!rom::tos(&r).expect("a header").pal());
    assert!(rom::tos(&synth::tos_rom(192 << 10, 0x0010_0000, 0x0104, true)).is_err());
    assert!(rom::tos(&vec![0u8; 100 << 10]).is_err());
}

#[test]
fn cartridges() {
    let c = synth::cartridge(&["ONE.PRG", "TWO.TOS"]);
    assert_eq!(detect::kind(&c).expect("detect"), Kind::Cartridge);
    let cart = rom::cartridge(&c).expect("a cartridge");
    let CartKind::Application(progs) = cart.kind else {
        panic!("application cartridge");
    };
    let names: Vec<_> = progs.iter().map(|p| p.name.as_str()).collect();
    assert_eq!(names, ["ONE.PRG", "TWO.TOS"]);
    assert_eq!(progs[1].run, 0x00FA_1004);
    let mut headed = vec![0u8; 4];
    headed.extend_from_slice(&c);
    assert_eq!(rom::cartridge(&headed).expect("headed").rom, c);
    let mut diag = vec![0u8; rom::CART_SIZE];
    diag[0..4].copy_from_slice(&rom::CART_DIAGNOSTIC.to_be_bytes());
    assert_eq!(
        rom::cartridge(&diag).expect("diag").kind,
        CartKind::Diagnostic
    );
    let mut looped = c.clone();
    looped[4..8].copy_from_slice(&0x00FA_0004u32.to_be_bytes());
    assert!(rom::cartridge(&looped).is_err());
    assert!(rom::cartridge(&[0; 10]).is_err());
}

#[test]
fn volume_sectors_follow_the_parameter_block() {
    let mut raw = floppy(DSDD, &[]);
    for (i, b) in raw.iter_mut().enumerate().skip(512 * 20) {
        *b = (i / 512) as u8;
    }
    let v = Volume::new(&raw).expect("a volume");
    assert_eq!(v.geometry, DSDD);
    let lsn = (3 * 2 + 1) * 9 + 4;
    assert_eq!(v.sector(3, 1, 5).expect("present")[0], lsn as u8);
    assert_eq!(DSDD.chs(lsn as u32), (3, 1, 5));
    assert!(matches!(v.sector(3, 1, 10), Err(Error::NoSector { .. })));
    assert!(matches!(v.sector(80, 0, 1), Err(Error::NoSector { .. })));
    assert!(matches!(
        Volume::new(&raw[..raw.len() - 512]),
        Err(Error::Truncated { .. })
    ));
    let mut blank = raw.clone();
    blank[..512].fill(0);
    assert!(matches!(Volume::new(&blank), Err(Error::Invalid { .. })));
    assert_eq!(Volume::new(&[]).unwrap_err(), Error::Empty);
}

#[test]
fn detect_and_parse() {
    let raw = floppy(SSDD, &[]);
    assert_eq!(detect::kind(&raw).expect("detect"), Kind::Volume);
    let Image::Volume(v) = detect::parse(&raw, None).expect("parse") else {
        panic!("a volume");
    };
    assert_eq!(v.geometry, SSDD);
    assert_eq!(detect::kind(&[1, 2, 3]).unwrap_err(), Error::Unrecognised);
    assert_eq!(detect::kind(&[]).unwrap_err(), Error::Empty);
    assert!(detect::parse(&raw, Some(Kind::Program)).is_err());
    assert_eq!(Kind::Tos.name(), "tos");
}
