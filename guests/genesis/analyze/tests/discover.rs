//! Each discovery pattern on a synthetic cartridge built here.

use relift_genesis_analyze::synth::{Cart, STUB, hl};
use relift_genesis_analyze::{Config, Moment, Open, Report, Stop, analyze as discover};

const RESET: u32 = 0x300;
const STOP_MASKED: [u16; 2] = [0x4E72, 0x2700];

fn run(c: &Cart) -> Report {
    analyze(&c.bytes, Config::default())
}

fn found(r: &Report, a: u32) -> bool {
    r.m68k.instructions.contains_key(&a)
}

fn cart() -> Cart {
    let mut c = Cart::new();
    c.vector(1, RESET);
    c
}

fn open_sites(r: &Report) -> Vec<u32> {
    r.m68k.unresolved.keys().copied().collect()
}

fn watcher_seeds(r: &Report, expected: &[(u32, &[u32])]) {
    assert_eq!(
        open_sites(r),
        expected.iter().map(|(pc, _)| *pc).collect::<Vec<_>>()
    );
    for &(pc, targets) in expected {
        let site = &r.m68k.indirect[&pc];
        assert!(site.unresolved());
        assert_eq!(site.targets, targets.iter().copied().collect());
        assert!(targets.iter().all(|&t| found(r, t)));
    }
}

#[test]
fn every_vector_is_a_root_and_a_trap_comes_back() {
    let mut c = cart();
    c.words(RESET, &[0x4E40]).words(RESET + 2, &STOP_MASKED);
    c.words(RESET + 6, &[0; 8]);
    c.vector(30, 0x400).words(0x400, &[0x4E73]);
    c.vector(28, 0x500).words(0x500, &[0x4E73]);
    c.vector(32, 0x600).words(0x600, &[0x7001, 0x4E73]);
    let r = run(&c);
    for a in [RESET, RESET + 2, 0x400, 0x500, 0x600, 0x602, STUB] {
        assert!(found(&r, a), "{a:#x}");
    }
    assert_eq!(r.m68k.functions[&0x400], "vector:vblank");
    assert_eq!(r.m68k.functions[&0x500], "vector:hblank");
    assert_eq!(r.m68k.functions[&0x600], "vector:trap0");
    assert_eq!(r.m68k.stops.get(&(RESET + 2)), Some(&Stop::Stopped));
    assert!(!found(&r, RESET + 6), "walked past STOP #$2700 into zeros");
    assert_eq!(open_sites(&r), [RESET]);
    assert_eq!(r.m68k.indirect[&RESET].targets, [RESET + 2].into());
}

#[test]
fn paths_end_at_halt_loops_and_exceptions_that_do_not_return() {
    let mut c = cart();
    c.words(
        RESET,
        &[
            0x4A79, 0x00FF, 0x0000, 0x6704, 0x4AFC, 0x0000, 0xA000, 0x0000,
        ],
    );
    let r = run(&c);
    assert!(found(&r, RESET + 8) && found(&r, RESET + 12));
    assert!(!found(&r, RESET + 10), "past ILLEGAL");
    assert!(!found(&r, RESET + 14), "past line A");
    assert_eq!(r.m68k.stops.get(&(RESET + 8)), Some(&Stop::Exception));
    assert_eq!(r.m68k.stops.get(&(RESET + 12)), Some(&Stop::Exception));
    assert_eq!(r.m68k.stops.get(&STUB), Some(&Stop::Loop));
    assert!(!found(&r, STUB + 2), "past bra.s *");
}

#[test]
fn direct_calls_return_to_the_caller() {
    let mut c = cart();
    c.words(RESET, &[0x4EB9, 0x0000, 0x1000, 0x6100, 0x0CF8])
        .words(RESET + 10, &STOP_MASKED);
    c.words(0x1000, &[0x7001, 0x4E75]);
    let r = run(&c);
    for a in [0x1000, 0x1002, RESET + 6, RESET + 10] {
        assert!(found(&r, a), "{a:#x}");
    }
    assert_eq!(r.m68k.functions[&0x1000], "call");
}

#[test]
fn pc_relative_word_offset_table() {
    let mut c = cart();
    c.words(
        RESET,
        &[
            0x3039, 0x00FF, 0x0000, 0xD040, 0x303B, 0x0006, 0x4EFB, 0x0002,
        ],
    );
    c.words(0x310, &[0x10, 0x20, 0x30, 0, 0, 0, 0, 0]);
    for t in [0x320, 0x330, 0x340] {
        c.words(t, &STOP_MASKED);
    }
    let r = run(&c);
    for t in [0x320, 0x330, 0x340] {
        assert!(found(&r, t), "{t:#x}");
    }
    let site = &r.m68k.indirect[&(RESET + 12)];
    assert_eq!(site.targets, [0x320, 0x330, 0x340].into());
    assert_eq!(open_sites(&r), [RESET + 12]);
    assert!(site.how.contains("unproven-table"));
}

