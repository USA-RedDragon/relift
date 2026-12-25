//! The 64DD disk formats over synthetic images.

use relift_n64_formats::disk::{
    self, BLOCK_SIZES, LBA_COUNT, NDD_SIZE, PHYSICAL_SIZE, Region, lba_is_rom, lba_size,
    lba_to_physical, ram_lba_range, rom_lba_range,
};
use relift_n64_formats::synth::{self, filler};
use relift_n64_formats::{Disk, DiskFormat, Error};

const LOAD: u32 = 0x8000_0400;

fn sys_zero() -> Vec<u8> {
    vec![0; 0xE8]
}

#[test]
fn round_trip_all_types() {
    for t in 0..7u8 {
        let boot = filler(7 + u32::from(t), 40_000);
        let ndd = synth::disk(t, LOAD, &boot);
        assert_eq!(ndd.len(), NDD_SIZE);
        assert_eq!(DiskFormat::detect(&ndd).unwrap(), DiskFormat::Ndd);
        let d = Disk::parse(&ndd).unwrap();
        assert_eq!(d.physical.len(), PHYSICAL_SIZE);
        assert_eq!(d.disk_type, t);
        assert!(!d.dev);
        assert_eq!(d.region, Region::Japan);
        assert_eq!(&d.id, b"SYNT");
        assert_eq!(d.load_info().load_addr, LOAD);
        assert!(d.to_ndd() == ndd, "type {t}");
        assert!(d.lba_order() == ndd);
        assert_eq!(&d.read_lba(24)[..64], &boot[..64]);
        let again = Disk::parse(&d.physical).unwrap();
        assert!(again.to_ndd() == ndd);
    }
}

#[test]
fn d64_places_data_like_ndd() {
    let boot = filler(3, 50_000);
    for t in [0u8, 4] {
        let ndd = Disk::parse(&synth::disk(t, LOAD, &boot)).unwrap();
        let img = synth::d64(t, LOAD, &boot);
        assert_eq!(DiskFormat::detect(&img).unwrap(), DiskFormat::D64);
        let d = Disk::parse(&img).unwrap();
        assert!(d.dev);
        assert_eq!(d.region, Region::Dev);
        assert_eq!(d.disk_type, t);
        assert_eq!(&d.id, b"SYNT");
        assert_eq!(d.load_info().load_addr, LOAD);
        let mut n = 0;
        let mut left = boot.len();
        while left > 0 {
            let size = lba_size(t, 24 + n) as usize;
            let used = left.min(size);
            assert_eq!(&d.read_lba(24 + n)[..used], &ndd.read_lba(24 + n)[..used]);
            left -= used;
            n += 1;
        }
        assert!(d.read_lba(24 + n).iter().all(|&b| b == 0));
    }
}

#[test]
fn size_detection_and_errors() {
    assert_eq!(DiskFormat::from_len(NDD_SIZE), Some(DiskFormat::Ndd));
    assert_eq!(
        DiskFormat::from_len(PHYSICAL_SIZE),
        Some(DiskFormat::Physical)
    );
    assert_eq!(DiskFormat::from_len(0x5000), Some(DiskFormat::D64));
    assert_eq!(DiskFormat::from_len(0x4F07), None);
    assert_eq!(DiskFormat::from_len(0x3D79140), None);
    assert!(matches!(Disk::parse(&[0; 100]), Err(Error::TooShort(100))));
    assert!(matches!(
        DiskFormat::detect(&vec![0; 0x5000]),
        Err(Error::Disk(_))
    ));
    let mut img = synth::d64(0, LOAD, &[1; 10]);
    img.push(0);
    assert!(Disk::parse(&img).is_err());
    assert!(Disk::parse(&vec![0; NDD_SIZE]).is_err());
}

#[test]
fn known_offsets() {
    let s = sys_zero();
    assert_eq!(lba_to_physical(0, &s, 0).unwrap(), (0, 0x4D08));
    assert_eq!(lba_to_physical(0, &s, 1).unwrap(), (0x4D08, 0x4D08));
    assert_eq!(lba_to_physical(0, &s, 3).unwrap(), (0x9A10, 0x4D08));
    assert_eq!(lba_to_physical(0, &s, 2).unwrap(), (0xE718, 0x4D08));
    assert_eq!(lba_to_physical(0, &s, 0x124).unwrap(), (0x5F15E0, 0x47B8));
    assert_eq!(lba_to_physical(0, &s, 0x248).unwrap(), (0xB79D00, 0x4510));
    assert_eq!(
        lba_to_physical(0, &s, 0x35A).unwrap(),
        (0x28A1E00 + 0x91 * 0x4510 * 2 + 0x4510, 0x4510)
    );
    assert!(lba_to_physical(0, &s, LBA_COUNT).is_err());
    assert!(lba_to_physical(7, &s, 0).is_err());
    let mut defect = sys_zero();
    for b in &mut defect[8..0x18] {
        *b = 1;
    }
    defect[0x20] = 0;
    assert_eq!(lba_to_physical(0, &defect, 0).unwrap().0, 2 * 0x4D08);
    assert_eq!(disk::block_size(8), BLOCK_SIZES[1]);
    assert_eq!(disk::block_size(15), BLOCK_SIZES[8]);
}

#[test]
fn ranges_are_disjoint_and_in_bounds() {
    for t in 0..7u8 {
        let s = sys_zero();
        let mut spans: Vec<(usize, usize)> = (0..LBA_COUNT)
            .map(|l| {
                let (o, n) = lba_to_physical(t, &s, l).unwrap();
                assert_eq!(n as u32, lba_size(t, l));
                (o, o + n)
            })
            .collect();
        spans.sort_unstable();
        for w in spans.windows(2) {
            assert!(w[0].1 <= w[1].0, "type {t}");
        }
        assert!(spans.last().unwrap().1 <= PHYSICAL_SIZE);
        let rom = rom_lba_range(t);
        let ram = ram_lba_range(t);
        assert_eq!(rom.start, 0);
        assert_eq!(rom.end, ram.start);
        assert_eq!(ram.end, LBA_COUNT);
        assert!(lba_is_rom(t, 0));
        assert_eq!(lba_is_rom(t, LBA_COUNT - 1), ram.is_empty());
    }
    assert_eq!(rom_lba_range(0), 0..0x5A2);
    assert_eq!(rom_lba_range(6), 0..LBA_COUNT);
}
