//! Discovery over a synthetic boot ROM hand-assembled in the test: main
//! reset code that holds the sub CPU, copies a small sub program into
//! PRG-RAM through the `$020000` window in two banks with a copy routine,
//! and releases the sub CPU. Never a real BIOS.

use relift_segacd_analyze::{Config, Open, PRG_RAM_LEN, Report, analyze as discover};

#[test]
fn unknown_data_addresses_keep_main_and_sub_fallthroughs() {
    for op in [0x2010, 0x2080, 0x5290] {
        let mut rom = Img(vec![0; 0x2_0000]);
        rom.long(0, 0xFF_FE00);
        rom.long(4, 0x200);
        rom.words(0x200, &[0x4E71; 21]);
        rom.words(
            0x22A,
            &[0x2039, 0x00A1, 0, 0x2040, 0x5288, op, 0x7042, 0x60FE],
        );
        let report = analyze(&rom.0, Config::default());
        assert_eq!(report.main.instructions.get(&0x234), Some(&2));
        assert_eq!(
            report.main.instructions.get(&0x236),
            Some(&2),
            "{:?}",
            report.main.stops
        );
        assert!(!report.main.stops.contains_key(&0x234));

        let mut rom = Img(bios());
        rom.words(
            SUB_SRC + SUB_RESET,
            &[0x2039, 0x00FD, 0, 0x2040, 0x5288, op, 0x7042, 0x60FE],
        );
        let report = analyze(&rom.0, Config::default());
        assert_eq!(report.sub.instructions.get(&(SUB_RESET + 10)), Some(&2));
        assert_eq!(report.sub.instructions.get(&(SUB_RESET + 12)), Some(&2));
        assert!(!report.sub.stops.contains_key(&(SUB_RESET + 10)));
    }
}

#[test]
fn proven_odd_data_address_follows_the_address_error_vector() {
    let handler = 0x300;
    let mut rom = Img(vec![0; 0x2_0000]);
    rom.long(0, 0xFF_FE00);
    rom.long(4, 0x200);
    rom.long(12, handler);
    rom.words(0x200, &[0x207C, 0x00A1, 1, 0x2010, 0x7042, 0x60FE]);
    rom.words(handler, &[0x60FE]);
    let main = analyze(&rom.0, Config::default()).main;
    assert!(matches!(
        main.stops.get(&0x206),
        Some(relift_segacd_analyze::Stop::Fault(_))
    ));
    assert!(!main.instructions.contains_key(&0x208));
    assert!(main.indirect[&0x206].targets.contains(&handler));
    assert!(main.instructions.contains_key(&handler));
}

const MAIN_STUB: u32 = 0x300;
const MAIN_HBLANK: u32 = 0x380;
const MAIN_VBLANK: u32 = 0x3A0;
const MAIN_COPY: u32 = 0x280;
const SUB_SRC: u32 = 0x1000;
const SUB_LEN: u32 = 0x500;
const TABLE_SRC: u32 = 0x1600;
const BANK1_SRC: u32 = 0x1700;
const BANK1_AT: u32 = 0x2_0100;
const BANK1_LEN: u32 = 0x10;

const SUB_RESET: u32 = 0x200;
const SUB_STUB: u32 = 0x280;
const SUB_LEVEL2: u32 = 0x300;
const SUB_LEVEL3: u32 = 0x310;
const SUB_CDBIOS: u32 = 0x400;
const SUB_BURAM: u32 = 0x480;

struct Img(Vec<u8>);

impl Img {
    fn words(&mut self, at: u32, words: &[u16]) {
        for (k, w) in words.iter().enumerate() {
            let a = at as usize + 2 * k;
            self.0[a..a + 2].copy_from_slice(&w.to_be_bytes());
        }
    }

    fn long(&mut self, at: u32, v: u32) {
        self.words(at, &[(v >> 16) as u16, v as u16]);
    }
}