#[test]
fn a_bounds_check_ends_a_table_that_plausible_entries_continue() {
    let mut c = cart();
    c.words(
        RESET,
        &[
            0x3039, 0x00FF, 0x0000, 0xB07C, 0x0002, 0x620A, 0xD040, 0x303B, 0x0010, 0x4EFB, 0x000C,
        ],
    );
    c.words(RESET + 0x16, &STOP_MASKED);
    c.words(0x320, &[0x20, 0x30, 0x40, 0x50, 0, 0, 0, 0]);
    for t in [0x340, 0x350, 0x360, 0x370] {
        c.words(t, &STOP_MASKED);
    }
    let r = run(&c);
    for t in [0x340, 0x350, 0x360] {
        assert!(found(&r, t), "{t:#x}");
    }
    assert!(!found(&r, 0x370), "past the bound");
    let site = &r.m68k.indirect[&(RESET + 0x12)];
    assert_eq!(site.targets.len(), 3, "{site:?}");
    assert!(site.how.contains("bounded"), "{site:?}");
    assert!(open_sites(&r).is_empty(), "{:?}", r.m68k.unresolved);
}

#[test]
fn absolute_long_pointer_table() {
    let mut c = cart();
    c.words(RESET, &[0x41F9, 0x0000, 0x2000, 0x2070, 0x0000, 0x4ED0]);
    c.long(0x2000, 0x2100)
        .long(0x2004, 0x2200)
        .long(0x2008, 0xFFFF_FFFF);
    c.words(0x2100, &STOP_MASKED).words(0x2200, &STOP_MASKED);
    let r = run(&c);
    assert!(found(&r, 0x2100) && found(&r, 0x2200));
    assert!(r.m68k.indirect[&(RESET + 10)].how.contains("table4"));
}

#[test]
fn branch_table_of_bra_instructions() {
    let mut c = cart();
    c.words(RESET, &[0xD040, 0xD040, 0x4EFB, 0x0002]);
    c.words(RESET + 8, &[0x6000, 0x00F6, 0x6000, 0x01F2, 0x6000, 0x02EE]);
    for t in [0x400, 0x500, 0x600] {
        c.words(t, &STOP_MASKED);
    }
    let r = run(&c);
    for t in [0x400, 0x500, 0x600] {
        assert!(found(&r, t), "{t:#x}");
    }
    assert!(!found(&r, RESET + 20));
}

#[test]
fn pushed_address_and_rts_is_a_jump() {
    let mut c = cart();
    c.words(RESET, &[0x4879, 0x0000, 0x3000, 0x4E75]);
    c.words(0x3000, &[0x41F9, 0x0000, 0x2400, 0x2F30, 0x0000, 0x4E75]);
    c.long(0x2400, 0x3100).long(0x2404, 0x3200).long(0x2408, 0);
    c.words(0x3100, &STOP_MASKED).words(0x3200, &STOP_MASKED);
    let r = run(&c);
    for t in [0x3000, 0x3100, 0x3200] {
        assert!(found(&r, t), "{t:#x}");
    }
    assert!(r.m68k.indirect[&(RESET + 6)].how.contains("push-return"));
    assert_eq!(open_sites(&r), [RESET + 6, 0x300A]);
    assert_eq!(r.m68k.indirect[&(RESET + 6)].targets, [0x3000].into());
    assert_eq!(r.m68k.indirect[&0x300A].targets, [0x3100, 0x3200].into());
    assert!(r.m68k.indirect[&0x300A].how.contains("unproven-table"));
}

#[test]
fn code_pointers_stored_to_ram_reach_the_calls_through_them() {
    let mut c = cart();
    c.words(RESET, &[0x23FC]).words(RESET + 2, &hl(0x4000));
    c.words(RESET + 6, &hl(0xFF_0010));
    c.words(
        RESET + 10,
        &[0x2279, 0x00FF, 0x0020, 0x237C, 0x0000, 0x4100, 0x0008],
    );
    c.words(RESET + 24, &[0x4E72, 0x2300, 0x60FA]);
    c.vector(30, 0x600).words(
        0x600,
        &[
            0x2079, 0x00FF, 0x0010, 0x4E90, 0x2479, 0x00FF, 0x0024, 0x206A, 0x0008, 0x4E90, 0x4E73,
        ],
    );
    c.words(0x4000, &[0x4E75]).words(0x4100, &[0x4E75]);
    let r = run(&c);
    assert!(found(&r, 0x4000), "through the RAM cell");
    assert!(found(&r, 0x4100), "through the object field");
    assert!(r.m68k.indirect[&0x606].how.contains("via-ram"));
    assert!(r.m68k.indirect[&0x612].how.contains("via-field"));
    assert!(found(&r, 0x614));
    watcher_seeds(&r, &[(0x606, &[0x4000]), (0x612, &[0x4100])]);
}

#[test]
fn a_callback_passed_in_a_register() {
    let mut c = cart();
    c.words(RESET, &[0x41F9, 0x0000, 0x4200, 0x4EB9, 0x0000, 0x1100])
        .words(RESET + 12, &STOP_MASKED);
    c.words(0x1100, &[0x4E90, 0x4E75]).words(0x4200, &[0x4E75]);
    let r = run(&c);
    assert!(found(&r, 0x4200) && found(&r, RESET + 12));
}

