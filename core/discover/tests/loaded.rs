use relift_discover::loaded::{LoadRange, LoadSite, RamAddress};

fn site() -> LoadSite {
    LoadSite {
        cpu: 1,
        mode: 0,
        pc: 0x6100,
    }
}

fn destination(addr: u64) -> RamAddress {
    RamAddress {
        cpu: 1,
        memory: 0,
        mode: 0,
        addr,
    }
}

#[test]
fn entered_load_preserves_exact_provenance_and_mapping() {
    let load = LoadRange::new(site(), "disc-data", 0x1800, destination(0x9000), 0x800).unwrap();
    assert_eq!(load.site(), site());
    assert_eq!(load.source(), &"disc-data");
    assert_eq!(load.source_range(), 0x1800..0x2000);
    assert_eq!(load.destination_range(), 0x9000..0x9800);
    let code = load.entered_at(destination(0x9010)).unwrap();
    assert_eq!(code.entry(), destination(0x9010));
    assert_eq!(code.entry_source_offset(), 0x1810);
}

#[test]
fn only_a_transfer_into_the_same_mapping_proves_entry() {
    let load = LoadRange::new(site(), (), 0, destination(0x9000), 0x800).unwrap();
    for bad in [
        destination(0x8fff),
        destination(0x9800),
        RamAddress {
            cpu: 0,
            ..destination(0x9000)
        },
        RamAddress {
            mode: 1,
            ..destination(0x9000)
        },
        RamAddress {
            memory: 1,
            ..destination(0x9000)
        },
    ] {
        assert!(load.entered_at(bad).is_none(), "accepted {bad:?}");
    }
}

#[test]
fn overlapping_destinations_require_the_same_mapping_and_a_shared_byte() {
    let load = LoadRange::new(site(), (), 0, destination(0x7000), 8).unwrap();
    for (addr, expected) in [
        (0x6ff8, false),
        (0x6ff9, true),
        (0x7000, true),
        (0x7007, true),
        (0x7008, false),
    ] {
        let other = LoadRange::new(site(), (), 8, destination(addr), 8).unwrap();
        assert_eq!(load.overlaps(&other), expected);
        assert_eq!(other.overlaps(&load), expected);
    }
    let bank = RamAddress {
        memory: 1,
        ..destination(0x7000)
    };
    assert!(!load.overlaps(&LoadRange::new(site(), (), 0, bank, 8).unwrap()));
}

#[test]
fn empty_and_wrapping_loads_do_not_describe_executable_media() {
    for (src, dst, size) in [(0, 0, 0), (u64::MAX, 0, 1), (0, u64::MAX, 1)] {
        assert!(LoadRange::new(site(), (), src, destination(dst), size).is_none());
    }
}