fn hl(v: u32) -> [u16; 2] {
    [(v >> 16) as u16, v as u16]
}

fn sub_program() -> (Img, Img, Img) {
    let mut p = Img(vec![0; SUB_LEN as usize]);
    p.long(0, 0x5E80);
    p.long(4, SUB_RESET);
    for v in 2..48 {
        p.long(v * 4, SUB_STUB);
    }
    p.long(26 * 4, 0x5F7C);
    p.long(27 * 4, SUB_LEVEL3);
    let j1 = hl(0x5F22);
    let j2 = hl(BANK1_AT);
    p.words(
        SUB_RESET,
        &[0x4EB9, j1[0], j1[1], 0x4EB9, j2[0], j2[1], 0x60FE],
    );
    p.words(SUB_STUB, &[0x60FE]);
    p.words(SUB_LEVEL2, &[0x4E73]);
    p.words(SUB_LEVEL3, &[0x2079, 0x0000, 0x8000, 0x4ED0]);
    p.words(SUB_CDBIOS, &[0x7001, 0x4E75]);
    p.words(SUB_BURAM, &[0x7002, 0x4E75]);
    let mut t = Img(vec![0; 0x100]);
    for (slot, target) in [
        (0x5F22u32, SUB_CDBIOS),
        (0x5F40, SUB_BURAM),
        (0x5F7C, SUB_LEVEL2),
    ] {
        let h = hl(target);
        t.words(slot - 0x5F00, &[0x4EF9, h[0], h[1]]);
    }
    let mut b = Img(vec![0; BANK1_LEN as usize]);
    b.words(0, &[0x7003, 0x4E75]);
    (p, t, b)
}

fn bios() -> Vec<u8> {
    let mut r = Img(vec![0; 0x2_0000]);
    r.long(0, 0x00FF_FE00);
    r.long(4, 0x200);
    for v in 2..64 {
        r.long(v * 4, MAIN_STUB);
    }
    r.long(28 * 4, MAIN_HBLANK);
    r.long(30 * 4, MAIN_VBLANK);
    let copy = |at: u32| -> [u16; 2] { [0x6100, (MAIN_COPY - (at + 2)) as u16] };
    let mut code: Vec<u16> = Vec::new();
    code.extend([0x13FC, 0x0002, 0x00A1, 0x2001]);
    code.extend([0x0839, 0x0001, 0x00A1, 0x2001]);
    code.extend([0x67F6]);
    code.extend([0x13FC, 0x0000, 0x00A1, 0x2003]);
    code.extend([0x41F9]);
    code.extend(hl(SUB_SRC));
    code.extend([0x43F9, 0x0002, 0x0000]);
    code.extend([0x303C, (SUB_LEN - 1) as u16]);
    code.extend(copy(0x22A));
    code.extend([0x41F9]);
    code.extend(hl(TABLE_SRC));
    code.extend([0x43F9, 0x0002, 0x5F00]);
    code.extend([0x303C, 0x00FF]);
    code.extend(copy(0x23E));
    code.extend([0x13FC, 0x0040, 0x00A1, 0x2003]);
    code.extend([0x41F9]);
    code.extend(hl(BANK1_SRC));
    code.extend([0x43F9, 0x0002, 0x0100]);
    code.extend([0x303C, (BANK1_LEN - 1) as u16]);
    code.extend(copy(0x25A));
    code.extend([0x13FC, 0x0001, 0x00A1, 0x2001]);
    code.extend([0x60FE]);
    assert_eq!(0x200 + 2 * code.len() as u32, 0x268);
    r.words(0x200, &code);
    r.words(MAIN_COPY, &[0x12D8, 0x51C8, 0xFFFC, 0x4E75]);
    r.words(MAIN_STUB, &[0x60FE]);
    r.words(MAIN_HBLANK, &[0x4E73]);
    r.words(
        MAIN_VBLANK,
        &[
            0x3239, 0x00FF, 0x0000, 0xE549, 0x45F9, 0x00FF, 0x0100, 0x2672, 0x1000, 0x4ED3,
        ],
    );
    let (p, t, b) = sub_program();
    r.0[SUB_SRC as usize..(SUB_SRC + SUB_LEN) as usize].copy_from_slice(&p.0);
    r.0[TABLE_SRC as usize..TABLE_SRC as usize + 0x100].copy_from_slice(&t.0);
    r.0[BANK1_SRC as usize..(BANK1_SRC + BANK1_LEN) as usize].copy_from_slice(&b.0);
    r.0
}

