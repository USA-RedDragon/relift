//! The units a synthetic cartridge lifts to: one per 64 KiB bank its code
//! came from, the 256 interrupt entries and one per form of the code in
//! internal RAM, every instruction a dispatch entry. The code is what
//! discovery finds in a cartridge built with `relift_ws_formats::synth`
//! and hand-assembled V30MZ bytes; never game data.

use relift_ws::frontend::Source;
use relift_ws::program::{self, Code};
use relift_ws_analyze::{CodeSrc, Config, Loc, analyze};
use relift_ws_formats::synth;

/// A 4-bank image. At 4000:0000 (offset 0): `CALL 0020` (E8 1D 00),
/// `MOV AL,01` (B0 01), `OUT C2,AL` (E6 C2), `CALL 2000:0040` (9A 40 00
/// 00 20), `CALL F000:0020` (9A 20 00 00 F0), `HLT` (F4), `JMP $` (EB
/// FE). At 4000:0020: `RET` (C3). Offset 0x10040, 2000:0040 with port 0xC2 at 1: `RETF`
/// (CB). Offset 0x30020, F000:0020 in the last bank: `RETF` (CB).
fn image() -> Vec<u8> {
    let mut rom = synth::rom(&synth::Spec {
        len: 0x4_0000,
        rom_size: 0x01,
        ..Default::default()
    });
    let code: [(usize, &[u8]); 4] = [
        (
            0x0,
            &[
                0xE8, 0x1D, 0x00, 0xB0, 0x01, 0xE6, 0xC2, 0x9A, 0x40, 0x00, 0x00, 0x20, 0x9A, 0x20,
                0x00, 0x00, 0xF0, 0xF4, 0xEB, 0xFE,
            ],
        ),
        (0x20, &[0xC3]),
        (0x1_0040, &[0xCB]),
        (0x3_0020, &[0xCB]),
    ];
    for (at, bytes) in code {
        rom[at..at + bytes.len()].copy_from_slice(bytes);
    }
    rom
}

#[test]
fn discovered_code_lifts_to_one_unit_per_bank_and_the_entries() {
    let rom = image();
    let r = analyze(&rom, Config::default()).expect("footer");
    assert!(
        r.unresolved.is_empty(),
        "{:x?} {:x?} {:x?}",
        r.unresolved,
        r.preds,
        r.instructions
    );
    let l = program::lift(&rom, &r.instructions, [7; 32]);
    assert!(l.unlifted.is_empty(), "{:?}", l.unlifted);
    let tags: Vec<Source> = l.units.iter().map(|u| u.tag).collect();
    assert_eq!(tags, [Source::Bank(0), Source::Bank(1), Source::Bank(3)]);
    assert_eq!(l.entries.instructions, 256);
    assert_eq!(l.units[0].functions, [0x4000_0000, 0x4000_0020]);
    assert_eq!(l.units[1].functions, [0x2000_0040]);
    assert_eq!(
        l.units[2].functions,
        [0xF000_0020, 0xFFFF_0000],
        "the reset jump sits in the last bank"
    );
    for u in std::iter::once(&l.entries).chain(&l.units) {
        assert_eq!(u.output.undefined, 0, "{}", u.dir);
        let text: String = u.output.files.iter().map(|f| f.text.as_str()).collect();
        assert!(text.contains(&u.symbol), "{}", u.dir);
    }
    let bank1: String = l.units[1]
        .output
        .files
        .iter()
        .map(|f| f.text.as_str())
        .collect();
    assert!(
        bank1.contains("rl_ws_sync(c, mem, ") && bank1.contains("UINT32_C(0x106), UINT32_C(0x0))"),
        "the RETF of bank 1 syncs as a return of bank 1"
    );
}

#[test]
fn code_c_lists_the_bank_units_and_the_ram_groups_for_the_runtime() {
    let rom = image();
    let mut code = Code::new();
    code.insert(Loc::rom(0x4000_0020, 0x20), 1);
    code.insert(
        Loc {
            pc: 0x0000_2000,
            src: CodeSrc::Iram { bytes: vec![0xC3] },
        },
        1,
    );
    let l = program::lift(&rom, &code, [0; 32]);
    let c = program::code_c(&l, "rl_ws_x");
    assert!(c.contains("{ 0u, &rl_unit_ws_bank00 },"), "{c}");
    assert!(c.contains("{ 0x00002000u, 1u, { 0xc3 } },"), "{c}");
    assert!(c.contains("{ iram0, 1u, &rl_unit_ws_r0 },"), "{c}");
    assert!(
        c.contains("const rl_ws_code rl_ws_x = { &rl_unit_ws_entries, banks, 1u, irams, 1u };"),
        "{c}"
    );
}

#[test]
fn internal_ram_forms_lift_to_their_own_groups() {
    let rom = image();
    let mut code = Code::new();
    code.insert(Loc::rom(0x4000_0020, 0x20), 1);
    for b in [vec![0xC3], vec![0xCB]] {
        code.insert(
            Loc {
                pc: 0x0000_2000,
                src: CodeSrc::Iram { bytes: b },
            },
            1,
        );
    }
    let l = program::lift(&rom, &code, [0; 32]);
    assert!(l.unlifted.is_empty(), "{:?}", l.unlifted);
    let tags: Vec<Source> = l.units.iter().map(|u| u.tag).collect();
    assert_eq!(tags, [Source::Bank(0), Source::Iram(0), Source::Iram(1)]);
    assert_eq!(
        l.iram_groups,
        [vec![(0x2000, vec![0xC3])], vec![(0x2000, vec![0xCB])]]
    );
}
