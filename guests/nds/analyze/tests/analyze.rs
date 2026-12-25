//! Discovery on a synthetic cartridge whose ARM9 static binary calls into
//! an overlay.

use relift_nds_analyze::{Loc, Program, UnitId, UnitReport, UnresolvedKind};
use relift_nds_formats::checksum::sha256;
use relift_nds_formats::synth::{self, OverlaySpec, Spec, StaticSpec};
use relift_nds_formats::{Cpu, Rom};

const RAM: u32 = 0x0200_0000;
const ENTRY: u32 = RAM + 0x400;
const OVERLAY: u32 = 0x0210_0000;

const A_PUSH_R4_LR: u32 = 0xE92D_4010;
const A_POP_R4_PC: u32 = 0xE8BD_8010;
const A_MOV_R0_1: u32 = 0xE3A0_0001;
const A_BX_LR: u32 = 0xE12F_FF1E;
const A_MOV_R0_0: u32 = 0xE3A0_0000;
const A_BLX_R0: u32 = 0xE12F_FF30;

fn a_bl(at: u32, to: u32) -> u32 {
    0xEB00_0000 | (to.wrapping_sub(at + 8) >> 2 & 0x00FF_FFFF)
}

fn words(w: &[u32]) -> Vec<u8> {
    w.iter().flat_map(|w| w.to_le_bytes()).collect()
}

fn overlay() -> Vec<u8> {
    let mut d = vec![0; 0x300];
    d[..12].copy_from_slice(&words(&[A_PUSH_R4_LR, A_MOV_R0_1, A_POP_R4_PC]));
    d[0x40..0x4C].copy_from_slice(&words(&[A_PUSH_R4_LR, A_MOV_R0_1, A_POP_R4_PC]));
    d[0x100..0x104].copy_from_slice(&words(&[A_BX_LR]));
    d[0x200..0x204].copy_from_slice(&words(&[OVERLAY + 0x100]));
    d[0x208..0x20C].copy_from_slice(&words(&[ENTRY + 0x200]));
    d
}

fn cartridge() -> Vec<u8> {
    let arm9 = StaticSpec {
        entry: ENTRY,
        code_len: 0x1000,
        ..StaticSpec::default()
    };
    let mut rom = synth::rom(&Spec {
        arm9,
        overlays9: vec![OverlaySpec {
            id: 4,
            ram: OVERLAY,
            data: overlay(),
            bss: 0,
            compress: true,
            authenticated: false,
            static_init: (OVERLAY + 0x200, OVERLAY + 0x204),
        }],
        ..Spec::default()
    });
    let at = Rom::parse(&rom).expect("parses").header.arm9.rom_offset as usize + 0x400;
    let code = words(&[
        A_PUSH_R4_LR,
        a_bl(ENTRY + 4, OVERLAY),
        A_MOV_R0_1,
        A_POP_R4_PC,
    ]);
    rom[at..at + code.len()].copy_from_slice(&code);
    synth::fix_crcs(&mut rom);
    rom
}

fn unit(rs: &[UnitReport], id: UnitId) -> &UnitReport {
    rs.iter().find(|r| r.id == id).expect("unit analyzed")
}

fn found(r: &UnitReport, addr: u32) -> bool {
    r.report.instructions().contains_key(&Loc::rom(addr, false))
}

#[test]
fn one_job_runs_on_the_calling_thread() {
    let bytes = cartridge();
    let rom = Rom::parse(&bytes).expect("parses");
    let program = Program::read(&rom).expect("units read");
    let caller = std::thread::current().id();
    let progress = std::sync::Mutex::new(Vec::new());
    let reports = program.analyze(1, &|r| {
        assert_eq!(std::thread::current().id(), caller);
        progress.lock().expect("progress").push((r.id, r.runs));
    });
    let events = progress.into_inner().expect("progress");
    assert_eq!(reports.len(), program.units.len());
    assert_eq!(events.len(), reports.iter().map(|r| r.runs).sum::<usize>());
    for (r, u) in reports.iter().zip(&program.units) {
        assert_eq!(r.id, u.id);
        for run in 1..=r.runs {
            assert!(events.contains(&(r.id, run)));
        }
    }
    assert!(found(
        unit(&reports, UnitId::Overlay(Cpu::Arm9, 4)),
        OVERLAY
    ));
}