fn z80_boot(steps: &[u16]) -> Report {
    let mut rom = Img(bios());
    rom.words(0x266, &[0x6000, 0x0198]);
    rom.words(0x400, steps);
    rom.words(0x1800, &[0x3E42, 0x18FE]);
    rom.words(0x1810, &[0x6418, 0x42A4]);
    rom.words(0x1820, &[0x3E42, 0x0718, 0xFE00]);
    analyze(&rom.0, Config::default())
}

#[test]
fn z80_replay_follows_the_reset_held_bus_request_poll() {
    let mut rom = Img(bios());
    rom.long(4, 0x400);
    rom.words(
        0x400,
        &[
            0x33FC, 0, 0x00A1, 0x1200, 0x33FC, 0x0100, 0x00A1, 0x1100, 0x70FF, 0x0839, 0, 0x00A1,
            0x1110, 0x56C8, 0xFFF6, 0x6726, 0x33FC, 0x0100, 0x00A1, 0x1200, 0x41F9, 0, 0x1800,
            0x43F9, 0x00A0, 0, 0x0240, 3, 0x12D8, 0x51C8, 0xFFFC, 0x33FC, 0, 0x00A1, 0x1100,
            0x4E72, 0x2700,
        ],
    );
    rom.words(0x1800, &[0x3E42, 0x18FE]);
    let report = analyze(&rom.0, Config::default());
    assert!(report.z80_uploads.iter().any(|image| {
        image.moment == relift_segacd_analyze::Z80Moment::BusRelease
            && image.bytes[..4] == [0x3E, 0x42, 0x18, 0xFE]
            && report.z80_runs[image.run].entry == 0x400
    }));
}

#[test]
fn z80_register_copy_is_recovered_at_release() {
    let report = z80_boot(&[
        0x33FC, 0x0100, 0x00A1, 0x1100, 0x33FC, 0x0100, 0x00A1, 0x1200, 0x41F9, 0, 0x1800, 0x43F9,
        0x00A0, 0, 0x7003, 0x12D8, 0x51C8, 0xFFFC, 0x33FC, 0, 0x00A1, 0x1100, 0x60FE,
    ]);
    assert!(report.sub_image.is_some());
    let image = &report.z80_uploads[0];
    assert_eq!(image.moment, relift_segacd_analyze::Z80Moment::BusRelease);
    assert_eq!(&image.bytes[..4], &[0x3E, 0x42, 0x18, 0xFE]);
    assert_eq!(image.mask.iter().filter(|&&b| b).count(), 4);
    assert_eq!(image.write_runs, 1);
    assert_eq!(report.z80_writer_sites, report.z80_candidate_writer_sites);
    assert_eq!(report.z80_candidate_writer_sites.len(), 1);
    assert!(
        report
            .summary()
            .contains("Z80 bus-release: 4 bytes written")
    );
}

