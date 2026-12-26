//! Lifting the code discovery found on synthetic cartridges into units.

use relift_vectrex::program::{self, UnitTag};
use relift_vectrex_analyze::{Config, Image, Loc, Report, analyze};
use relift_vectrex_formats::synth;

fn header() -> Vec<u8> {
    synth::header("2026", 0xFD0D, &[(-8, 0x50, 0x20, -0x40, "SYNTHETIC")])
}

fn cart(code: &[u8], len: usize) -> Vec<u8> {
    let mut v = header();
    v.extend_from_slice(code);
    v.resize(len, 0xFF);
    v
}

fn ext(op: u8, addr: u16) -> [u8; 3] {
    [op, (addr >> 8) as u8, addr as u8]
}

fn text(u: &program::Unit) -> String {
    u.output.files.iter().map(|f| f.text.clone()).collect()
}

fn lift(img: &Image) -> (Report, program::Lifted) {
    let r = analyze(img, &[], Config::default());
    assert!(r.complete(), "{:?}", r.unresolved);
    let l = program::lift(img, &r, [0; 32]);
    assert!(l.unlifted.is_empty(), "{:?}", l.unlifted);
    for u in &l.units {
        assert_eq!(u.output.undefined, 0, "{:?}", u.tag);
    }
    (r, l)
}

#[test]
fn a_loop_and_a_call_lift_into_a_bank_unit_and_the_entry_unit() {
    let b = header().len() as u16;
    let mut code = vec![0x86, 0x03, 0x4A, 0x26, 0xFD];
    code.extend(ext(0xBD, b + 10));
    code.extend([0x20, 0xFE, 0x39]);
    let img = Image::new(&cart(&code, 0x2000), None).expect("reads");
    let (r, l) = lift(&img);
    let bank = l.unit(UnitTag::Bank(0)).expect("bank 0");
    assert_eq!(bank.instructions, r.instructions.len());
    assert!(text(bank).contains(&format!("vectrex_b0_{b:04x}")));
    assert!(text(bank).contains("rl_unit_vectrex_bank0"));
    let e = l.unit(UnitTag::Entries).expect("entries");
    assert_eq!(e.instructions, 5);
    assert!(text(e).contains("vectrex_entry_3"));
    assert_eq!(l.units.len(), 2);
    assert_eq!(l.entry_points.cartridge, vec![Loc { bank: 0, addr: b }]);
    assert!(l.function_entries.contains(&Loc {
        bank: 0,
        addr: b + 10
    }));
}

#[test]
fn a_banked_cartridge_lifts_one_unit_per_bank() {
    let b = header().len() as u16;
    let mut b0 = vec![0x86, 0x40];
    b0.extend(ext(0xB7, 0xD000));
    b0.extend(ext(0x7E, b));
    let mut b1 = vec![0x86, 0x00];
    b1.extend(ext(0xB7, 0xD000));
    b1.extend(ext(0x7E, b + 8));
    b1.extend([0x20, 0xFE]);
    let mut image = cart(&b0, 0x8000);
    image.extend(cart(&b1, 0x8000));
    let img = Image::new(&image, None).expect("reads");
    let (r, l) = lift(&img);
    let n0 = l.unit(UnitTag::Bank(0)).expect("bank 0").instructions;
    let n1 = l.unit(UnitTag::Bank(1)).expect("bank 1").instructions;
    assert_eq!(n0 + n1, r.instructions.len());
    assert!(n0 > 0 && n1 > 0);
    assert_eq!(l.entry_points.cartridge.len(), 2);
}

#[test]
fn code_run_from_ram_is_a_unit_of_its_own() {
    let b = header().len() as u16;
    let mut code = vec![0x10, 0xCE, 0xCB, 0xE0];
    for (i, v) in [0x86u8, 0x07, 0x39].into_iter().enumerate() {
        code.extend([0x86, v]);
        code.extend(ext(0xB7, 0xC900 + i as u16));
    }
    code.extend(ext(0xBD, 0xC900));
    code.extend([0x20, 0xFE]);
    let img = Image::new(&cart(&code, 0x2000), None).expect("reads");
    let (_, l) = lift(&img);
    let ram = l.unit(UnitTag::Ram).expect("ram");
    assert_eq!(ram.instructions, 2);
    assert!(text(ram).contains("vectrex_ram_c900"));
    assert!(l.unit(UnitTag::Bank(0)).is_some());
    assert!(l.function_entries.contains(&Loc {
        bank: 0,
        addr: 0xC900
    }));
    let _ = b;
}

#[test]
fn an_unknown_call_into_the_system_range_is_kept_as_external() {
    let b = header().len() as u16;
    let mut code = ext(0xBD, 0xE000).to_vec();
    code.extend([0x3F, 0x20, 0xFE]);
    let img = Image::new(&cart(&code, 0x2000), None).expect("reads");
    let (_, l) = lift(&img);
    assert!(l.unit(UnitTag::System).is_none());
    assert_eq!(
        l.external
            .get(&0xE000)
            .map(|s| s.iter().copied().collect::<Vec<_>>()),
        Some(vec![Loc { bank: 0, addr: b }])
    );
    assert!(l.external.contains_key(&0xFFFA));
}

#[test]
fn a_synthetic_system_rom_lifts_into_a_system_unit_with_its_vectors() {
    let b = header().len() as u16;
    let mut rom = synth::system_rom(0xE100);
    rom[0x100..0x104].copy_from_slice(&[0x10, 0xCE, 0xCB, 0xEA]);
    rom[0x104..0x107].copy_from_slice(&ext(0x7E, b));
    rom[..2].copy_from_slice(&[0x4C, 0x3B]);
    for (v, to) in [
        (0x1FF2usize, 0xE000u16),
        (0x1FF4, 0xE000),
        (0x1FF6, 0xE000),
        (0x1FF8, 0xE000),
        (0x1FFA, 0xE000),
        (0x1FFC, 0xE000),
    ] {
        rom[v..v + 2].copy_from_slice(&to.to_be_bytes());
    }
    let code = [0x3F, 0x3B, 0x20, 0xFE];
    let img = Image::new(&cart(&code, 0x2000), Some(&rom)).expect("reads");
    let (r, l) = lift(&img);
    let sys = l.unit(UnitTag::System).expect("system");
    assert!(sys.instructions >= 3);
    assert!(text(sys).contains("vectrex_sys_e100"));
    assert_eq!(
        l.entry_points.system.map(|v| v[6]),
        Some(0xE100),
        "{:?}",
        r.functions
    );
    assert!(l.external.is_empty());
}
