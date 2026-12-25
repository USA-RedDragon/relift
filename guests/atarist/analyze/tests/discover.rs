//! Each discovery pattern on a synthetic program built here.

use relift_atarist_analyze::synth::{hl, prg, volume};
use relift_atarist_analyze::{Config, Report, UnitKind, UnitReport, analyze};

const BASE: u32 = 0x1_0100;
const RTS: u16 = 0x4E75;
const SPIN: u16 = 0x60FE;
const RTE: u16 = 0x4E73;

fn run(file: &[u8]) -> Report {
    analyze(file, Config::default()).expect("the input analyses")
}

fn one(file: &[u8]) -> UnitReport {
    let mut r = run(file);
    assert_eq!(r.units.len(), 1);
    r.units.remove(0)
}

fn has(u: &UnitReport, off: u32) -> bool {
    u.instructions.contains_key(&(BASE + off))
}

fn call(u: &UnitReport, trap: u8, f: Option<u32>) -> Vec<u32> {
    u.os_calls
        .iter()
        .find(|c| c.trap == trap && c.function == f)
        .map(|c| c.sites.iter().map(|s| s - BASE).collect())
        .unwrap_or_default()
}

#[test]
fn calls_branches_and_dead_code() {
    let u = one(&prg(&[0x7001, 0x6104, 0x6004, 0x4E71, RTS, RTS], &[], &[]));
    for a in [0, 2, 4, 8, 0xA] {
        assert!(has(&u, a), "{a:#x}");
    }
    assert!(!has(&u, 6), "dead code after a branch is not code");
    let f: Vec<(u32, &str)> = u
        .functions
        .iter()
        .map(|f| (f.entry - BASE, f.how.as_str()))
        .collect();
    assert_eq!(f, [(0, "entry"), (8, "call")]);
    assert_eq!((u.covered, u.text_len), (10, 12));
    assert_eq!(
        u.blocks,
        [
            (BASE, BASE + 4),
            (BASE + 4, BASE + 6),
            (BASE + 8, BASE + 0xA),
            (BASE + 0xA, BASE + 0xC)
        ]
    );
    assert!(u.open.is_empty(), "{:?}", u.open);
}

#[test]
fn os_calls_are_recorded_by_number_and_are_not_code() {
    let u = one(&prg(
        &[
            0x3F3C, 0x004C, 0x4E41, 0x3F3C, 0x0002, 0x3F3C, 0x0002, 0x4E4D, 0x4FEF, 0x0004, 0x3F3C,
            0x0017, 0x4E4E, SPIN,
        ],
        &[],
        &[],
    ));
    assert_eq!(call(&u, 1, Some(0x4C)), [4]);
    assert_eq!(call(&u, 13, Some(2)), [0xE]);
    assert_eq!(call(&u, 14, Some(0x17)), [0x18]);
    assert!(u.open.is_empty(), "{:?}", u.open);
    assert!(has(&u, 0x1A), "the walk goes on after a system call");
}

#[test]
fn setexc_installs_a_handler_that_is_walked() {
    let mut w = vec![
        0x487A, 0x0012, 0x3F3C, 0x001C, 0x3F3C, 0x0005, 0x4E4D, 0x4FEF, 0x000A, SPIN,
    ];
    w.extend([RTE]);
    let u = one(&prg(&w, &[], &[]));
    assert_eq!(u.installs.len(), 1, "{:?}", u.installs);
    let i = &u.installs[0];
    assert_eq!(
        (i.site - BASE, i.slot, i.handler - BASE, i.via),
        (0xC, Some(0x70), 0x14, "setexc")
    );
    assert!(has(&u, 0x14));
    let h = u
        .functions
        .iter()
        .find(|f| f.entry == BASE + 0x14)
        .expect("a function");
    assert_eq!(h.how, "install:vbl");
}

#[test]
fn a_store_of_a_code_address_to_a_vector_slot_installs_it() {
    let mut w = vec![0x21FC];
    w.extend(hl(BASE + 0xE));
    w.extend([0x0070, SPIN, SPIN, SPIN, RTE]);
    let u = one(&prg(&w, &[], &[]));
    assert!(has(&u, 0xE));
    assert_eq!(u.installs[0].via, "store");
    assert_eq!(u.installs[0].slot, Some(0x70));
}

#[test]
fn relocated_pointers_that_land_in_text_are_roots() {
    let mut data = vec![0u8; 8];
    data[4..8].copy_from_slice(&0x10u32.to_be_bytes());
    let u = one(&prg(&[SPIN, 0, 0, 0, 0, 0, 0, 0, RTS], &data, &[0x12 + 4]));
    let _ = u;
    let text = [SPIN, 0, 0, 0, 0, 0, 0, 0, RTS, RTS];
    let u = one(&prg(&text, &data, &[text.len() as u32 * 2 + 4]));
    assert!(has(&u, 0x10) || has(&u, 0x10 - 2));
    assert!(
        u.functions.iter().any(|f| f.how == "pointer"),
        "{:?}",
        u.functions
    );
}

#[test]
fn a_jump_through_a_register_is_listed_open() {
    let u = one(&prg(&[0x4ED0, RTS], &[], &[]));
    assert_eq!(u.open.len(), 1, "{:?}", u.open);
    assert_eq!((u.open[0].pc - BASE, u.open[0].kind), (0, "jump"));
}

#[test]
fn raw_sector_reads_and_pexec_need_a_concrete_run() {
    let u = one(&prg(
        &[0x3F3C, 0x004B, 0x4E41, 0x3F3C, 0x0008, 0x4E4E, SPIN],
        &[],
        &[],
    ));
    let what: Vec<&str> = u.findings.iter().map(|f| f.what.as_str()).collect();
    assert_eq!(what.len(), 2, "{what:?}");
    assert!(what[0].contains("Pexec") && what[1].contains("Floprd"));
}

#[test]
fn a_volume_gives_its_boot_sector_and_auto_programs() {
    let auto = prg(&[0x7001, RTS], &[], &[]);
    let other = prg(&[RTS], &[], &[]);
    let raw = volume(
        Some(&[0x3F3C, 0x0008, 0x4E4E, SPIN]),
        &[("AUTO/START.PRG", &auto), ("OTHER.PRG", &other)],
    );
    let r = run(&raw);
    let names: Vec<(&str, UnitKind)> = r.units.iter().map(|u| (u.name.as_str(), u.kind)).collect();
    assert_eq!(
        names,
        [
            ("boot sector", UnitKind::Boot),
            ("AUTO/START.PRG", UnitKind::Program)
        ]
    );
    assert_eq!(r.units[0].findings.len(), 1, "{:?}", r.units[0].findings);
    assert_eq!(r.units[0].entry, 0x1_0000 + 0x1E);
    assert_eq!(r.units[1].covered, 4);
}

#[test]
fn a_volume_with_no_executable_boot_sector_gives_only_programs() {
    let auto = prg(&[RTS], &[], &[]);
    let r = run(&volume(None, &[("AUTO/A.PRG", &auto)]));
    assert_eq!(r.units.len(), 1);
}

#[test]
fn rom_inputs_are_refused() {
    let cart = relift_atarist_formats::synth::cartridge(&["A"]);
    assert!(analyze(&cart, Config::default()).is_err());
}