#[test]
fn z80_replay_uses_generated_ram_and_does_not_join_unwritten_bytes() {
    for hi in [0x00FF, 0x0020] {
        let report = z80_boot(&[
            0x33FC, 0x0100, 0x00A1, 0x1100, 0x33FC, 0x0100, 0x00A1, 0x1200, 0x41F9, 0, 0x1810,
            0x43F9, hi, 0x2000, 0x7003, 0x1218, 0x0A01, 0x005A, 0x12C1, 0x51C8, 0xFFF6, 0x41F9, hi,
            0x2000, 0x43F9, 0x00A0, 0, 0x7003, 0x4EB9, 0, 0x0280, 0x33FC, 0, 0x00A1, 0x1200,
            0x33FC, 0, 0x00A1, 0x1100, 0x33FC, 0x0100, 0x00A1, 0x1200, 0x60FE,
        ]);
        let image = &report.z80_uploads[0];
        assert_eq!(image.moment, relift_segacd_analyze::Z80Moment::ResetRelease);
        assert_eq!(&image.bytes[..4], &[0x3E, 0x42, 0x18, 0xFE]);
        assert_eq!(image.mask.iter().filter(|&&b| b).count(), 4);
        let address = (u32::from(hi) << 16) | 0x2000;
        assert!(image.ram_reads.contains(&(address, address + 4)));
    }
}

#[test]
fn z80_replay_expands_a_zero_run_before_upload() {
    let report = z80_boot(&[
        0x33FC, 0x0100, 0x00A1, 0x1100, 0x33FC, 0x0100, 0x00A1, 0x1200, 0x41F9, 0, 0x1820, 0x43F9,
        0x00FF, 0x2000, 0x12D8, 0x12D8, 0x7000, 0x1018, 0x7200, 0x12C1, 0x51C8, 0xFFFC, 0x12D8,
        0x12D8, 0x41F9, 0x00FF, 0x2000, 0x43F9, 0x00A0, 0, 0x700B, 0x4EB9, 0, 0x0280, 0x33FC, 0,
        0x00A1, 0x1100, 0x60FE,
    ]);
    let image = &report.z80_uploads[0];
    assert_eq!(
        &image.bytes[..12],
        &[0x3E, 0x42, 0, 0, 0, 0, 0, 0, 0, 0, 0x18, 0xFE]
    );
    assert!(image.mask[..12].iter().all(|&b| b));
    assert!(image.mask[12..].iter().all(|&b| !b));
    assert!(image.rom_reads.contains(&(0x1820, 0x1825)));
}

#[test]
fn z80_replay_retries_the_caller_after_a_partial_release() {
    let mut rom = Img(bios());
    rom.words(0x266, &[0x6000, 0x0198]);
    rom.words(
        0x400,
        &[
            0x41F9, 0, 0x1810, 0x43F9, 0x00FF, 0x2000, 0x7003, 0x1218, 0x0A01, 0x005A, 0x12C1,
            0x51C8, 0xFFF6, 0x4EB9, 0, 0x0500, 0x60FE,
        ],
    );
    rom.words(0x1810, &[0x5CFD, 0x42A4]);
    rom.words(
        0x500,
        &[
            0x33FC, 0x0100, 0x00A1, 0x1100, 0x33FC, 0x0100, 0x00A1, 0x1200, 0x41F9, 0, 0x1800,
            0x43F9, 0x00A0, 0, 0x7003, 0x12D8, 0x51C8, 0xFFFC, 0x33FC, 0, 0x00A1, 0x1100, 0x33FC,
            0x0100, 0x00A1, 0x1100, 0x41F9, 0x00FF, 0x2000, 0x43F9, 0x00A0, 0, 0x7003, 0x12D8,
            0x51C8, 0xFFFC, 0x33FC, 0, 0x00A1, 0x1200, 0x33FC, 0x0100, 0x00A1, 0x1200, 0x4E75,
        ],
    );
    rom.words(0x1800, &[0x3E42, 0x18FE]);
    let report = analyze(&rom.0, Config::default());
    assert!(report.z80_uploads.iter().any(|image| {
        image.moment == relift_segacd_analyze::Z80Moment::BusRelease
            && image.bytes[..4] == [0x3E, 0x42, 0x18, 0xFE]
    }));
    assert!(report.z80_uploads.iter().any(|image| {
        image.moment == relift_segacd_analyze::Z80Moment::ResetRelease
            && image.bytes[..4] == [0x06, 0xA7, 0x18, 0xFE]
            && image.mask[..4].iter().all(|&written| written)
            && image.ram_reads.contains(&(0xFF_2000, 0xFF_2004))
    }));
}