#[test]
fn returns_through_a_moved_stack() {
    let mut c = cart();
    c.words(RESET, &[0x4EB9, 0x0000, 0x1200, 0x1234])
        .words(RESET + 8, &[0x4EB9, 0x0000, 0x1300])
        .words(RESET + 14, &STOP_MASKED);
    c.words(0x1200, &[0x205F, 0x3018, 0x4ED0]);
    c.words(0x1300, &[0x4EB9, 0x0000, 0x1400, 0x4AFC]);
    c.words(0x1400, &[0x588F, 0x4E75]);
    let r = run(&c);
    assert!(found(&r, RESET + 8), "after the inline word");
    assert!(!found(&r, RESET + 6), "the inline word is data");
    assert!(
        found(&r, RESET + 14),
        "the grandchild returned for its caller"
    );
    assert!(!found(&r, 0x1306), "nothing returns to 0x1306");
    assert!(open_sites(&r).is_empty(), "{:?}", r.m68k.unresolved);
}

#[test]
fn an_unknown_jump_is_reported_not_guessed() {
    let mut c = cart();
    c.words(RESET, &[0x2079, 0x00FF, 0x0040, 0x4ED0]);
    let r = run(&c);
    assert_eq!(open_sites(&r), vec![RESET + 6]);
    let opens = &r.m68k.unresolved[&(RESET + 6)];
    assert!(
        opens
            .iter()
            .any(|o| matches!(o, Open::Indirect(h) if h.contains("ram"))),
        "{opens:?}"
    );
}

const Z80: [u8; 15] = [
    0, 0, 0, 0, 0xF3, 0x31, 0xF0, 0x1F, 0x3A, 0x00, 0x1F, 0xB7, 0x28, 0xFA, 0x76,
];

fn z80_checks(r: &Report, want: &[u8]) {
    let img = r
        .images
        .iter()
        .find(|i| i.bytes[..want.len()] == *want)
        .unwrap_or_else(|| panic!("no image: {:?} {:?}", r.runs, r.upload_sites));
    assert_eq!(img.written, want.len());
    assert_eq!(img.sha256.len(), 64);
    for a in [0x0000, 0x0004, 0x0008, 0x000C, 0x000E] {
        assert!(img.code.instructions.contains_key(&a), "z80 {a:#x}");
    }
    assert_eq!(img.code.stops.get(&0x000E), Some(&Stop::Stopped));
    assert!(!img.code.instructions.contains_key(&0x000F));
}

#[test]
fn plain_z80_upload_is_recovered_and_walked() {
    let mut c = cart();
    c.words(
        RESET,
        &[
            0x33FC, 0x0100, 0x00A1, 0x1100, 0x33FC, 0x0100, 0x00A1, 0x1200, 0x41F9, 0x0000, 0x5000,
            0x43F9, 0x00A0, 0x0000, 0x303C, 0x000E, 0x12D8, 0x51C8, 0xFFFC, 0x33FC, 0x0000, 0x00A1,
            0x1200, 0x33FC, 0x0100, 0x00A1, 0x1200, 0x33FC, 0x0000, 0x00A1, 0x1100, 0x4E72, 0x2700,
        ],
    );
    c.raw(0x5000, &Z80);
    let r = run(&c);
    assert!(
        r.upload_sites.contains(&(RESET + 32)),
        "{:?}",
        r.upload_sites
    );
    z80_checks(&r, &Z80);
    assert_eq!(r.images[0].moment, Moment::ResetRelease);
    let writes = r
        .accesses
        .iter()
        .filter(|a| a.pc == RESET + 32 && a.write && a.addr == 0xA0_0000)
        .collect::<Vec<_>>();
    assert_eq!(writes.len(), 1);
    assert_eq!(writes[0].value, Some(0));
}

#[test]
fn z80_release_before_unknown_work_ram_keeps_only_the_observed_image() {
    let mut c = cart();
    let boot = [
        0x33FC, 0x0100, 0x00A1, 0x1100, 0x33FC, 0x0100, 0x00A1, 0x1200, 0x41F9, 0, 0x5000, 0x43F9,
        0x00A0, 0, 0x303C, 14, 0x12D8, 0x51C8, 0xFFFC, 0x33FC, 0, 0x00A1, 0x1100,
    ];
    c.words(RESET, &boot);
    c.words(RESET + 46, &[0x1039, 0x00FF, 0x2000, 0x4E72, 0x2700]);
    c.raw(0x5000, &Z80);
    let report = run(&c);
    z80_checks(&report, &Z80);
    assert!(
        report.images.iter().all(|image| {
            image.moment == Moment::BusRelease && !report.runs[image.run].ram_zero
        })
    );

    c.words(RESET, &[0x1039, 0x00FF, 0x2000]);
    c.words(RESET + 6, &boot);
    c.words(RESET + 52, &STOP_MASKED);
    assert!(run(&c).images.is_empty());
}

#[test]
fn compressed_z80_upload_is_recovered_by_running_the_decoder() {
    let mut c = cart();
    c.words(
        RESET,
        &[
            0x41F9, 0x0000, 0x5000, 0x43F9, 0x00A0, 0x0000, 0x4EB9, 0x0000, 0x1000,
        ],
    )
    .words(RESET + 18, &STOP_MASKED);
    c.words(
        0x1000,
        &[
            0x7000, 0x1018, 0x670C, 0x1218, 0x5340, 0x12C1, 0x51C8, 0xFFFC, 0x60EE, 0x4E75,
        ],
    );
    let mut rle = vec![4u8, 0];
    for b in &Z80[4..] {
        rle.extend([1, *b]);
    }
    rle.push(0);
    c.raw(0x5000, &rle);
    let r = run(&c);
    let run0 = &r.runs[0];
    assert_eq!(run0.entry, 0x1000);
    assert_eq!(run0.result, "returned");
    let writes: std::collections::BTreeSet<_> = r
        .upload_writes
        .iter()
        .filter(|a| a.pc == 0x100A)
        .flat_map(|a| a.start..a.end)
        .collect();
    assert_eq!(writes, (0xA0_0000..0xA0_0000 + Z80.len() as u32).collect());
    z80_checks(&r, &Z80);
}

