use relift_sms_analyze::{CodeSrc, Config, Report, analyze, analyze_with_bios};
use relift_sms_formats::MapperKind;

fn rom(code: &[u8], parts: &[(usize, &[u8])]) -> Vec<u8> {
    let mut r = vec![0xFFu8; 0x8000];
    r[0x38..0x3A].copy_from_slice(&[0xFB, 0xC9]);
    r[0x66..0x68].copy_from_slice(&[0xED, 0x45]);
    r[..code.len()].copy_from_slice(code);
    for (at, b) in parts {
        r[*at..*at + b.len()].copy_from_slice(b);
    }
    r
}

fn run(r: &[u8], mapper: MapperKind) -> Report {
    analyze(r, Config::new(mapper, true))
}

fn found(rep: &Report, addr: u16) -> bool {
    rep.instructions.keys().any(|l| l.addr == addr)
}

#[test]
fn discovery_follows_a_jump_in_the_mirrored_half_of_a_short_cartridge() {
    let mut rom = vec![0xc9; 0x2000];
    rom[..3].copy_from_slice(&[0xc3, 0x10, 0x20]);
    rom[0x10..0x13].copy_from_slice(&[0xc3, 0x00, 0x01]);
    let report = run(&rom, MapperKind::Sega);
    assert!(found(&report, 0x0100));
}

fn found_ram(rep: &Report, addr: u16) -> bool {
    rep.instructions
        .keys()
        .any(|l| l.addr == addr && matches!(l.src, CodeSrc::Ram { .. }))
}

const SP: [u8; 3] = [0x31, 0xF0, 0xDF];

#[test]
fn return_through_a_popped_address() {
    let code = [&SP[..], &[0xCD, 0x00, 0x10], &[0x76, 0x18, 0xFD]].concat();
    let f = [0xD1, 0xEB, 0xE9];
    let rep = run(&rom(&code, &[(0x1000, &f)]), MapperKind::None);
    assert!(found(&rep, 0x1002));
    assert!(
        found(&rep, 0x0006),
        "the jump through the popped return address"
    );
    assert!(rep.unresolved.is_empty(), "{:?}", rep.unresolved);
}

#[test]
fn pushed_return_address() {
    let code = [&SP[..], &[0x21, 0x00, 0x20, 0xE5], &[0xC3, 0x00, 0x10]].concat();
    let f = [0x00, 0xC9];
    let rep = run(
        &rom(&code, &[(0x1000, &f), (0x2000, &[0x76, 0x18, 0xFD])]),
        MapperKind::None,
    );
    assert!(found(&rep, 0x2000), "the RET goes to the pushed address");
    assert!(rep.unresolved.is_empty(), "{:?}", rep.unresolved);
}

#[test]
fn jump_table_bounded_by_compare() {
    let code = [
        &SP[..],
        &[0xDB, 0xDC],
        &[0xFE, 0x03, 0xD0],
        &[0x87, 0x6F, 0x26, 0x00, 0x11, 0x00, 0x10, 0x19],
        &[0x5E, 0x23, 0x56, 0xEB, 0xE9],
    ]
    .concat();
    let table = [0x00, 0x20, 0x10, 0x20, 0x20, 0x20];
    let rep = run(
        &rom(
            &code,
            &[
                (0x1000, &table),
                (0x2000, &[0xC9]),
                (0x2010, &[0xC9]),
                (0x2020, &[0xC9]),
                (0x2030, &[0xC9]),
            ],
        ),
        MapperKind::None,
    );
    for a in [0x2000, 0x2010, 0x2020] {
        assert!(found(&rep, a), "{a:#x}");
    }
    assert!(!found(&rep, 0x2030), "past the bound");
}

#[test]
fn jp_iy_table() {
    let code = [
        &SP[..],
        &[0xDB, 0xDC, 0xE6, 0x01],
        &[0x87, 0x6F, 0x26, 0x00, 0x11, 0x00, 0x10, 0x19],
        &[0x7E, 0x23, 0x66, 0x6F, 0xE5, 0xFD, 0xE1, 0xFD, 0xE9],
    ]
    .concat();
    let table = [0x00, 0x20, 0x10, 0x20];
    let rep = run(
        &rom(
            &code,
            &[(0x1000, &table), (0x2000, &[0xC9]), (0x2010, &[0xC9])],
        ),
        MapperKind::None,
    );
    assert!(found(&rep, 0x2000) && found(&rep, 0x2010));
}

#[test]
fn bank_number_from_a_ram_table() {
    let code = [
        &SP[..],
        &[0x3E, 0x05, 0x32, 0x00, 0xC1],
        &[0x3E, 0x06, 0x32, 0x01, 0xC1],
        &[0xDB, 0xDC, 0xE6, 0x01, 0x6F, 0x26, 0xC1],
        &[0x7E, 0x32, 0xFF, 0xFF],
        &[0xCD, 0x00, 0x80],
        &[0x76, 0x18, 0xFD],
    ]
    .concat();
    let mut r = rom(&code, &[]);
    r.resize(0x20000, 0xFF);
    r[5 * 0x4000] = 0xC9;
    r[6 * 0x4000] = 0x00;
    r[6 * 0x4000 + 1] = 0xC9;
    let rep = run(&r, MapperKind::Sega);
    let banks: Vec<u32> = rep
        .instructions
        .keys()
        .filter(|l| l.addr >= 0x8000)
        .filter_map(|l| match l.src {
            CodeSrc::Rom { bank } => Some(bank),
            CodeSrc::Ram { .. } | CodeSrc::Bios | CodeSrc::Open | CodeSrc::Cart { .. } => None,
        })
        .collect();
    assert!(banks.contains(&5) && banks.contains(&6), "{banks:?}");
}

