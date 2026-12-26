//! Lifting a synthetic HuCard's code (hand-assembled HuC6280, no game
//! data) into units and the program file.

use relift_pce::program::{self, Entry, Program, UnitTag};
use relift_pce_analyze::{Config, analyze};
use relift_pce_formats::{Mapper, System};

const BANK: usize = 0x2000;

/// Bank 0 at `$E000`: SEI, CSH, MPR0 = `$FF`, MPR1 = `$F8`, S = `$FF`,
/// MPR2 = bank 3, a call into it, a copy of a two-byte routine into work
/// RAM at `$2200` and a call to it, then a loop. Bank 3 at `$4000`:
/// `LDA #1; RTS`. Every vector is `$E000`.
fn card() -> Vec<u8> {
    let mut rom = vec![0xFFu8; 4 * BANK];
    let main: &[u8] = &[
        0x78, 0xD4, 0xA9, 0xFF, 0x53, 0x01, 0xA9, 0xF8, 0x53, 0x02, 0xA2, 0xFF, 0x9A, 0xA9, 0x03,
        0x53, 0x04, 0x20, 0x00, 0x40, 0xA9, 0xEA, 0x8D, 0x00, 0x22, 0xA9, 0x60, 0x8D, 0x01, 0x22,
        0x20, 0x00, 0x22, 0x80, 0xFE,
    ];
    rom[..main.len()].copy_from_slice(main);
    rom[3 * BANK..3 * BANK + 3].copy_from_slice(&[0xA9, 0x01, 0x60]);
    for i in 0..5 {
        rom[BANK - 10 + i * 2..BANK - 8 + i * 2].copy_from_slice(&0xE000u16.to_le_bytes());
    }
    rom
}

#[test]
fn every_instruction_found_is_lifted_into_the_unit_of_its_bank_and_page() {
    let rom = card();
    let r = analyze(&rom, Config::new(Mapper::Plain, System::Pce));
    assert!(r.unresolved.is_empty(), "{:x?}", r.unresolved);
    let l = program::lift(&r, &rom, System::Pce, [0; 32]);
    assert!(l.unlifted.is_empty(), "{:?}", l.unlifted);
    let n: usize = l.code.iter().map(|u| u.instructions).sum();
    assert_eq!(n, r.instructions.len());
    assert_eq!(l.entries.instructions, 5);
    let tags: Vec<UnitTag> = l.code.iter().map(|u| u.tag).collect();
    assert!(
        tags.contains(&UnitTag::Rom { bank: 0, page: 7 }),
        "{tags:?}"
    );
    assert!(
        tags.contains(&UnitTag::Rom { bank: 3, page: 2 }),
        "{tags:?}"
    );
    assert!(
        tags.contains(&UnitTag::Ram { page: 1, copy: 0 }),
        "{tags:?}"
    );
    let ram = l
        .code
        .iter()
        .find(|u| matches!(u.tag, UnitTag::Ram { .. }))
        .expect("a RAM unit");
    assert_eq!(ram.runs, vec![(0x2200, vec![0xEA])]);
    assert!(l.code.iter().any(|u| u.runs == [(0x2201, vec![0x60])]));
    let c: String = l
        .code
        .iter()
        .flat_map(|u| u.output.files.iter().map(|f| f.text.clone()))
        .collect();
    for s in [
        "pce_b000_e000",
        "pce_b003_4000",
        "pce_ram0_2200",
        "rl_unit_pce_b000p7",
        "rl_unit_pce_b003p2",
        "rl_unit_pce_ram0p1",
    ] {
        assert!(c.contains(s), "{s}");
    }
}

#[test]
fn the_program_file_names_the_units_their_banks_and_ram_runs() {
    let rom = card();
    let r = analyze(&rom, Config::new(Mapper::Plain, System::Pce));
    let l = program::lift(&r, &rom, System::Pce, [0; 32]);
    let p = program::program_c(
        &Program {
            title: "synthetic",
            entry: Entry::Main,
            system: System::Pce,
            mapper: Mapper::Plain,
        },
        &l,
    );
    for s in [
        "&rl_unit_pce_entries",
        "{0u, &rl_unit_pce_b000p7, NULL, 0u}",
        "{3u, &rl_unit_pce_b003p2, NULL, 0u}",
        "{PCE_SRC_RAM, &rl_unit_pce_ram0p1, ram",
        "0xea,",
        "0x60,",
        "rl_pce_main",
        "PCE_SYSTEM_PCE, PCE_MAPPER_PLAIN",
        "banked, 4u",
    ] {
        assert!(p.contains(s), "{s}: {p}");
    }
    let rom_c = program::rom_c(&[0x55; 16]);
    assert!(rom_c.contains("rl_pce_rom_len = 16u"));
}

#[test]
fn the_supergrafx_map_keeps_its_32_kib_of_work_ram_as_memory() {
    use relift_ir::AddrClass;
    let pce = relift_pce::io_map_for(System::Pce);
    let sgx = relift_pce::io_map_for(System::SuperGrafx);
    assert_eq!(pce.class_of(0x1F_2000, true), AddrClass::Device);
    assert_eq!(sgx.class_of(0x1F_2000, true), AddrClass::Memory);
    assert_eq!(pce.class_of(0x1F_0000, true), AddrClass::Memory);
    assert_eq!(pce.class_of(0x00_4000, false), AddrClass::Memory);
    assert_eq!(pce.class_of(0x00_4000, true), AddrClass::Device);
    assert_eq!(pce.class_of(0x1F_E000, false), AddrClass::Device);
}

#[test]
fn ram_versions_match_their_own_bytes_and_share_the_return_instruction() {
    use relift_pce_analyze::{CodeSrc, Insn, Loc};
    let rom = card();
    let mut report = analyze(&rom, Config::new(Mapper::Plain, System::Pce));
    for phys in [0x1f0200, 0x1f2200] {
        report.instructions.insert(
            Loc {
                phys,
                logical: 0x2200,
                src: CodeSrc::Ram { bytes: vec![0xe8] },
            },
            Insn {
                len: 1,
                ..Insn::default()
            },
        );
    }
    let lifted = program::lift(&report, &rom, System::Pce, [0; 32]);
    let mut guards: Vec<_> = lifted
        .code
        .iter()
        .flat_map(|unit| unit.runs.clone())
        .collect();
    guards.sort();
    assert_eq!(
        guards,
        [
            (0x2200, vec![0xe8]),
            (0x2200, vec![0xea]),
            (0x2201, vec![0x60])
        ]
    );
}
