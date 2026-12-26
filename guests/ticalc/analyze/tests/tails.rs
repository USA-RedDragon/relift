use relift_cpu_z80_analyze::{CodeSrc, Loc, UnresolvedKind};
use relift_ticalc_analyze::analyze;
use relift_ticalc_formats::Model;

#[test]
fn imbalanced_tail_is_discovered_and_follows_the_popped_word() {
    let mut rom = vec![0xff; 0x8000];
    rom[..9].copy_from_slice(&[0x31, 0xf0, 0xff, 0xcd, 0x10, 0, 0x00, 0x18, 0xfe]);
    rom[0x10..0x17].copy_from_slice(&[0x01, 0x50, 0, 0xc5, 0xc3, 0x40, 0]);
    rom[0x40] = 0xc9;
    rom[0x50..0x52].copy_from_slice(&[0x18, 0xfe]);
    let report = analyze(&rom, Model::Ti84pse);
    let loc = |addr| Loc {
        addr,
        src: CodeSrc::Rom { bank: 0 },
    };
    assert_eq!(report.instructions.get(&loc(0x40)), Some(&1));
    assert_eq!(report.instructions.get(&loc(0x50)), Some(&2));
    assert!(!report.instructions.contains_key(&loc(0x6)));
    assert!(report.unresolved[&loc(0x40)].contains(&UnresolvedKind::StackImbalance));
    assert!(!report.stats.truncated);
}

#[test]
fn page_hint_never_skips_the_rst_vector_or_its_actual_return() {
    let mut rom = vec![0xff; 0x8000];
    rom[..8].copy_from_slice(&[0x31, 0xf0, 0xff, 0xe7, 1, 0, 0x18, 0xfe]);
    rom[0x20..0x23].copy_from_slice(&[0xc3, 0x30, 0]);
    rom[0x30..0x36].copy_from_slice(&[0xe1, 0x23, 0x23, 0xe5, 0xc9, 0x76]);
    rom[0x4100..0x4102].copy_from_slice(&[0x18, 0xfe]);
    rom[0x7ffd..].copy_from_slice(&[0xc3, 0x00, 0x41]);
    let r = analyze(&rom, Model::Ti84pse);
    for (addr, bank) in [(0x20, 0), (0x34, 0), (0x06, 0), (0x4100, 1)] {
        assert!(
            r.instructions.contains_key(&Loc {
                addr,
                src: CodeSrc::Rom { bank }
            }),
            "{addr:04x} in bank {bank}"
        );
    }
    assert!(!r.stats.truncated);
}

#[test]
fn a_seed_does_not_resolve_the_handlers_indirect_jump() {
    let mut rom = vec![0xff; 0x8000];
    rom[..8].copy_from_slice(&[0x31, 0xf0, 0xff, 0xe7, 1, 0, 0x18, 0xfe]);
    rom[0x20..0x23].copy_from_slice(&[0xc3, 0x30, 0]);
    rom[0x30] = 0xe9;
    rom[0x4100..0x4102].copy_from_slice(&[0x18, 0xfe]);
    rom[0x7ffd..].copy_from_slice(&[0xc3, 0x00, 0x41]);
    let r = analyze(&rom, Model::Ti84pse);
    assert!(r.instructions.contains_key(&Loc {
        addr: 0x4100,
        src: CodeSrc::Rom { bank: 1 },
    }));
    assert!(
        r.unresolved[&Loc {
            addr: 0x30,
            src: CodeSrc::Rom { bank: 0 },
        }]
            .contains(&UnresolvedKind::Jump)
    );
    assert!(!r.stats.truncated);
}

#[test]
fn discovery_keeps_both_encodings_at_a_flash_window_boundary() {
    let mut rom = vec![0xff; 0xc000];
    rom[..18].copy_from_slice(&[
        0xdb, 0xaa, 0xe6, 1, 0x28, 5, 0x3e, 1, 0x18, 3, 0x00, 0x3e, 2, 0xd3, 6, 0xc3, 0xfe, 0x3f,
    ]);
    rom[0x3ffe..0x4000].copy_from_slice(&[0xc3, 0x08]);
    rom[0x4000] = 1;
    rom[0x8000] = 2;
    rom[0x108..0x10a].copy_from_slice(&[0x18, 0xfe]);
    rom[0x208..0x20a].copy_from_slice(&[0x18, 0xfe]);
    let r = analyze(&rom, Model::Ti84pse);
    let encodings = &r.encodings[&Loc {
        addr: 0x3ffe,
        src: CodeSrc::Rom { bank: 0 },
    }];
    assert_eq!(encodings, &[vec![0xc3, 8, 1], vec![0xc3, 8, 2]].into());
    assert!(!r.stats.truncated);
}