#[test]
fn z80_upload_uses_length_initialized_in_work_ram_by_startup() {
    let mut c = cart();
    c.words(
        RESET,
        &[
            0x33FC, 0x0100, 0x00A1, 0x1100, 0x33FC, 0x0100, 0x00A1, 0x1200, 0x33FC, 0x000E, 0x00FF,
            0x2000, 0x4EB9, 0, 0x1000, 0x4E72, 0x2700,
        ],
    );
    c.words(
        0x1000,
        &[
            0x3039, 0x00FF, 0x2000, 0x41F9, 0, 0x5000, 0x43F9, 0x00A0, 0, 0x12D8, 0x51C8, 0xFFFC,
            0x33FC, 0, 0x00A1, 0x1100, 0x4E75,
        ],
    );
    c.raw(0x5000, &Z80);
    z80_checks(&run(&c), &Z80);
}

#[test]
fn z80_upload_polls_not_granted_while_reset_is_asserted() {
    let mut c = cart();
    c.words(
        RESET,
        &[
            0x33FC, 0, 0x00A1, 0x1200, 0x33FC, 0x0100, 0x00A1, 0x1100, 0x70FF, 0x0839, 0, 0x00A1,
            0x1110, 0x56C8, 0xFFF6, 0x6726, 0x33FC, 0x0100, 0x00A1, 0x1200, 0x41F9, 0, 0x5000,
            0x43F9, 0x00A0, 0, 0x0240, 0x000E, 0x12D8, 0x51C8, 0xFFFC, 0x33FC, 0, 0x00A1, 0x1100,
            0x4E72, 0x2700,
        ],
    );
    c.raw(0x5000, &Z80);
    let report = run(&c);
    z80_checks(&report, &Z80);
    assert!(
        report.images.iter().any(|image| {
            image.moment == Moment::BusRelease && report.runs[image.run].entry == RESET
        }),
        "{:?}",
        report.runs
    );
    c.words(RESET + 0x14, &[1]);
    let unknown = run(&c);
    assert!(
        !unknown
            .images
            .iter()
            .any(|image| image.bytes[..Z80.len()] == Z80)
    );
}

#[test]
fn saved_registers_on_the_stack_keep_the_return_address() {
    let mut c = cart();
    c.words(RESET, &[0x4EB9, 0x0000, 0x1500])
        .words(RESET + 6, &STOP_MASKED);
    c.words(0x1500, &[0x48E7, 0x3F20, 0x7001, 0x4CDF, 0x04FC, 0x4E75]);
    let r = run(&c);
    assert!(found(&r, RESET + 6), "{:?}", r.m68k.unresolved);
    assert!(open_sites(&r).is_empty(), "{:?}", r.m68k.unresolved);
}

#[test]
fn a_handler_passed_on_the_stack_and_stored_to_ram() {
    let mut c = cart();
    c.words(
        RESET,
        &[0x4879, 0x0000, 0x4300, 0x4EB9, 0x0000, 0x1600, 0x588F],
    )
    .words(RESET + 14, &[0x4E72, 0x2300, 0x60FA]);
    c.words(0x1600, &[0x23EF, 0x0004, 0x00FF, 0x0030, 0x4E75]);
    c.vector(30, 0x700)
        .words(0x700, &[0x2079, 0x00FF, 0x0030, 0x4E90, 0x4E73]);
    c.words(0x4300, &[0x4E75]);
    let r = run(&c);
    assert!(found(&r, 0x4300), "{:?}", r.m68k.unresolved);
    assert!(r.m68k.indirect[&0x706].how.contains("via-ram"));
    watcher_seeds(&r, &[(0x706, &[0x4300])]);
}

#[test]
fn a_handler_passed_in_a_register_and_stored_to_ram() {
    let mut c = cart();
    c.words(RESET, &[0x203C, 0x0000, 0x4400, 0x4EB9, 0x0000, 0x1700])
        .words(RESET + 12, &[0x4E72, 0x2300, 0x60FA]);
    c.vector(30, 0x700)
        .words(0x700, &[0x2079, 0x00FF, 0x0034, 0x4E90, 0x4E73]);
    c.words(0x1700, &[0x23C0, 0x00FF, 0x0034, 0x4E75]);
    c.words(0x4400, &[0x4E75]);
    let r = run(&c);
    assert!(found(&r, 0x4400), "{:?}", r.m68k.unresolved);
    watcher_seeds(&r, &[(0x706, &[0x4400])]);
}

#[test]
fn a_counted_loop_on_itself_falls_through() {
    let mut c = cart();
    c.words(RESET, &[0x4EB9, 0x0000, 0x1800])
        .words(RESET + 6, &STOP_MASKED);
    c.words(0x1800, &[0x7207, 0x51C9, 0xFFFE, 0x4E75]);
    let r = run(&c);
    assert!(found(&r, 0x1806) && found(&r, RESET + 6));
    assert!(!r.m68k.stops.contains_key(&0x1802));
}