#[test]
fn a_call_into_an_overlay_seeds_its_run() {
    let bytes = cartridge();
    let rom = Rom::parse(&bytes).expect("parses");
    let program = Program::read(&rom).expect("units read");
    let ids: Vec<UnitId> = program.units.iter().map(|u| u.id).collect();
    assert_eq!(
        ids,
        [
            UnitId::Static(Cpu::Arm9),
            UnitId::Static(Cpu::Arm7),
            UnitId::Overlay(Cpu::Arm9, 4)
        ]
    );
    let rs = program.analyze(2, &|_| {});
    let st = unit(&rs, UnitId::Static(Cpu::Arm9));
    assert!(st.report.outside.contains(&Loc::rom(OVERLAY, false)));
    assert!(found(st, ENTRY + 8), "a call into an overlay returns");
    let ov = unit(&rs, UnitId::Overlay(Cpu::Arm9, 4));
    assert_eq!(ov.sha256, Some(sha256(&overlay())));
    assert!(found(ov, OVERLAY + 0x100), "the static initializer");
    assert!(found(ov, OVERLAY), "the call from the static binary");
    assert!(ov.runs <= 2);
    assert!(ov.seeds.contains(&Loc::rom(OVERLAY, false)));
}

#[test]
fn the_irq_slot_is_at_the_end_of_the_data_tcm() {
    let bytes = cartridge();
    let rom = Rom::parse(&bytes).expect("parses");
    let program = Program::read(&rom).expect("units read");
    let irq: Vec<(Cpu, u32)> = program
        .processors
        .iter()
        .map(|p| (p.cpu, p.irq_vector))
        .collect();
    assert_eq!(irq, [(Cpu::Arm9, 0x027E_3FFC), (Cpu::Arm7, 0x0380_FFFC)]);
    let arm9 = &program.processors[0];
    assert!(
        arm9.segments.iter().any(|(b, _)| *b == 0x01FF_8000),
        "the ITCM block is code"
    );
    assert!(
        !arm9.segments.iter().any(|(b, _)| *b == 0x027E_0000),
        "the data TCM block is not"
    );
}

#[test]
fn a_null_function_pointer_leads_to_no_arm9_ram() {
    let mut bytes = cartridge();
    let at = Rom::parse(&bytes).expect("parses").header.arm9.rom_offset as usize + 0x400;
    let code = words(&[A_PUSH_R4_LR, A_MOV_R0_0, A_BLX_R0, A_MOV_R0_1, A_POP_R4_PC]);
    bytes[at..at + code.len()].copy_from_slice(&code);
    synth::fix_crcs(&mut bytes);
    let rom = Rom::parse(&bytes).expect("parses");
    let rs = Program::read(&rom).expect("units read").analyze(1, &|_| {});
    let st = unit(&rs, UnitId::Static(Cpu::Arm9));
    assert!(!st.report.outside.contains(&Loc::rom(0, false)));
    assert!(
        st.report.unresolved.iter().any(|u| {
            u.at == Loc::rom(ENTRY + 8, false) && u.kind == UnresolvedKind::OutsideCode
        })
    );
    assert!(found(st, ENTRY + 0xC), "the call may return");
}

#[test]
fn an_overlay_function_another_unit_holds_as_a_word_is_found() {
    let plain = Program::read(&Rom::parse(&cartridge()).expect("parses"))
        .expect("units read")
        .analyze(1, &|_| {});
    assert!(!found(
        unit(&plain, UnitId::Overlay(Cpu::Arm9, 4)),
        OVERLAY + 0x44
    ));
    let mut bytes = cartridge();
    let at = Rom::parse(&bytes).expect("parses").header.arm9.rom_offset as usize + 0x600;
    bytes[at..at + 4].copy_from_slice(&words(&[OVERLAY + 0x40]));
    synth::fix_crcs(&mut bytes);
    let rom = Rom::parse(&bytes).expect("parses");
    let rs = Program::read(&rom).expect("units read").analyze(1, &|_| {});
    let ov = unit(&rs, UnitId::Overlay(Cpu::Arm9, 4));
    assert!(ov.seeds.contains(&Loc::rom(OVERLAY + 0x40, false)));
    assert!(
        found(ov, OVERLAY + 0x44),
        "a callback in the static binary's data"
    );
}