#[test]
fn z80_replay_preserves_release_versions_and_actual_bus_lanes() {
    let report = z80_boot(&[
        0x33FC, 0x3E42, 0x00A0, 4, 0x33FC, 0x0100, 0x00A1, 0x1100, 0x33FC, 0x0100, 0x00A1, 0x1200,
        0x13FC, 0x003E, 0x00A0, 0, 0x13FC, 0x0042, 0x00A0, 1, 0x33FC, 0x18FF, 0x00A0, 2, 0x13FC,
        0x00FE, 0x00A0, 3, 0x33FC, 0, 0x00A1, 0x1100, 0x33FC, 0x0100, 0x00A1, 0x1100, 0x13FC,
        0x0017, 0x00A0, 1, 0x33FC, 0, 0x00A1, 0x1200, 0x33FC, 0x0100, 0x00A1, 0x1200, 0x33FC, 0,
        0x00A1, 0x1100, 0x60FE,
    ]);
    let first = &report.z80_uploads[0];
    let second = &report.z80_uploads[1];
    assert_eq!(&first.bytes[..4], &[0x3E, 0x42, 0x18, 0xFE]);
    assert_eq!(&second.bytes[..4], &[0x3E, 0x17, 0x18, 0xFE]);
    assert_eq!(first.moment, relift_segacd_analyze::Z80Moment::BusRelease);
    assert_eq!(
        second.moment,
        relift_segacd_analyze::Z80Moment::ResetRelease
    );
    assert_eq!(&first.mask[..6], &[true, true, true, true, false, false]);
    assert_eq!(&second.mask[..6], &first.mask[..6]);
    assert_eq!(report.z80_writer_sites.len(), 6);
    assert_eq!(report.z80_candidate_writer_sites.len(), 5);
}

fn expected_prg() -> (Vec<u8>, Vec<bool>) {
    let (p, t, b) = sub_program();
    let mut bytes = vec![0u8; PRG_RAM_LEN as usize];
    let mut mask = vec![false; PRG_RAM_LEN as usize];
    for (at, src) in [(0u32, &p.0), (0x5F00, &t.0), (BANK1_AT, &b.0)] {
        for (k, v) in src.iter().enumerate() {
            bytes[at as usize + k] = *v;
            mask[at as usize + k] = true;
        }
    }
    (bytes, mask)
}

fn run() -> Report {
    analyze(&bios(), Config::default())
}

#[test]
fn the_sub_image_is_recovered_byte_for_byte() {
    let r = run();
    let text = r.summary();
    let img = r
        .sub_image
        .as_ref()
        .unwrap_or_else(|| panic!("no sub image: {text}"));
    let (bytes, mask) = expected_prg();
    assert_eq!(img.mask, mask, "{text}");
    assert!(img.bytes == bytes, "{text}");
    assert_eq!(
        img.written,
        (SUB_LEN + 0x100 + BANK1_LEN) as usize,
        "{text}"
    );
    assert_eq!(img.extent, Some((0, BANK1_AT + BANK1_LEN)), "{text}");
    assert_eq!(img.moment.name(), "sub-release", "{text}");
    assert!(!img.power_on_bank, "{text}");
    assert!(r.upload_sites.contains(&MAIN_COPY), "{text}");
}

#[test]
fn main_functions_come_from_the_vectors_and_calls() {
    let r = run();
    let text = r.summary();
    for (a, k) in [
        (0x200, "vector:reset"),
        (MAIN_HBLANK, "vector:hblank"),
        (MAIN_VBLANK, "vector:vblank"),
    ] {
        assert_eq!(
            r.main.functions.get(&a).map(String::as_str),
            Some(k),
            "{text}"
        );
    }
    assert!(r.main.functions.contains_key(&MAIN_COPY), "{text}");
    assert!(r.main.functions.contains_key(&MAIN_STUB), "{text}");
    assert!(!r.main.truncated, "{text}");
}