#[test]
fn a_wait_on_ram_loops_and_goes_on() {
    let mut c = cart();
    c.words(RESET, &[0x4A79, 0x00FF, 0x0000, 0x67F8])
        .words(RESET + 8, &STOP_MASKED);
    let r = run(&c);
    assert!(found(&r, RESET + 8));
}

#[test]
fn word_offset_table_with_a_doubled_long_index() {
    let mut c = cart();
    c.words(
        RESET,
        &[
            0x7400, 0x1439, 0x00FF, 0x0000, 0x3002, 0xD080, 0x303B, 0x0806, 0x4EFB, 0x0002,
        ],
    );
    c.words(RESET + 20, &[0x0010, 0x0020, 0x0030]);
    for t in [RESET + 0x24, RESET + 0x34, RESET + 0x44] {
        c.words(t, &STOP_MASKED);
    }
    let r = run(&c);
    for t in [RESET + 0x24, RESET + 0x34, RESET + 0x44] {
        assert!(
            found(&r, t),
            "{t:#x} {:?} {:?}",
            r.m68k.indirect,
            r.m68k.instructions
        );
    }
    assert_eq!(open_sites(&r), [RESET + 16]);
    assert_eq!(
        r.m68k.indirect[&(RESET + 16)].targets,
        [RESET + 0x24, RESET + 0x34, RESET + 0x44].into()
    );
    assert!(
        r.m68k.indirect[&(RESET + 16)]
            .how
            .contains("unproven-table")
    );
}

#[test]
fn callbacks_in_a_rom_record_a_ram_cell_points_at() {
    let mut c = cart();
    c.words(RESET, &[0x23FC]).words(RESET + 2, &hl(0x2800));
    c.words(RESET + 6, &hl(0xFF_015A));
    c.words(RESET + 10, &[0x4E72, 0x2300, 0x60FA]);
    c.vector(30, 0x700).words(
        0x700,
        &[0x2079, 0x00FF, 0x015A, 0x2068, 0x002A, 0x4E90, 0x4E73],
    );
    c.long(0x2800 + 0x2A, 0x4500).words(0x4500, &[0x4E75]);
    let r = run(&c);
    assert!(found(&r, 0x4500), "{:?}", r.m68k.unresolved);
    assert!(r.m68k.indirect[&0x70A].how.contains("via-ram-record"));
    watcher_seeds(&r, &[(0x70A, &[0x4500])]);
}

#[test]
fn word_offset_table_with_a_shared_default_before_the_table() {
    let mut c = cart();
    c.words(
        RESET,
        &[
            0x7400, 0x1439, 0x00FF, 0x0000, 0xD442, 0x303B, 0x2006, 0x4EFB, 0x0002,
        ],
    );
    c.words(RESET + 18, &[0xFF00, 0x0010, 0xFF00, 0x0020, 0x0003]);
    c.words(0x212, &STOP_MASKED);
    c.words(RESET + 0x22, &[0x7001, 0x60FE])
        .words(RESET + 0x32, &[0x7002, 0x60FE]);
    let r = run(&c);
    for t in [RESET + 0x22, RESET + 0x32] {
        assert!(found(&r, t), "{t:#x} {:?}", r.m68k.indirect);
    }
    assert!(found(&r, 0x212));
    assert_eq!(r.m68k.indirect[&(RESET + 14)].targets.len(), 3);
}

#[test]
fn a_callee_writing_a_local_through_a_pointer_kills_the_known_value() {
    let mut c = cart();
    c.words(
        RESET,
        &[
            0x4E56, 0xFFFC, 0x426E, 0xFFFE, 0x486E, 0xFFFE, 0x4EB9, 0x0000, 0x1900, 0x588F, 0x302E,
            0xFFFE, 0x6704, 0x4E71, 0x4E71,
        ],
    )
    .words(RESET + 30, &STOP_MASKED);
    c.words(0x1900, &[0x206F, 0x0004, 0x30BC, 0x0001, 0x4E75]);
    let r = run(&c);
    assert!(found(&r, RESET + 26), "the not-taken side");
}

#[test]
fn an_unknown_call_is_reported_and_the_walk_goes_on_after_it() {
    let mut c = cart();
    c.words(RESET, &[0x2079, 0x00FF, 0x0040, 0x4E90])
        .words(RESET + 8, &STOP_MASKED);
    let r = run(&c);
    assert!(found(&r, RESET + 8));
    assert_eq!(open_sites(&r), vec![RESET + 6]);
    assert!(r.m68k.assumed_returns.contains(&(RESET + 6)));
}

