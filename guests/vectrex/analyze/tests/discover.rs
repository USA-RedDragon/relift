//! Discovery on synthetic Vectrex cartridges and system ROMs assembled here.

use relift_vectrex_analyze::{Config, Image, Loc, Miss, analyze as discover};
use relift_vectrex_formats::synth;

fn header_len() -> u16 {
    synth::header("2026", 0xFD0D, &[(-8, 0x50, 0x20, -0x40, "SYNTHETIC")]).len() as u16
}

fn cart(code: &[u8], len: usize) -> Vec<u8> {
    let mut v = synth::header("2026", 0xFD0D, &[(-8, 0x50, 0x20, -0x40, "SYNTHETIC")]);
    v.extend_from_slice(code);
    v.resize(len, 0xFF);
    v
}

fn ext(op: u8, addr: u16) -> [u8; 3] {
    [op, (addr >> 8) as u8, addr as u8]
}

fn loc(addr: u16) -> Loc {
    Loc { bank: 0, addr }
}

fn found(r: &relift_vectrex_analyze::Report) -> Vec<u16> {
    r.instructions.keys().map(|l| l.addr).collect()
}

#[test]
fn a_loop_and_a_call_are_followed_from_the_header_code_start() {
    let b = header_len();
    let sub = b + 10;
    let mut code = vec![0x86, 0x03, 0x4A, 0x26, 0xFD];
    code.extend(ext(0xBD, sub));
    code.extend([0x20, 0xFE, 0x39]);
    let img = Image::new(&cart(&code, 0x2000), None).expect("reads");
    assert_eq!(img.entries, vec![loc(b)]);
    let r = analyze(&img, &[], Config::default());
    assert!(r.complete(), "{:?}", r.unresolved);
    assert_eq!(
        found(&r),
        vec![b, b + 2, b + 3, b + 5, b + 8, b + 10]
            .into_iter()
            .collect::<Vec<_>>()
    );
    assert!(r.functions.contains(&loc(b)));
    assert!(r.functions.contains(&loc(sub)));
    assert!(r.returns.contains(&loc(b + 8)));
    assert!(r.external.is_empty());
}

#[test]
fn a_jump_table_through_jmp_indexed_indirect_gives_every_target() {
    let b = header_len();
    let disp = b + 19;
    let (h0, h1) = (b + 22, b + 24);
    let tbl = b + 26;
    let mut code = vec![0x10, 0xCE, 0xCB, 0xEA, 0x8E];
    code.extend(tbl.to_be_bytes());
    code.extend([0xC6, 0x00]);
    code.extend(ext(0xBD, disp));
    code.extend([0xC6, 0x02]);
    code.extend(ext(0xBD, disp));
    code.extend([0x20, 0xFE]);
    assert_eq!(code.len() as u16, 19);
    code.extend([0x3A, 0x6E, 0x94]);
    code.extend([0x4C, 0x39, 0x4C, 0x39]);
    code.extend(h0.to_be_bytes());
    code.extend(h1.to_be_bytes());
    let img = Image::new(&cart(&code, 0x2000), None).expect("reads");
    let r = analyze(&img, &[], Config::default());
    assert!(r.complete(), "{:?}", r.unresolved);
    let f = found(&r);
    for a in [b, disp, disp + 1, h0, h0 + 1, h1, h1 + 1] {
        assert!(f.contains(&a), "{a:04x} in {f:04x?}");
    }
    assert!(!f.contains(&tbl));
}

#[test]
fn a_jump_through_an_unknown_register_is_reported_not_guessed() {
    let b = header_len();
    let code = [0x6E, 0x84];
    let img = Image::new(&cart(&code, 0x2000), None).expect("reads");
    let r = analyze(&img, &[], Config::default());
    assert!(!r.complete());
    assert_eq!(
        r.unresolved
            .get(&loc(b))
            .map(|s| s.iter().copied().collect::<Vec<_>>()),
        Some(vec![Miss::Computed])
    );
}

