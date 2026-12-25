use relift_cpu_arm32::decode::{Profile, decode_a32_for, decode_t16_for};
use relift_cpu_arm32_analyze::Loc;
use relift_wince::Program;
use relift_wince::program::{IMPORT_BASE, ProgramError, Symbol};

use crate::common::*;

fn program() -> Program {
    Program::parse(&pe(&Spec::v4())).expect("a CE ARM program")
}

#[test]
fn the_image_is_mapped_at_its_preferred_base_with_the_iat_bound() {
    let p = program();
    assert_eq!(p.base, BASE);
    assert_eq!(p.profile, Profile::V5te);
    assert_eq!(p.word(START), Some(0xe92d4010));
    assert_eq!(p.word(SLOT_ORD1), Some(IMPORT_BASE));
    assert_eq!(p.word(SLOT_TICK), Some(IMPORT_BASE + 4));
    assert_eq!(p.word(SLOT_GX1), Some(IMPORT_BASE + 28));
    assert!(p.is_code(START));
    assert!(!p.is_code(SLOT_ORD1));
}

#[test]
fn imports_are_numbered_in_table_order_with_their_symbols() {
    let p = program();
    assert_eq!(p.imports.len(), 8);
    let tick = p.import_at(SLOT_TICK).expect("tick");
    assert_eq!((tick.id, tick.dll.as_str()), (1, "coredll.dll"));
    assert_eq!(tick.symbol, Symbol::Ordinal(2));
    let named = p.import_at(SLOT_NAMED).expect("named");
    assert_eq!(named.symbol, Symbol::Name("GetTickCount".into()));
    let gx = p.import_at(SLOT_GX1).expect("gx");
    assert_eq!((gx.id, gx.dll.as_str()), (7, "gx.dll"));
    assert_eq!(gx.symbol, Symbol::Name("GXOpenDisplay".into()));
    assert_eq!(
        p.import_by_address(IMPORT_BASE + 8).map(|i| i.slot),
        Some(SLOT_DIRECT)
    );
    assert_eq!(p.import_by_address(IMPORT_BASE + 32), None);
    assert_eq!(p.import_by_address(IMPORT_BASE + 2), None);
    assert!(p.import_slots().contains(&SLOT_UNUSED));
}

#[test]
fn the_roots_are_the_entry_the_export_pdata_and_tls() {
    let p = program();
    let roots = p.roots();
    assert_eq!(p.entry, Some(Loc::rom(START, false)));
    for (addr, thumb) in [
        (START, false),
        (EXPORTED, false),
        (PDATA_ARM, false),
        (PDATA_THUMB, true),
        (TLS_CALLBACK, false),
    ] {
        assert!(roots.contains(&Loc::rom(addr, thumb)), "{addr:#x}");
    }
    assert_eq!(p.exports.len(), 1);
    assert_eq!(p.exports[0].name, "ExportedFn");
}

#[test]
fn relocated_code_words_are_pointer_candidates_and_data_words_are_not() {
    let p = program();
    let c = p.pointer_candidates();
    assert!(c.contains(&Loc::rom(VMETH0, false)));
    assert!(c.contains(&Loc::rom(VMETH1, false)));
    assert!(c.contains(&Loc::rom(NOT_CODE, false)));
    assert_eq!(c.len(), 3);
    assert_eq!(p.relocated.len(), 4);
}

#[test]
fn a_thumb_machine_and_a_dll_without_roots_load() {
    let mut s = Spec::v4();
    s.machine = 0x1C2;
    s.entry = 0;
    let p = Program::parse(&pe(&s)).expect("loads");
    assert_eq!(p.entry, None);
    assert!(!p.roots().is_empty());
}

#[test]
fn mips_and_sh_images_are_refused_with_a_named_error() {
    for machine in [0x166u16, 0x169, 0x1A2, 0x1A6] {
        let mut s = Spec::v4();
        s.machine = machine;
        match Program::parse(&pe(&s)) {
            Err(ProgramError::Cpu { machine: m, name }) => {
                assert_eq!(m, machine);
                assert!(!name.is_empty());
            }
            other => panic!("{machine:#x}: {other:?}"),
        }
    }
    let mut s = Spec::v4();
    s.machine = 0x1A2;
    let e = Program::parse(&pe(&s)).expect_err("refused");
    assert!(e.to_string().contains("not lifted yet"));
}

#[test]
fn a_desktop_subsystem_and_a_data_entry_are_refused() {
    let mut s = Spec::v4();
    s.subsystem = 2;
    assert!(matches!(
        Program::parse(&pe(&s)),
        Err(ProgramError::Image(_))
    ));
    let mut s = Spec::v4();
    s.entry = RDATA;
    assert_eq!(
        Program::parse(&pe(&s)).expect_err("refused"),
        ProgramError::Entry(BASE + RDATA)
    );
}

#[test]
fn armv5te_decodes_every_encoding_armv4t_does() {
    let mut x = 0x9E37_79B9_7F4A_7C15u64;
    let mut next = move || {
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        x
    };
    for _ in 0..300_000 {
        let w = (next() >> 16) as u32 & 0x0FFF_FFFF | 0xE000_0000;
        if decode_a32_for(w, Profile::V4t).is_some() {
            assert!(decode_a32_for(w, Profile::V5te).is_some(), "{w:#010x}");
        }
    }
    for h in 0..=u16::MAX {
        if decode_t16_for(h, Profile::V4t).is_some() && h >> 11 != 0b11101 {
            assert!(decode_t16_for(h, Profile::V5te).is_some(), "{h:#06x}");
        }
    }
}
