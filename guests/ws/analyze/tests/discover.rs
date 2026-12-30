//! Discovery on synthetic cartridges built with `relift_ws_formats::synth`
//! and hand-assembled V30MZ bytes, never game data: the footer's reset far
//! jump, near and far calls, an interrupt vector stored to the vector
//! table, a bank switch then a far call into the switched bank, and a jump
//! nothing resolves.

use relift_ws_analyze::{Config, Loc, Report, UnresolvedKind, analyze as discover};
use relift_ws_formats::synth;

/// A cartridge of `banks` 64 KiB banks (2 or 4) whose footer jumps to
/// 4000:0000 (image offset 0 at power on), with `code` placed at image
/// offsets.
fn cart(banks: usize, code: &[(usize, &[u8])]) -> Vec<u8> {
    let mut rom = synth::rom(&synth::Spec {
        len: banks * 0x1_0000,
        rom_size: if banks == 2 { 0x00 } else { 0x01 },
        ..Default::default()
    });
    for (at, bytes) in code {
        rom[*at..*at + bytes.len()].copy_from_slice(bytes);
    }
    rom
}

fn found(r: &Report, pc: u32, offset: u32) -> bool {
    r.instructions.contains_key(&Loc::rom(pc, offset))
}

fn run(rom: &[u8]) -> Report {
    analyze(rom, Config::default()).expect("footer")
}

/// At 4000:0000: `CALL 0010` (E8 0D 00), `CALL F000:0020` (9A 20 00 00
/// F0), `HLT` (F4), `JMP $` (EB FE). At 4000:0010: `RET` (C3). At
/// F000:0020, in the last bank at power on: `RETF` (CB).
#[test]
fn the_reset_jump_and_near_and_far_calls_are_followed() {
    let rom = cart(
        2,
        &[
            (
                0x0,
                &[
                    0xE8, 0x0D, 0x00, 0x9A, 0x20, 0x00, 0x00, 0xF0, 0xF4, 0xEB, 0xFE,
                ],
            ),
            (0x10, &[0xC3]),
            (0x1_0020, &[0xCB]),
        ],
    );
    let r = run(&rom);
    assert!(r.unresolved.is_empty(), "{:?}", r.unresolved);
    assert!(found(&r, 0xFFFF_0000, 0x1_FFF0), "the footer's far jump");
    for (pc, off) in [
        (0x4000_0000, 0x0),
        (0x4000_0003, 0x3),
        (0x4000_0008, 0x8),
        (0x4000_0009, 0x9),
        (0x4000_0010, 0x10),
        (0xF000_0020, 0x1_0020),
    ] {
        assert!(found(&r, pc, off), "{pc:08x}: {:x?}", r.instructions);
    }
    assert_eq!(r.instructions.len(), 7, "{:x?}", r.instructions);
    let fns: Vec<u32> = r.functions.iter().map(|l| l.pc).collect();
    assert_eq!(
        fns,
        [0x4000_0000, 0x4000_0010, 0xF000_0020, 0xFFFF_0000],
        "the root, the reset jump's target and both call targets"
    );
    let far = r.functions.iter().find(|l| l.pc == 0xF000_0020).unwrap();
    assert_eq!(
        (far.cs(), far.linear(), far.bank()),
        (0xF000, 0xF_0020, Some(1))
    );
}

/// At 4000:0000: `XOR AX,AX` (31 C0), `MOV DS,AX` (8E D8), `MOV word
/// [0040],0030` (C7 06 40 00 30 00), `MOV [0042],CS` (8C 0E 42 00),
/// `MOV AL,08` (B0 08), `OUT B0,AL` (E6 B0), `INT 10` (CD 10), `HLT` (F4),
/// `JMP $` (EB FE).
/// At 4000:0030, the handler of vector 0x10: `IRET` (CF).
#[test]
fn a_vector_stored_to_the_table_becomes_a_root() {
    let rom = cart(
        2,
        &[
            (
                0x0,
                &[
                    0x31, 0xC0, 0x8E, 0xD8, 0xC7, 0x06, 0x40, 0x00, 0x30, 0x00, 0x8C, 0x0E, 0x42,
                    0x00, 0xB0, 0x08, 0xE6, 0xB0, 0xCD, 0x10, 0xF4, 0xEB, 0xFE,
                ],
            ),
            (0x30, &[0xCF]),
        ],
    );
    let r = run(&rom);
    assert!(r.unresolved.is_empty(), "{:?}", r.unresolved);
    assert_eq!(
        r.vectors
            .get(&0x40)
            .map(|v| v.iter().copied().collect::<Vec<_>>()),
        Some(vec![0x4000_0030])
    );
    assert!(found(&r, 0x4000_0030, 0x30), "the handler is found");
    assert!(
        found(&r, 0x4000_0014, 0x14),
        "the code after INT 10 is reached"
    );
    assert_eq!(r.vector_base.iter().copied().collect::<Vec<_>>(), [0x08]);
}