#[test]
fn a_static_function_an_overlay_holds_as_a_word_is_found() {
    let mut bytes = cartridge();
    let at = Rom::parse(&bytes).expect("parses").header.arm9.rom_offset as usize + 0x600;
    bytes[at..at + 12].copy_from_slice(&words(&[A_PUSH_R4_LR, A_MOV_R0_1, A_POP_R4_PC]));
    synth::fix_crcs(&mut bytes);
    let rom = Rom::parse(&bytes).expect("parses");
    let rs = Program::read(&rom).expect("units read").analyze(1, &|_| {});
    let st = unit(&rs, UnitId::Static(Cpu::Arm9));
    assert!(found(st, ENTRY + 0x204), "a callback in an overlay's data");
}

fn overlay_spec(id: u32, data: Vec<u8>) -> OverlaySpec {
    OverlaySpec {
        id,
        ram: OVERLAY,
        data,
        bss: 0,
        compress: false,
        authenticated: false,
        static_init: (OVERLAY + 0x200, OVERLAY + 0x204),
    }
}

/// A cartridge whose static binary calls `OVERLAY` and whose overlays
/// all load there.
fn shared_cartridge(overlays: Vec<OverlaySpec>) -> Vec<u8> {
    let mut rom = synth::rom(&Spec {
        arm9: StaticSpec {
            entry: ENTRY,
            code_len: 0x1000,
            ..StaticSpec::default()
        },
        overlays9: overlays,
        ..Spec::default()
    });
    let at = Rom::parse(&rom).expect("parses").header.arm9.rom_offset as usize + 0x400;
    let code = words(&[
        A_PUSH_R4_LR,
        a_bl(ENTRY + 4, OVERLAY),
        A_MOV_R0_1,
        A_POP_R4_PC,
    ]);
    rom[at..at + code.len()].copy_from_slice(&code);
    synth::fix_crcs(&mut rom);
    rom
}

/// An overlay with a static initializer at `+0x100` and, at `extra`, a
/// function only this overlay holds.
fn swapped(extra: u32) -> Vec<u8> {
    let mut d = vec![0; 0x300];
    d[..12].copy_from_slice(&words(&[A_PUSH_R4_LR, A_MOV_R0_1, A_POP_R4_PC]));
    d[0x100..0x104].copy_from_slice(&words(&[A_BX_LR]));
    d[0x200..0x204].copy_from_slice(&words(&[OVERLAY + 0x100]));
    d[extra as usize..extra as usize + 12].copy_from_slice(&words(&[
        A_PUSH_R4_LR,
        A_MOV_R0_0,
        A_POP_R4_PC,
    ]));
    // The entry reaches it by a call, so each overlay finds its own.
    d[..16].copy_from_slice(&words(&[
        A_PUSH_R4_LR,
        a_bl(OVERLAY + 4, OVERLAY + extra),
        A_MOV_R0_1,
        A_POP_R4_PC,
    ]));
    d
}

