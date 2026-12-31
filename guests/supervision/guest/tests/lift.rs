//! Lifting a synthetic cartridge's code into units and the program file.

use relift_supervision::program::{self, Entry, Program};
use relift_supervision_analyze::{Config, analyze};

#[path = "../../analyze/tests/support/units.rs"]
mod units;
use units::image;

#[test]
fn every_instruction_found_is_lifted_into_the_unit_of_its_source() {
    let img = image();
    let r = analyze(&img, &[], Config::default());
    assert!(r.complete(), "{:?}", r.unresolved);
    let l = program::lift(&r.code, &r.switches, [0; 32]);
    assert!(l.unlifted.is_empty(), "{:?}", l.unlifted);
    let n: usize = l.code.iter().map(|u| u.instructions).sum();
    assert_eq!(n, r.code.len());
    assert_eq!(l.code.len(), 2);
    assert_eq!(l.entries.instructions, 3);
    let c: String = l
        .code
        .iter()
        .flat_map(|u| u.output.files.iter().map(|f| f.text.clone()))
        .collect();
    for s in [
        "sv_fixed_c000",
        "sv_bank0_8000",
        "rl_unit_sv_bank0",
        "rl_unit_sv_fixed",
    ] {
        assert!(c.contains(s), "{s}");
    }
}

#[test]
fn the_program_file_names_the_units_and_their_sources() {
    let img = image();
    let r = analyze(&img, &[], Config::default());
    let l = program::lift(&r.code, &r.switches, [0; 32]);
    let p = program::program_c(
        &Program {
            title: "synthetic",
            entry: Entry::Main,
        },
        &l,
    );
    for s in [
        "&rl_unit_sv_entries",
        "{0u, &rl_unit_sv_bank0}",
        "{SV_SRC_FIXED, &rl_unit_sv_fixed}",
        "rl_sv_main",
        "banked, 2u",
    ] {
        assert!(p.contains(s), "{s}: {p}");
    }
    let rom = program::rom_c(&[0x55; 16]);
    assert!(rom.contains("rl_sv_rom_len = 16u"));
}

#[test]
fn banks_with_the_same_code_share_one_unit() {
    let img = units::shared();
    let r = analyze(&img, &[], Config::default());
    assert!(r.complete(), "{:?}", r.unresolved);
    let l = program::lift(&r.code, &r.switches, [0; 32]);
    assert!(l.unlifted.is_empty(), "{:?}", l.unlifted);
    let shared: Vec<Vec<_>> = l.code.iter().map(|u| u.sources.clone()).collect();
    assert!(shared.contains(&vec![0, 1, 3]), "{shared:?}");
    assert_eq!(l.code.len(), 3, "{shared:?}");
    let p = program::program_c(
        &Program {
            title: "synthetic",
            entry: Entry::Main,
        },
        &l,
    );
    assert!(p.contains("banked, 5u }"), "{p}");
}