#[test]
fn a_z80_driver_that_patches_its_own_jump_is_walked_with_the_patch() {
    let driver: [u8; 16] = [
        0xF3, 0x21, 0x0D, 0x01, 0x22, 0x08, 0x00, 0xC3, 0x07, 0x00, 0x21, 0x0E, 0x02, 0x22, 0x08,
        0x00,
    ];
    let mut c = cart();
    c.words(
        RESET,
        &[
            0x41F9, 0x0000, 0x5000, 0x43F9, 0x00A0, 0x0000, 0x303C, 0x01FF, 0x12D8, 0x51C8, 0xFFFC,
            0x33FC, 0x0100, 0x00A1, 0x1200, 0x4E72, 0x2700,
        ],
    );
    c.raw(0x5000, &driver).raw(0x510D, &[0x76]);
    let r = run(&c);
    let expanded: Vec<_> = r
        .upload_writes
        .iter()
        .flat_map(|s| {
            (s.start..s.end)
                .step_by(usize::from(s.width))
                .map(move |a| (s.pc, a, s.width))
        })
        .collect();
    assert_eq!(
        expanded,
        (0..512)
            .map(|i| (RESET + 16, 0xA0_0000 + i, 1))
            .collect::<Vec<_>>()
    );
    assert_eq!(r.upload_writes.len(), 1);
    let img = r
        .images
        .iter()
        .find(|i| i.bytes[..16] == driver[..])
        .expect("the image");
    assert!(
        img.code.instructions.contains_key(&0x010D),
        "{:?}",
        img.code
    );
    assert!(img.self_modified.contains(&0x08));
}

#[test]
fn a_callee_fills_a_stack_local_array_whose_objects_are_called_through() {
    let mut c = cart();
    c.words(
        RESET,
        &[
            0x23FC, 0x0000, 0x4600, 0x00FF, 0x0110, 0x4E56, 0xFFF8, 0x4879, 0x00FF, 0x0100, 0x486E,
            0xFFF8, 0x4EB9, 0x0000, 0x1A00, 0x508F, 0x7000, 0x1039, 0x00FF, 0x0000, 0xD080, 0xD080,
            0x2F36, 0x08F8, 0x4EB9, 0x0000, 0x1B00, 0x588F,
        ],
    )
    .words(RESET + 56, &STOP_MASKED);
    c.words(0x1A00, &[0x206F, 0x0004, 0x20AF, 0x0008, 0x4E75]);
    c.words(0x1B00, &[0x206F, 0x0004, 0x2068, 0x0010, 0x4E90, 0x4E75]);
    c.words(0x4600, &[0x4E75]);
    let r = run(&c);
    assert!(found(&r, 0x4600), "{:?}", r.m68k.indirect);
    assert!(found(&r, RESET + 56));
    watcher_seeds(&r, &[(0x1B08, &[0x4600])]);
}

#[test]
fn a_ram_object_whose_field_holds_a_callback() {
    let mut c = cart();
    c.words(RESET, &[0x23FC]).words(RESET + 2, &hl(0xFF_0200));
    c.words(RESET + 6, &hl(0xFF_015A));
    c.words(RESET + 10, &[0x23FC])
        .words(RESET + 12, &hl(0x4700));
    c.words(RESET + 16, &hl(0xFF_022A));
    c.words(RESET + 20, &[0x4E72, 0x2300, 0x60FA]);
    c.vector(30, 0x700).words(
        0x700,
        &[0x2079, 0x00FF, 0x015A, 0x2068, 0x002A, 0x4E90, 0x4E73],
    );
    c.words(0x4700, &[0x4E75]);
    let r = run(&c);
    assert!(found(&r, 0x4700), "{:?}", r.m68k.indirect);
    watcher_seeds(&r, &[(0x70A, &[0x4700])]);
}

fn call_record(c: &mut Cart, start: u32) {
    c.words(
        start,
        &[
            0x4E56, 0xFFF0, 0x486E, 0xFFF0, 0x4EB9, 0x0000, 0x1C00, 0x588F, 0x7000, 0x1039, 0x00FF,
            0x0000, 0xD080, 0xD080, 0x2076, 0x08F0, 0x2068, 0x001E, 0x4E90,
        ],
    )
    .words(start + 38, &STOP_MASKED);
    c.words(
        0x1C00,
        &[
            0x246F, 0x0004, 0x41F9, 0x00FF, 0x0A00, 0x7200, 0x2588, 0x1800, 0x41E8, 0x002E, 0x5881,
            0x0C41, 0x0008, 0x66F0, 0x4E75,
        ],
    );
}

/// One predecessor supplies both callback values; the other leaves them unknown.
/// A separate vector folds the branch that the callbacks reach with an unknown byte.
#[test]
fn joined_record_stores_reach_both_callbacks_and_the_unfolded_branch() {
    for swap in [false, true] {
        let mut c = cart();
        c.words(RESET, &[0x4A00, 0x661C]);
        for (at, known) in [(0x304, swap), (0x320, !swap)] {
            if known {
                c.words(at, &[0x223C, 0, 0x4800, 0x243C, 0, 0x4900]);
            } else {
                c.words(at, &[0x4E71; 6]);
            }
            c.words(at + 12, &[0x6000 | (0x340 - at - 14) as u16]);
        }
        c.words(
            0x340,
            &[
                0x4E71, 0x23C1, 0x00FF, 0x0A1E, 0x23C2, 0x00FF, 0x0A4C, 0x6010,
            ],
        );
        call_record(&mut c, 0x360);
        c.vector(30, 0x400);
        c.words(0x400, &[0x7200, 0x4EF9, 0, 0x500]);
        c.words(0x500, &[0x4A01, 0x660C]);
        c.words(0x504, &[0x4E75]);
        c.words(0x510, &[0x4E71, 0x4E71, 0x4E71, 0x4E72, 0x2700]);
        for at in [0x4800, 0x4900] {
            c.words(at, &[0x4E71; 18]);
            c.words(at + 36, &[0x1239, 0x00FF, 0, 0x4EF9, 0, 0x500]);
        }
        let r = run(&c);
        watcher_seeds(&r, &[(0x384, &[0x4800, 0x4900])]);
        assert!(found(&r, 0x504) && found(&r, 0x386));
        for at in [0x4800, 0x4900] {
            assert!((0..19).all(|i| found(&r, at + i * 2)));
            assert!(found(&r, at + 42));
        }
        assert!((0..4).all(|i| found(&r, 0x510 + i * 2)));
    }
}