#[test]
fn overlays_that_share_an_address_are_units_of_their_own() {
    let (a, b) = (swapped(0x80), swapped(0xC0));
    let bytes = shared_cartridge(vec![overlay_spec(2, a.clone()), overlay_spec(9, b.clone())]);
    let rom = Rom::parse(&bytes).expect("parses");
    let program = Program::read(&rom).expect("units read");
    let ov: Vec<_> = program
        .units
        .iter()
        .filter(|u| matches!(u.id, UnitId::Overlay(..)))
        .collect();
    assert_eq!(ov.len(), 2);
    assert!(ov.iter().all(|u| u.base == OVERLAY));
    assert_eq!(ov[0].sha256, Some(sha256(&a)));
    assert_eq!(ov[1].sha256, Some(sha256(&b)));
    let rs = program.analyze(2, &|_| {});
    let (x, y) = (
        unit(&rs, UnitId::Overlay(Cpu::Arm9, 2)),
        unit(&rs, UnitId::Overlay(Cpu::Arm9, 9)),
    );
    assert!(found(x, OVERLAY + 0x80) && !found(x, OVERLAY + 0xC0));
    assert!(found(y, OVERLAY + 0xC0) && !found(y, OVERLAY + 0x80));
    assert!(found(x, OVERLAY + 0x100) && found(y, OVERLAY + 0x100));
    assert!(x.seeds.contains(&Loc::rom(OVERLAY, false)));
    assert!(y.seeds.contains(&Loc::rom(OVERLAY, false)));
}

/// `F` ends in a conditional `BX LR` and so returns to its caller on one
/// path and goes on to its own code, with a call of its own, on the other.
/// The word it tests is negative in the image, so a run of `F` from the
/// call takes the second path and meets the nested call's `BX LR`, which
/// returns into `F`. That is no computed return of `F`: the code after the
/// call to `F` is found.
fn conditional_return() -> Vec<u8> {
    const A_MOV_R1_8: u32 = 0xE3A0_1008;
    const A_CMP_R0_17: u32 = 0xE350_0011;
    const A_BNE_PLUS_3: u32 = 0x1A00_0003;
    const A_B_PLUS_1: u32 = 0xEA00_0001;
    let mut d = vec![0; 0x300];
    // F at +0x80, the shape of an SDK debug-print guard: push {lr};
    // sub sp,sp,#4; ldr r3,[literal]; ldr r2,[r3]; cmp r2,#0; then, on GE:
    // add sp,sp,#4; mov r0,#0; pop {lr}; bx lr. Otherwise it stores,
    // calls N and returns 1.
    let f = [
        0xE92D_4000,
        0xE24D_D004,
        0xE59F_3038,
        0xE593_2000,
        0xE352_0000,
        0xA28D_D004,
        0xA3A0_0000,
        0xA8BD_4000,
        0xA12F_FF1E,
        0xE59F_2020,
        0xE583_0000,
        0xE1A0_0001,
        0xE1C2_10B0,
        a_bl(OVERLAY + 0xB4, OVERLAY + 0x40),
        A_MOV_R0_1,
        0xE28D_D004,
        0xE8BD_4000,
        A_BX_LR,
    ];
    d[0x80..0x80 + 4 * f.len()].copy_from_slice(&words(&f));
    d[0xC8..0xD0].copy_from_slice(&words(&[OVERLAY + 0x1F0, OVERLAY + 0x1F8]));
    // N at +0x40, below F, which is below the call.
    d[0x40..0x4C].copy_from_slice(&words(&[0xE92D_4000, 0xE3A0_0000, 0xE8BD_8000]));
    // The word F tests: negative.
    d[0x1F0..0x1F4].copy_from_slice(&words(&[0xFFFF_FFFF]));
    // G at +0x100: cmp r0,#17; bne L; mov r0,#0x37; mov r1,#8; bl F; b M;
    // L: mov r5,#0x55; M: mov r6,#0x66; bx lr.
    let g = [
        A_CMP_R0_17,
        A_BNE_PLUS_3,
        0xE3A0_0037,
        A_MOV_R1_8,
        a_bl(OVERLAY + 0x110, OVERLAY + 0x80),
        A_B_PLUS_1,
        0xE3A0_5055,
        0xE3A0_6066,
        A_BX_LR,
    ];
    d[0x100..0x100 + 4 * g.len()].copy_from_slice(&words(&g));
    // The entry jumps to G.
    d[..4].copy_from_slice(&words(&[0xEA00_0000 | (0x100 - 8) >> 2]));
    d[0x200..0x204].copy_from_slice(&words(&[OVERLAY]));
    d
}