/// At 4000:0000: `MOV AL,01` (B0 01), `OUT C2,AL` (E6 C2), `CALL
/// 2000:0040` (9A 40 00 00 20), `HLT` (F4), `JMP $` (EB FE). With port 0xC2 at 1 the ROM
/// bank 0 window reads image bank 1, so 2000:0040 is offset 0x10040:
/// `RETF` (CB). At power on it would read bank 3 (offset 0x30040), which
/// holds `JMP AX` (FF E0) and must not be found.
#[test]
fn a_far_call_after_a_bank_switch_reaches_the_switched_bank() {
    let rom = cart(
        4,
        &[
            (
                0x0,
                &[
                    0xB0, 0x01, 0xE6, 0xC2, 0x9A, 0x40, 0x00, 0x00, 0x20, 0xF4, 0xEB, 0xFE,
                ],
            ),
            (0x1_0040, &[0xCB]),
            (0x3_0040, &[0xFF, 0xE0]),
        ],
    );
    let r = run(&rom);
    assert!(r.unresolved.is_empty(), "{:?}", r.unresolved);
    assert!(found(&r, 0x2000_0040, 0x1_0040), "{:x?}", r.instructions);
    assert!(!found(&r, 0x2000_0040, 0x3_0040));
    assert!(found(&r, 0x4000_0009, 0x9), "the far call returns");
    assert_eq!(
        r.bank_writes
            .get(&0xC2)
            .map(|v| v.iter().copied().collect::<Vec<_>>()),
        Some(vec![1])
    );
}

/// At 4000:0000: `JMP AX` (FF E0) with AX unknown.
#[test]
fn a_jump_through_an_unknown_register_goes_to_the_stop_report() {
    let rom = cart(2, &[(0x0, &[0xFF, 0xE0])]);
    let r = run(&rom);
    assert_eq!(r.count(&[UnresolvedKind::Jump]), 1, "{:?}", r.unresolved);
    let (site, _) = r.unresolved.iter().next().unwrap();
    assert_eq!(site.pc, 0x4000_0000);
}

/// At 4000:0000: `IN AL,10` (E4 10) leaves AL unknown, `OUT C3,AL` (E6 C3) maps an unknown bank at
/// 3000:0000, and `JMP 3000:0000` (EA 00 00 00 30) has no known code.
#[test]
fn code_in_a_window_with_an_unknown_bank_goes_to_the_stop_report() {
    let rom = cart(
        2,
        &[(0x0, &[0xE4, 0x10, 0xE6, 0xC3, 0xEA, 0x00, 0x00, 0x00, 0x30])],
    );
    let r = run(&rom);
    assert_eq!(r.count(&[UnresolvedKind::Bank]), 1, "{:?}", r.unresolved);
}

/// Store just the opcode of a far jump in RAM. The four operand bytes
/// are unknown; the decoder's zero padding must not become a lifted target.
#[test]
fn a_partial_ram_instruction_never_becomes_a_dispatch_entry() {
    let code = [
        0xB8, 0x00, 0x00, 0x8E, 0xD8, 0xC6, 0x06, 0x00, 0x20, 0xEA, 0xEA, 0x00, 0x20, 0x00, 0x00,
    ];
    let r = run(&cart(2, &[(0, &code)]));
    assert_eq!(r.count(&[UnresolvedKind::IramUnknown]), 1);
    assert!(!r.instructions.keys().any(|loc| loc.pc == 0x2000));
}

#[test]
fn a_zero_budget_counts_distinct_pending_interrupt_roots() {
    let rom = cart(2, &[(0, &[0xEB, 0xFE])]);
    let roots = [0xFFFF_0000, 0x4000_0000, 0x4000_0000];
    let r = relift_ws_analyze::analyze_from(&rom, &roots, Config { budget: 0 }).expect("footer");
    assert!(r.stats.truncated);
    assert_eq!(r.stats.runs, 0);
    assert_eq!(r.stats.steps, 0);
    assert_eq!(r.stats.keys, 2);
}

fn analyze(rom: &[u8], config: Config) -> relift_ws_formats::Result<Report> {
    relift_discover::engine::agenda::check_order(
        || discover(rom, config),
        |a, b| {
            let (Ok(a), Ok(b)) = (a, b) else {
                assert_eq!(a.is_ok(), b.is_ok());
                return;
            };
            assert_eq!(a.instructions, b.instructions);
            assert_eq!(a.unresolved, b.unresolved);
        },
    )
}

#[test]
fn segment_and_offset_wrap_to_the_twenty_bit_bus() {
    use relift_ws_analyze::Abs;
    let segments = Abs::of([0xffff, 0x4000]);
    let targets = segments.shl(4).add(&Abs::K(0x20), 0xf_ffff);
    assert_eq!(targets, Abs::of([0x10, 0x4_0020]));
}

#[test]
fn a_two_value_compare_partitions_both_sides() {
    let code = [0xE4, 0x20, 0x3C, 0x02, 0x73, 0x02, 0xEB, 0xFE, 0xEB, 0xFE];
    let r = run(&cart(2, &[(0, &code)]));
    assert!(found(&r, 0x4000_0006, 6));
    assert!(found(&r, 0x4000_0008, 8));
    assert!(r.stats.bounded > 0);
}

#[test]
fn a_known_byte_below_the_limit_excludes_the_high_branch() {
    let code = [0xB0, 0x01, 0x3C, 0x03, 0x73, 0x02, 0xEB, 0xFE, 0xEB, 0xFE];
    let r = run(&cart(2, &[(0, &code)]));
    assert!(found(&r, 0x4000_0006, 6));
    assert!(!found(&r, 0x4000_0008, 8));
}