#[test]
fn a_banked_cartridge_has_code_in_both_banks_keyed_by_bank() {
    let b = header_len();
    let stub = |pb: u8, marker: u8| {
        let mut v = vec![0x86, pb];
        v.extend(ext(0xB7, 0xD000));
        v.extend(ext(0x7E, b + 16));
        v.resize(16, 0x12);
        v.extend([0x86, marker, 0x20, 0xFE]);
        v
    };
    let b0 = stub(0x40, 1);
    let b1 = stub(0x00, 2);
    let mut image = cart(&b0, 0x8000);
    image.extend(cart(&b1, 0x8000));
    let img = Image::new(&image, None).expect("reads");
    assert!(img.banked());
    assert_eq!(
        img.entries,
        vec![Loc { bank: 0, addr: b }, Loc { bank: 1, addr: b }]
    );
    let r = analyze(&img, &[], Config::default());
    assert!(r.complete(), "{:?}", r.unresolved);
    for (bank, off) in [
        (0, 0),
        (0, 2),
        (1, 5),
        (1, 16),
        (1, 0),
        (1, 2),
        (0, 5),
        (0, 16),
    ] {
        let l = Loc {
            bank,
            addr: b + off,
        };
        assert!(r.instructions.contains_key(&l), "{l:?}");
    }
    assert_eq!(r.instructions.len(), 10, "{:?}", r.instructions);
    assert_eq!(r.banks().into_iter().collect::<Vec<_>>(), vec![0, 1]);
}

#[test]
fn a_bank_write_of_an_unknown_value_is_a_miss() {
    let b = header_len();
    let mut code = ext(0xB7, 0xD000).to_vec();
    code.extend([0x20, 0xFE]);
    let mut image = cart(&code, 0x8000);
    image.extend(cart(&code, 0x8000));
    let img = Image::new(&image, None).expect("reads");
    let r = analyze(&img, &[], Config::default());
    let miss = r.unresolved.get(&Loc { bank: 0, addr: b });
    assert!(
        miss.is_some_and(|s| s.contains(&Miss::BankSwitch)),
        "{:?}",
        r.unresolved
    );
}

#[test]
fn code_stored_to_ram_then_run_is_found_with_its_bytes() {
    let b = header_len();
    let mut code = vec![0x10, 0xCE, 0xCB, 0xE0];
    for (i, v) in [0x86u8, 0x07, 0x39].into_iter().enumerate() {
        code.extend([0x86, v]);
        code.extend(ext(0xB7, 0xC900 + i as u16));
    }
    code.extend(ext(0xBD, 0xC900));
    code.extend([0x20, 0xFE]);
    let img = Image::new(&cart(&code, 0x2000), None).expect("reads");
    let r = analyze(&img, &[], Config::default());
    assert!(r.complete(), "{:?}", r.unresolved);
    assert!(r.instructions.contains_key(&loc(0xC900)));
    assert!(r.instructions.contains_key(&loc(0xC902)));
    assert_eq!(
        r.ram_code.get(&0xC900).map(Vec::as_slice),
        Some(&[0x86, 0x07][..])
    );
    assert!(r.functions.contains(&loc(0xC900)));
    assert!(r.instructions.contains_key(&loc(b)));
}

#[test]
fn a_jump_to_ram_nothing_filled_is_a_miss() {
    let b = header_len();
    let code = ext(0x7E, 0xC900);
    let img = Image::new(&cart(&code, 0x2000), None).expect("reads");
    let r = analyze(&img, &[], Config::default());
    assert_eq!(
        r.unresolved
            .get(&loc(b))
            .map(|s| s.iter().copied().collect::<Vec<_>>()),
        Some(vec![Miss::NoCode(0xC900)])
    );
}

#[test]
fn the_ram_irq_slot_the_cartridge_writes_is_a_root() {
    let b = header_len();
    let handler = b + 30;
    let mut code = vec![0x10, 0xCE, 0xCB, 0xE0, 0x86, 0x7E];
    code.extend(ext(0xB7, 0xCBF8));
    code.extend([0x86, (handler >> 8) as u8]);
    code.extend(ext(0xB7, 0xCBF9));
    code.extend([0x86, handler as u8]);
    code.extend(ext(0xB7, 0xCBFA));
    code.extend([0x20, 0xFE]);
    code.resize(30, 0x12);
    code.extend([0x4C, 0x3B]);
    let img = Image::new(&cart(&code, 0x2000), None).expect("reads");
    let r = analyze(&img, &[], Config::default());
    assert!(r.complete(), "{:?}", r.unresolved);
    assert_eq!(
        r.ram_vectors
            .get(&0xCBF8)
            .map(|s| s.iter().copied().collect::<Vec<_>>()),
        Some(vec![handler])
    );
    assert!(r.instructions.contains_key(&loc(handler)));
    assert!(r.functions.contains(&loc(handler)));
}