#[test]
fn a_callee_that_returns_conditionally_leaves_the_code_after_it_found() {
    let bytes = shared_cartridge(vec![overlay_spec(3, conditional_return())]);
    let rom = Rom::parse(&bytes).expect("parses");
    let rs = Program::read(&rom).expect("units read").analyze(1, &|_| {});
    let ov = unit(&rs, UnitId::Overlay(Cpu::Arm9, 3));
    assert!(found(ov, OVERLAY + 0x114), "the instruction after the call");
    assert!(found(ov, OVERLAY + 0x11C), "where both paths meet");
}

#[test]
fn an_empty_callback_an_overlay_holds_as_a_word_is_found() {
    // The overlay's word at +0x208 names an empty callback in the static
    // binary.
    let mut spec_overlay = overlay();
    spec_overlay[0x208..0x20C].copy_from_slice(&words(&[ENTRY + 0x300]));
    let mut rom = synth::rom(&Spec {
        arm9: StaticSpec {
            entry: ENTRY,
            code_len: 0x1000,
            ..StaticSpec::default()
        },
        overlays9: vec![OverlaySpec {
            id: 4,
            ram: OVERLAY,
            data: spec_overlay,
            bss: 0,
            compress: false,
            authenticated: false,
            static_init: (OVERLAY + 0x200, OVERLAY + 0x204),
        }],
        ..Spec::default()
    });
    let base = Rom::parse(&rom).expect("parses").header.arm9.rom_offset as usize;
    rom[base + 0x700..base + 0x704].copy_from_slice(&words(&[A_BX_LR]));
    synth::fix_crcs(&mut rom);
    let rs = Program::read(&Rom::parse(&rom).expect("parses"))
        .expect("units read")
        .analyze(1, &|_| {});
    assert!(found(unit(&rs, UnitId::Static(Cpu::Arm9)), ENTRY + 0x300));
}

#[test]
fn a_stored_leaf_can_follow_a_verified_arm_literal_pool() {
    let mut code = overlay();
    let mut table = overlay();
    let mut expected = Vec::new();
    for (i, (load, end, seed)) in [
        (0xE59F_1004, A_POP_R4_PC, true),  // LDR r1,[pc,#4]
        (0xE59F_1000, A_POP_R4_PC, false), // both loads name the first word
        (0xE5DF_1004, A_POP_R4_PC, false), // LDRB does not cover a word
        (0xE58F_1004, A_POP_R4_PC, false), // STR is not a load
        (0xE59F_1004, A_MOV_R0_0, false),  // no return before the pool
    ]
    .into_iter()
    .enumerate()
    {
        let off = 0x20 * i;
        let leaf = OVERLAY + off as u32 + 0x18;
        code[off..off + 0x20].copy_from_slice(&words(&[
            A_PUSH_R4_LR,
            0xE59F_0004, // LDR r0,[pc,#4] reads +0x10
            load,
            end,
            RAM + 0x800,
            RAM + 0x804,
            A_MOV_R0_1,
            A_BX_LR,
        ]));
        table[0x210 + 4 * i..0x214 + 4 * i].copy_from_slice(&leaf.to_le_bytes());
        expected.push((leaf, seed));
    }
    // Multiple exits may share a pool. Even an instruction-shaped literal
    // isn't a leaf, nor is an unrelated data word after a shorter pool.
    code[0xA0..0xC0].copy_from_slice(&words(&[
        0xE59F_0008,
        0xE59F_1008,
        A_BX_LR,
        A_BX_LR,
        RAM + 0x800,
        A_MOV_R0_1,
        A_MOV_R0_0,
        A_BX_LR,
    ]));
    code[0xC0..0xD0].copy_from_slice(&words(&[0xE59F_0000, A_BX_LR, RAM, RAM + 4]));
    table[0x230..0x23C].copy_from_slice(&words(&[OVERLAY + 0xB4, OVERLAY + 0xB8, OVERLAY + 0xCC]));
    expected.extend([
        (OVERLAY + 0xB4, false),
        (OVERLAY + 0xB8, true),
        (OVERLAY + 0xCC, false),
    ]);
    let bytes = shared_cartridge(vec![overlay_spec(5, code), overlay_spec(6, table)]);
    let rs = Program::read(&Rom::parse(&bytes).expect("parses"))
        .expect("units read")
        .analyze(1, &|_| {});
    let ov = unit(&rs, UnitId::Overlay(Cpu::Arm9, 5));
    for (leaf, seed) in expected {
        assert_eq!(ov.seeds.contains(&Loc::rom(leaf, false)), seed, "{leaf:#x}");
        if seed {
            assert!(found(ov, leaf + 4));
        }
    }
}