#[test]
fn shadow_registers_through_an_interrupt() {
    let code = [
        &SP[..],
        &[0xED, 0x56],
        &[0xD9, 0x21, 0x00, 0x20, 0xD9],
        &[0xFB],
        &[0x76, 0x18, 0xFD],
    ]
    .concat();
    let irq = [0xD9, 0xE9];
    let rep = run(
        &rom(&code, &[(0x38, &irq), (0x2000, &[0xD9, 0xFB, 0xC9])]),
        MapperKind::None,
    );
    assert!(found(&rep, 0x2000), "the handler jumps through HL'");
}

#[test]
fn code_copied_to_ram() {
    let code = [
        &SP[..],
        &[
            0x21, 0x00, 0x10, 0x11, 0x00, 0xC8, 0x01, 0x04, 0x00, 0xED, 0xB0,
        ],
        &[0xCD, 0x00, 0xC8],
        &[0x76, 0x18, 0xFD],
    ]
    .concat();
    let rep = run(
        &rom(&code, &[(0x1000, &[0x3E, 0x01, 0x00, 0xC9])]),
        MapperKind::None,
    );
    assert!(found_ram(&rep, 0xC800) && found_ram(&rep, 0xC803));
}

#[test]
fn discovery_keeps_three_known_opcodes_at_one_copied_ram_address() {
    let code = [
        &SP[..],
        &[
            0x21, 0x00, 0x10, 0x11, 0x00, 0xC8, 0x01, 0x03, 0x00, 0xED, 0xB0,
        ],
        &[0xCD, 0x00, 0xC8],
        &[0x3E, 0x4F, 0x32, 0x01, 0xC8, 0xCD, 0x00, 0xC8],
        &[0x3E, 0x47, 0x32, 0x01, 0xC8, 0xCD, 0x00, 0xC8],
        &[0x76, 0x18, 0xFD],
    ]
    .concat();
    let rep = run(
        &rom(&code, &[(0x1000, &[0xED, 0x44, 0xC9])]),
        MapperKind::None,
    );
    assert!(found_ram(&rep, 0xC802), "original routine must execute");
    let forms: Vec<_> = rep
        .instructions
        .keys()
        .filter_map(|loc| match &loc.src {
            CodeSrc::Ram { bytes } if loc.addr == 0xC800 => Some(bytes.as_slice()),
            _ => None,
        })
        .collect();
    assert_eq!(forms, [&[0xED, 0x44][..], &[0xED, 0x47], &[0xED, 0x4F]]);
}

fn put(image: &mut [u8], at: usize, hex: &str) {
    let h: String = hex.chars().filter(char::is_ascii_hexdigit).collect();
    for k in 0..h.len() / 2 {
        image[at + k] = u8::from_str_radix(&h[2 * k..2 * k + 2], 16).expect("hex");
    }
}

fn cv_bios() -> Vec<u8> {
    let mut b = vec![0xFF; 0x2000];
    put(&mut b, 0, "F3 310074 3EE0D3BF 3E81D3BF 2A0A80 E9");
    put(&mut b, 0x66, "C32180");
    b
}

#[test]
fn colecovision_discovery_starts_in_the_bios_and_follows_the_megacart_reads() {
    let mut rom = vec![0; 0x10000];
    put(&mut rom, 0xC000, "55AA 0000 0000 0000 0000 0081");
    put(&mut rom, 0xC021, "C34080");
    put(&mut rom, 0xC040, "F5 DBBF 3A0170 3C 320170 F1 ED45");
    put(
        &mut rom,
        0xC100,
        "3AC1FF 320070 CD00C0 3AC2FF 320270 CD00C0 76 3A0170 E61F 20F9 C30081",
    );
    put(&mut rom, 0x4000, "3A1070 3C 321070 C9");
    put(&mut rom, 0x8000, "3A1170 3C 321170 C9");
    let rep = analyze_with_bios(&rom, &cv_bios(), Config::colecovision(MapperKind::MegaCart));
    let has = |addr: u16, src: CodeSrc| {
        rep.instructions
            .keys()
            .any(|l| l.addr == addr && l.src == src)
    };
    assert!(
        has(0x0000, CodeSrc::Bios) && has(0x0066, CodeSrc::Bios),
        "{rep:?}"
    );
    assert!(
        has(0x8040, CodeSrc::Rom { bank: 3 }),
        "the NMI hook: {rep:?}"
    );
    assert!(
        has(0xC000, CodeSrc::Rom { bank: 1 }) && has(0xC000, CodeSrc::Rom { bank: 2 }),
        "{rep:?}"
    );
    assert!(
        has(0x811A, CodeSrc::Rom { bank: 3 }),
        "the loop's exit: {rep:?}"
    );
    assert!(rep.unresolved.is_empty(), "{:?}", rep.unresolved);
}