#[test]
fn a_callee_fills_the_callers_array_with_ram_records_called_through() {
    let mut c = cart();
    c.words(RESET, &[0x23FC]).words(RESET + 2, &hl(0x4800));
    c.words(RESET + 6, &hl(0xFF_0A1E));
    c.words(RESET + 10, &[0x23FC])
        .words(RESET + 12, &hl(0x4900));
    c.words(RESET + 16, &hl(0xFF_0A4C));
    call_record(&mut c, RESET + 20);
    c.words(0x4800, &[0x4E75]).words(0x4900, &[0x4E75]);
    let r = run(&c);
    assert!(
        found(&r, 0x4800) && found(&r, 0x4900),
        "{:?}",
        r.m68k.indirect
    );
    assert!(found(&r, RESET + 58));
    watcher_seeds(&r, &[(0x338, &[0x4800, 0x4900])]);
}

#[test]
fn a_pool_object_passed_on_the_stack_is_called_through_its_field() {
    let mut c = cart();
    c.words(RESET, &[0x2079, 0x00FF, 0x0FBC, 0x217C])
        .words(RESET + 8, &hl(0x4B00));
    c.words(RESET + 12, &[0x001E, 0x23C8, 0x00FF, 0x015A]);
    c.words(RESET + 20, &[0x4E72, 0x2300, 0x60FA]);
    c.vector(30, 0x700).words(
        0x700,
        &[
            0x2F39, 0x00FF, 0x015A, 0x4EB9, 0x0000, 0x1D00, 0x588F, 0x4E73,
        ],
    );
    c.words(0x1D00, &[0x206F, 0x0004, 0x2068, 0x001E, 0x4E90, 0x4E75]);
    c.words(0x4B00, &[0x4E75]);
    let r = run(&c);
    assert!(found(&r, 0x4B00), "{:?}", r.m68k.indirect);
    watcher_seeds(&r, &[(0x1D08, &[0x4B00])]);
}

#[test]
fn a_callback_field_copied_by_longs_at_another_alignment() {
    copied_callback(false);
}

#[test]
fn a_callback_field_is_read_before_the_copy() {
    copied_callback(true);
}

fn copied_callback(reader_first: bool) {
    let mut c = cart();
    c.words(RESET, &[0x23FC]).words(RESET + 2, &hl(0xFF_0200));
    c.words(RESET + 6, &hl(0xFF_015A));
    c.words(RESET + 10, &[0x23F9])
        .words(RESET + 12, &hl(0x2900));
    c.words(RESET + 16, &hl(0xFF_021C));
    c.words(RESET + 20, &[0x23F9])
        .words(RESET + 22, &hl(0x2904));
    c.words(RESET + 26, &hl(0xFF_0220));
    c.words(RESET + 30, &[0x4E72, 0x2300, 0x60FA]);
    c.vector(30, 0x700).words(
        0x700,
        &[0x2079, 0x00FF, 0x015A, 0x2068, 0x001E, 0x4E90, 0x4E73],
    );
    if reader_first {
        c.vector(1, 0x700).vector(30, RESET);
    }
    c.raw(0x2900, &[0x12, 0x34, 0x00, 0x00, 0x4A, 0x00, 0x56, 0x78]);
    c.words(0x4A00, &[0x4E75]);
    let r = run(&c);
    assert!(found(&r, 0x4A00), "{:?}", r.m68k.indirect);
    watcher_seeds(&r, &[(0x70A, &[0x4A00])]);
}

#[test]
fn straddled_callback_words_wake_in_either_order() {
    let targets: Vec<u32> = (0..17).map(|i| 0x4A00 + i * 4).collect();
    for low_first in [false, true] {
        let mut c = cart();
        c.words(RESET, &[0x23FC, 0x00FF, 0x0200, 0x00FF, 0x015A]);
        let mut pc = RESET + 10;
        let mut words = vec![(0x021E, 0)];
        words.extend(targets.iter().map(|&t| (0x0220, t as u16)));
        if low_first {
            words.reverse();
        }
        for (addr, value) in words {
            c.words(pc, &[0x33FC, value, 0x00FF, addr]);
            pc += 8;
        }
        c.words(pc, &STOP_MASKED);
        c.vector(1, 0x700).vector(30, RESET).words(
            0x700,
            &[0x2079, 0x00FF, 0x015A, 0x2068, 0x001E, 0x4E90, 0x4E73],
        );
        for &target in &targets {
            c.words(target, &[0x4E75]);
        }
        watcher_seeds(&run(&c), &[(0x70A, &targets)]);
    }
}