#[test]
fn a_leaf_function_after_a_return_that_a_table_names_is_found() {
    // An overlay holds BX LR; MOV R0,#1; BX LR at +0x300, and a table in
    // the static binary names the second: no frame opens at it, and the
    // overlay's own words say nothing of it.
    let mut ov = overlay();
    ov.resize(0x400, 0);
    ov[0x300..0x30C].copy_from_slice(&words(&[A_BX_LR, A_MOV_R0_1, A_BX_LR]));
    let mut bytes = shared_cartridge(vec![overlay_spec(5, ov)]);
    let at = Rom::parse(&bytes).expect("parses").header.arm9.rom_offset as usize;
    bytes[at + 0xD00..at + 0xD04].copy_from_slice(&words(&[OVERLAY + 0x304]));
    synth::fix_crcs(&mut bytes);
    let rs = Program::read(&Rom::parse(&bytes).expect("parses"))
        .expect("units read")
        .analyze(1, &|_| {});
    assert!(found(
        unit(&rs, UnitId::Overlay(Cpu::Arm9, 5)),
        OVERLAY + 0x304
    ));
}

fn dsi_cartridge() -> Vec<u8> {
    let mut code = Vec::new();
    code.extend(words(&[A_PUSH_R4_LR, A_MOV_R0_1, A_POP_R4_PC]));
    code.resize(0x100, 0);
    synth::rom(&Spec {
        arm9: StaticSpec {
            entry: ENTRY,
            code_len: 0x1000,
            ..StaticSpec::default()
        },
        dsi: Some(synth::DsiSpec {
            arm9i: code,
            arm9i_ram: 0x0240_0000,
            arm7i: Vec::new(),
            ..synth::DsiSpec::default()
        }),
        ..Spec::default()
    })
}

#[test]
fn the_dsi_binaries_are_units_only_when_asked_for() {
    let rom = dsi_cartridge();
    let parsed = Rom::parse(&rom).expect("parses");
    let ds = Program::read(&parsed).expect("reads");
    assert!(ds.units.iter().all(|u| !matches!(u.id, UnitId::Twl(_))));
    let dsi = Program::read_for(&parsed, true).expect("reads");
    let twl: Vec<_> = dsi
        .units
        .iter()
        .filter(|u| matches!(u.id, UnitId::Twl(_)))
        .collect();
    assert_eq!(twl.len(), 1);
    assert_eq!(twl[0].id, UnitId::Twl(Cpu::Arm9));
    assert_eq!(twl[0].id.name(), "arm9i");
    assert_eq!(twl[0].base, 0x0240_0000);
    assert_eq!(twl[0].bytes.len(), 0x100);
}

#[test]
fn a_call_into_a_dsi_binary_is_found_as_its_own_unit() {
    let mut rom = dsi_cartridge();
    let at = Rom::parse(&rom).expect("parses").header.arm9.rom_offset as usize + 0x400;
    let code = words(&[A_PUSH_R4_LR, a_bl(ENTRY + 4, 0x0240_0000), A_POP_R4_PC]);
    rom[at..at + code.len()].copy_from_slice(&code);
    synth::fix_crcs(&mut rom);
    let parsed = Rom::parse(&rom).expect("parses");
    let units = Program::read_for(&parsed, true).expect("reads");
    let reports = units.analyze(1, &|_| {});
    let twl = reports
        .iter()
        .find(|r| r.id == UnitId::Twl(Cpu::Arm9))
        .expect("report");
    assert!(
        twl.report
            .functions
            .contains_key(&Loc::rom(0x0240_0000, false)),
        "{:?}",
        twl.report.functions.keys().collect::<Vec<_>>()
    );
}