#[test]
fn a_call_into_the_system_range_without_a_rom_is_external() {
    let b = header_len();
    let mut code = ext(0xBD, 0xE000).to_vec();
    code.extend([0x3F, 0x20, 0xFE]);
    let img = Image::new(&cart(&code, 0x2000), None).expect("reads");
    assert!(!img.has_system());
    let r = analyze(&img, &[], Config::default());
    assert!(r.complete(), "{:?}", r.unresolved);
    assert_eq!(
        r.external
            .get(&0xE000)
            .map(|s| s.iter().copied().collect::<Vec<_>>()),
        Some(vec![loc(b)])
    );
    assert!(r.external.contains_key(&0xFFFA));
    assert_eq!(found(&r), vec![b, b + 3, b + 4]);
}

fn system_rom(reset: u16) -> Vec<u8> {
    let mut rom = synth::system_rom(reset);
    let at = |rom: &mut Vec<u8>, a: u16, bytes: &[u8]| {
        let o = usize::from(a - 0xE000);
        rom[o..o + bytes.len()].copy_from_slice(bytes);
    };
    at(&mut rom, 0xE000, &[0x10, 0xCE, 0xCB, 0xEA]);
    at(&mut rom, 0xE004, &[0x3B]);
    at(&mut rom, 0xE010, &[0x4C, 0x3B]);
    at(&mut rom, 0xE030, &[0x5C, 0x3B]);
    for (v, to) in [
        (0xFFF2u16, 0xE004u16),
        (0xFFF4, 0xE004),
        (0xFFF6, 0xE004),
        (0xFFF8, 0xE010),
        (0xFFFA, 0xE030),
        (0xFFFC, 0xE004),
    ] {
        at(&mut rom, v, &to.to_be_bytes());
    }
    rom
}

#[test]
fn a_synthetic_system_rom_adds_its_vectors_as_roots() {
    let b = header_len();
    let mut rom = system_rom(0xE100);
    rom[0x100..0x104].copy_from_slice(&[0x10, 0xCE, 0xCB, 0xEA]);
    rom[0x104..0x107].copy_from_slice(&ext(0x7E, b));
    rom[0x40] = 0x39;
    let mut code = vec![0x3F];
    code.extend(ext(0xBD, 0xE040));
    code.extend([0x20, 0xFE]);
    let img = Image::new(&cart(&code, 0x2000), Some(&rom)).expect("reads");
    assert!(img.has_system());
    assert_eq!(img.vectors.map(|v| v[6]), Some(0xE100));
    let r = analyze(&img, &[], Config::default());
    assert!(r.complete(), "{:?}", r.unresolved);
    assert!(r.external.is_empty());
    for a in [
        0xE100,
        0xE104,
        b,
        b + 1,
        b + 4,
        0xE004,
        0xE010,
        0xE011,
        0xE030,
        0xE031,
        0xE040,
    ] {
        assert!(r.instructions.contains_key(&loc(a)), "{a:04x}");
    }
    for v in [0xE100, 0xE004, 0xE010, 0xE030, 0xE040] {
        assert!(r.functions.contains(&loc(v)), "{v:04x}");
    }
}

#[test]
fn unknown_return_resumes_only_after_the_callee_and_respects_the_budget() {
    let b = header_len();
    let mut code = ext(0xBD, b + 5).to_vec();
    code.extend([0x20, 0xFE, 0x39]);
    let img = Image::new(&cart(&code, 0x2000), None).unwrap();
    for states in [0, 1, 4] {
        let cut = analyze(&img, &[], Config { states, steps: 2 });
        assert!(cut.truncated);
        assert_eq!(cut.steps, 2);
        assert_eq!(found(&cut), [b, b + 5]);
        let full = analyze(&img, &[], Config { states, steps: 10 });
        assert!(!full.truncated);
        assert_eq!(found(&full), [b, b + 3, b + 5]);
    }
}

fn analyze(img: &Image, extra: &[Loc], config: Config) -> relift_vectrex_analyze::Report {
    relift_discover::engine::agenda::check_order(
        || discover(img, extra, config),
        |a, b| {
            assert_eq!(a.instructions, b.instructions);
            assert_eq!(a.unresolved, b.unresolved);
        },
    )
}