#[test]
fn a_fill_loop_through_a_pointer_does_not_reach_the_callers_return_address() {
    let mut c = cart();
    c.words(RESET, &[0x4EB9, 0x0000, 0x1E00])
        .words(RESET + 6, &STOP_MASKED);
    c.words(
        0x1E00,
        &[
            0x4FEF, 0xFFD8, 0x486F, 0x0000, 0x4EB9, 0x0000, 0x1F00, 0x588F, 0x4FEF, 0x0028, 0x4E75,
        ],
    );
    c.words(
        0x1F00,
        &[
            0x206F, 0x0004, 0x3439, 0x00FF, 0x0000, 0x20C1, 0x20C1, 0x20C1, 0x20C1, 0x20C1, 0x20C1,
            0x20C1, 0x20C1, 0x51CA, 0xFFEE, 0x4E75,
        ],
    );
    let r = run(&c);
    assert!(found(&r, RESET + 6), "{:?}", r.m68k.unresolved);
    assert!(open_sites(&r).is_empty(), "{:?}", r.m68k.unresolved);
}

#[test]
fn paths_at_different_stack_depths_keep_their_own_returns() {
    let mut c = cart();
    c.words(RESET, &[0x4EB9, 0x0000, 0x2200])
        .words(RESET + 6, &STOP_MASKED);
    c.words(
        0x2200,
        &[
            0x4A39, 0x00FF, 0x0000, 0x6706, 0x4879, 0x0000, 0x2A00, 0x4E75,
        ],
    );
    c.words(0x2A00, &STOP_MASKED);
    let r = run(&c);
    assert!(found(&r, RESET + 6), "the plain return");
    assert!(found(&r, 0x2A00), "the pushed return");
    assert_eq!(open_sites(&r), [0x220E]);
    assert_eq!(r.m68k.indirect[&0x220E].targets, [0x2A00].into());
}

#[test]
fn step_limit_retries_the_caller_without_inventing_an_end_image() {
    let mut c = cart();
    c.words(RESET, &[0x4EB9, 0, 0x1000, 0x4E72, 0x2700]);
    c.words(
        0x1000,
        &[
            0x33FC, 0x0100, 0x00A1, 0x1100, 0x33FC, 0x0100, 0x00A1, 0x1200, 0x13FC, 0x0076, 0x00A0,
            0, 0x33FC, 0, 0x00A1, 0x1100, 0x4E71, 0x60FC,
        ],
    );
    let report = run(&c);
    assert!(
        report
            .runs
            .iter()
            .any(|r| r.entry == 0x1000 && r.result == "step-limit")
    );
    assert!(
        report
            .runs
            .iter()
            .any(|r| r.entry == RESET && !r.callers.is_empty()),
        "{:?}",
        report.runs
    );
    assert_eq!(report.images.len(), 1);
    assert_eq!(report.images[0].moment, Moment::BusRelease);
}

#[test]
fn joined_jump_preserves_a_known_arm_and_the_unknown_miss() {
    for swap in [false, true] {
        let mut c = cart();
        c.words(RESET, &[0x4a00, 0x660c]);
        for (base, known) in [(0x304, swap), (0x310, !swap)] {
            let mut arm = if known {
                vec![0x207c, 0, 0x400]
            } else {
                vec![0x4e71; 3]
            };
            arm.push(0x6000 | (0x320 - base - 8) as u16);
            c.words(base, &arm);
        }
        c.words(0x320, &[0x600e]).words(0x330, &[0x4ed0]);
        c.words(0x400, &[0x4e71; 43]).words(0x456, &STOP_MASKED);
        let r = run(&c);
        let count = (0..44).filter(|i| found(&r, 0x400 + 2 * i)).count();
        assert!(!r.m68k.truncated);
        assert_eq!(count, 44);
        assert_eq!(open_sites(&r), [0x330]);
        assert!(r.m68k.indirect[&0x330].unresolved());
        assert!(r.m68k.indirect[&0x330].proven.is_empty());
    }
}

fn analyze(rom: &[u8], config: Config) -> Report {
    relift_discover::engine::agenda::check_order(
        || discover(rom, config),
        |a, b| {
            assert_eq!(a.m68k.instructions, b.m68k.instructions);
            assert_eq!(a.m68k.unresolved, b.m68k.unresolved);
        },
    )
}

#[test]
fn a_proven_odd_word_access_records_the_address_error_edge() {
    let mut c = cart();
    let handler = 0x400;
    c.vector(3, handler).words(handler, &[0x60FE]);
    c.words(RESET, &[0x207C, 0x00A1, 1, 0x2010, 0x7042, 0x60FE]);
    let r = run(&c);
    let site = RESET + 6;
    assert!(matches!(r.m68k.stops.get(&site), Some(Stop::Fault(_))));
    assert!(!found(&r, site + 2));
    assert!(found(&r, handler));
    let edge = r.m68k.indirect.get(&site).expect("address error edge");
    assert_eq!(edge.kind, "exception");
    assert_eq!(edge.targets, [handler].into_iter().collect());
    assert!(!r.m68k.unresolved.contains_key(&site));
}

#[test]
fn a_branch_target_splits_the_fallthrough_block() {
    let mut c = cart();
    c.words(RESET, &[0x4A00, 0x6602, 0x4E71, 0x4E71, 0x4E72, 0x2700]);
    let code = run(&c).m68k;
    assert!(code.instructions.contains_key(&(RESET + 6)));
    assert!(code.blocks.contains(&(RESET + 4, RESET + 6)));
}