#[test]
fn sub_functions_come_from_the_vectors_and_the_jump_table() {
    let r = run();
    let text = r.summary();
    let f = &r.sub.functions;
    assert_eq!(
        f.get(&SUB_RESET).map(String::as_str),
        Some("vector:reset"),
        "{text}"
    );
    assert_eq!(
        f.get(&SUB_LEVEL3).map(String::as_str),
        Some("vector:level3"),
        "{text}"
    );
    assert!(f.contains_key(&0x5F7C), "{text}");
    assert!(r.sub.instructions.contains_key(&SUB_LEVEL2), "{text}");
    assert!(f.contains_key(&SUB_CDBIOS), "{text}");
    assert!(f.contains_key(&BANK1_AT), "{text}");
    assert_eq!(
        f.get(&SUB_BURAM).map(String::as_str),
        Some("jump-table-target:5f40"),
        "{text}"
    );
    let slots: Vec<(u32, u32)> = r.jump_table.iter().map(|(a, s)| (*a, s.target)).collect();
    assert_eq!(
        slots,
        [
            (0x5F22, SUB_CDBIOS),
            (0x5F40, SUB_BURAM),
            (0x5F7C, SUB_LEVEL2)
        ],
        "{text}"
    );
    assert!(!r.sub.truncated, "{text}");
}

#[test]
fn indirect_jumps_through_ram_tables_are_reported_not_guessed() {
    let r = run();
    let text = r.summary();
    let main_site = MAIN_VBLANK + 0x12;
    let sub_site = SUB_LEVEL3 + 6;
    let open = r.unresolved();
    assert!(
        open.iter()
            .any(|(c, a, o)| *c == "main" && *a == main_site && matches!(o, Open::Indirect(_))),
        "{text}"
    );
    assert!(
        open.iter()
            .any(|(c, a, o)| *c == "sub" && *a == sub_site && matches!(o, Open::Indirect(_))),
        "{text}"
    );
    assert!(r.main.indirect[&main_site].targets.is_empty(), "{text}");
    assert!(r.sub.indirect[&sub_site].targets.is_empty(), "{text}");
}

#[test]
fn counts() {
    let r = run();
    let s = r.stats();
    println!("{}", r.summary());
    assert_eq!(s.slots, 3);
    assert_eq!(s.sub_bytes, (SUB_LEN + 0x100 + BANK1_LEN) as usize);
    assert!(s.main[0] >= 5 && s.sub[0] >= 6, "{s:?}");
    assert_eq!(s.main[3], 1, "{}", r.summary());
    assert_eq!(s.sub[3], 1, "{}", r.summary());
}

fn analyze(rom: &[u8], config: Config) -> Report {
    relift_discover::engine::agenda::check_order(
        || discover(rom, config),
        |a, b| {
            assert_eq!(a.main.instructions, b.main.instructions);
            assert_eq!(a.main.unresolved, b.main.unresolved);
            assert_eq!(a.sub.instructions, b.sub.instructions);
            assert_eq!(a.sub.unresolved, b.sub.unresolved);
        },
    )
}

#[test]
fn a_branch_target_splits_the_fallthrough_block() {
    let mut rom = Img(vec![0; 0x2_0000]);
    rom.long(0, 0xFF_FE00);
    rom.long(4, 0x200);
    rom.words(0x200, &[0x4A00, 0x6602, 0x4E71, 0x4E71, 0x4E72, 0x2700]);
    let code = analyze(&rom.0, Config::default()).main;
    assert!(code.instructions.contains_key(&0x206));
    assert!(code.blocks.contains(&(0x204, 0x206)));
}
