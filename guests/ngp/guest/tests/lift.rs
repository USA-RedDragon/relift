//! The units a synthetic cartridge lifts to: one per flash chip, the 64
//! interrupt entries and one per form of the code in work RAM, every
//! instruction a dispatch entry, and the program file's unit and RAM
//! tables. Never game data.

use relift_ngp::program::{self, Code, Entry, Program, UnitTag};
use relift_ngp_analyze::{CodeSrc, Loc};

fn image() -> Vec<u8> {
    let mut rom = relift_ngp_formats::synth::rom(&relift_ngp_formats::synth::Spec {
        len: 0x40_0000,
        ..Default::default()
    });
    rom[0x40..0x42].copy_from_slice(&[0x68, 0xFE]);
    rom[0x20_0000..0x20_0001].copy_from_slice(&[0x0E]);
    rom
}

#[test]
fn both_chips_the_entries_and_ram_forms_lift_to_their_own_units() {
    let rom = image();
    let mut code = Code::new();
    code.insert(Loc::rom(0x20_0040), 2);
    code.insert(Loc::rom(0x80_0000), 1);
    for b in [vec![0x0E], vec![0x07]] {
        code.insert(
            Loc {
                addr: 0x6000,
                src: CodeSrc::Ram { bytes: b },
            },
            1,
        );
    }
    let l = program::lift(&rom, &code, [7; 32]);
    assert!(l.unlifted.is_empty(), "{:?}", l.unlifted);
    let tags: Vec<UnitTag> = l.units.iter().map(|u| u.tag).collect();
    assert_eq!(
        tags,
        [
            UnitTag::Cart(0),
            UnitTag::Cart(1),
            UnitTag::Ram(0),
            UnitTag::Ram(1)
        ]
    );
    assert_eq!(l.entries.instructions, 64);
    assert_eq!(l.ram_groups.len(), 2);
    for u in &l.units {
        assert_eq!(u.output.undefined, 0, "{}", u.dir);
        let table: String = u.output.files.iter().map(|f| f.text.as_str()).collect();
        assert!(table.contains(&u.symbol), "{}", u.dir);
    }
    let ram: String = l.units[2]
        .output
        .files
        .iter()
        .map(|f| f.text.as_str())
        .collect();
    assert!(
        ram.contains("rl_ngp_sync(c, mem, ") && ram.contains("UINT32_C(0x6), UINT32_C(0x0))"),
        "RAM code syncs through its group"
    );
    let c = program::program_c(
        &Program {
            title: "t",
            color: true,
            entry: Entry::Main,
        },
        &l,
    );
    assert!(
        c.contains("&rl_unit_ngp_entries,\n    &rl_unit_ngp_cart0,\n    &rl_unit_ngp_cart1,\n};"),
        "{c}"
    );
    assert!(
        !c.contains("    &rl_unit_ngp_r0,\n"),
        "RAM units are not registered: {c}"
    );
    assert!(c.contains("{ 0x006000u, 1u, { 0x0e } },"), "{c}");
    assert!(c.contains("{ ram1, 1u, &rl_unit_ngp_r1 },"), "{c}");
    assert!(c.contains("units, 3u, rams, 2u };"), "{c}");
}

#[test]
fn nothing_in_the_bios_area_is_lifted() {
    let rom = image();
    let mut code = Code::new();
    code.insert(Loc::rom(0xFF_1000), 1);
    let l = program::lift(&rom, &code, [0; 32]);
    assert!(l.units.is_empty());
}
