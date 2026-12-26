//! Lifting synthetic cartridges (`relift_pokemini_formats::synth` with
//! hand-assembled S1C88, never game data) into units and the program file.

use relift_cpu_s1c88::{ENTRIES, HALF};
use relift_pokemini::frontend::{self, code};
use relift_pokemini::program::{self, Entry, Program, UnitTag};
use relift_pokemini_analyze::{Config, analyze, slot};
use relift_pokemini_formats::synth::{Spec, jump, rom};

const LOOP: &[u8] = &[0xF1, 0xFF];

fn cart(code: &[(u32, &[u8])]) -> Vec<u8> {
    let mut v = vec![[0xFF; 6]; 27];
    v[0] = jump(slot(0), 0x2200);
    let mut r = rom(&Spec {
        len: 128 * 1024,
        vectors: Some(v),
        ..Spec::default()
    });
    for (at, bytes) in code {
        let o = *at as usize;
        r[o..o + bytes.len()].copy_from_slice(bytes);
    }
    r
}

fn text(u: &program::Unit) -> String {
    u.output.files.iter().map(|f| f.text.clone()).collect()
}

#[test]
fn every_instruction_found_is_lifted_into_the_cart_unit() {
    let rom = cart(&[
        (0x2200, &[0x32, 0x10, 0xE6, 0x0D, 0xF1, 0xFF]),
        (0x2210, LOOP),
    ]);
    let r = analyze(&rom, Config::default());
    assert!(r.unresolved.is_empty(), "{}", r.stop_report());
    let l = program::lift(&rom, &code(&r), [0; 32]);
    assert!(l.unlifted.is_empty(), "{:?}", l.unlifted);
    assert_eq!(l.cart.instructions, r.instructions.len());
    assert_eq!(l.entries.instructions, usize::from(ENTRIES));
    assert!(l.rams.is_empty());
    let c = text(&l.cart);
    assert!(c.contains("pokemini_002200"), "{c}");
    assert!(c.contains("rl_unit_pokemini_cart"));
    assert!(text(&l.entries).contains("pokemini_entry_127"));
}

#[test]
fn a_far_jump_into_bank_2_lifts_the_bank_2_blocks_at_their_block_addresses() {
    let rom = cart(&[
        (0x2200, &[0xCE, 0xC4, 0x02, 0xF3, 0xFB, 0x5E]),
        (0x1_0100, &[0xF2, 0xFE, 0xA1, 0xF1, 0xFF]),
        (0x2300, &[0xF8]),
    ]);
    let r = analyze(&rom, Config::default());
    assert!(r.unresolved.is_empty(), "{}", r.stop_report());
    assert!(r.blocks().contains(&(0x1_0100, 2)));
    let l = program::lift(&rom, &code(&r), [0; 32]);
    assert!(l.unlifted.is_empty(), "{:?}", l.unlifted);
    let c = text(&l.cart);
    for f in ["pokemini_010100", "pokemini_002300"] {
        assert!(c.contains(f), "{f}: {c}");
    }
    assert!(!c.contains("pokemini_008100"), "bank 1 is not lifted");
}

#[test]
fn a_conditional_call_lifts_its_taken_half() {
    let rom = cart(&[(0x2200, &[0xE8, 0x10, 0x00, 0xF1, 0xFF]), (0x2212, &[0xF8])]);
    let r = analyze(&rom, Config::default());
    assert!(r.unresolved.is_empty(), "{}", r.stop_report());
    let l = program::lift(&rom, &code(&r), [0; 32]);
    assert!(l.unlifted.is_empty(), "{:?}", l.unlifted);
    assert!(l.cart.instructions > r.instructions.len(), "the half block");
    let c = text(&l.cart);
    assert!(c.contains(&format!("{:x}", HALF | 0x2200)), "{c}");
}

#[test]
fn code_stored_to_ram_is_a_group_of_its_own() {
    let rom = cart(&[(
        0x2200,
        &[0xC5, 0x00, 0x18, 0xB5, 0xF8, 0xF2, 0xF9, 0xF5, 0xF1, 0xFF],
    )]);
    let r = analyze(&rom, Config::default());
    assert!(r.unresolved.is_empty(), "{}", r.stop_report());
    let l = program::lift(&rom, &code(&r), [0; 32]);
    assert_eq!(l.ram_groups, vec![vec![(0x1800, vec![0xF8])]]);
    assert_eq!(l.rams.len(), 1);
    assert_eq!(l.rams[0].tag, UnitTag::Ram(0));
    let p = program::program_c(
        &Program {
            title: "synthetic",
            entry: Entry::Main,
        },
        &l,
    );
    assert!(p.contains("{ 0x1800u, 1u, { 0xf8 } }"), "{p}");
    assert!(p.contains("&rl_unit_pokemini_r0"), "{p}");
}

#[test]
fn the_program_file_names_the_units_and_the_image() {
    let rom = cart(&[(0x2200, LOOP)]);
    let r = analyze(&rom, Config::default());
    let l = program::lift(&rom, &code(&r), [0; 32]);
    let p = program::program_c(
        &Program {
            title: "synthetic",
            entry: Entry::Main,
        },
        &l,
    );
    for s in [
        "&rl_unit_pokemini_entries",
        "&rl_unit_pokemini_cart",
        "rl_pokemini_rom_len",
        "units, 2u, rams, 0u",
        "rl_pokemini_main",
        "pokeminimain.h",
    ] {
        assert!(p.contains(s), "{s}: {p}");
    }
    let rc = program::rom_c(&[0x55; 16]);
    assert!(rc.contains("rl_pokemini_rom_len = 16u"));
    assert_eq!(frontend::slots(&r).keys().copied().collect::<Vec<_>>(), [0]);
    assert_eq!(frontend::entries().len(), usize::from(ENTRIES));
}
