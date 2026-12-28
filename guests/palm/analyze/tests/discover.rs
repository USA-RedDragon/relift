use std::collections::BTreeSet;

use relift_palm_analyze::report::fourcc;
use relift_palm_analyze::synth::{self, SWITCH_AT};
use relift_palm_analyze::{Bank, Config, Origin, Report, analyze as discover, traps};
use relift_palm_formats::FourCc;
use relift_palm_formats::app::{ARMC_UPPER, CODE};

fn bank(kind: FourCc, id: u16) -> Bank {
    Bank { kind, id }
}

fn origins(r: &Report, b: Bank, off: u32) -> BTreeSet<Origin> {
    r.functions
        .get(&(b, off))
        .map(|f| f.origins.clone())
        .unwrap_or_default()
}

#[test]
fn app_patterns() {
    let r = analyze(&synth::patterns(), Config::default()).unwrap();
    let c1 = bank(CODE, 1);
    let c2 = bank(CODE, 2);
    assert_eq!(
        r.entries(c1),
        BTreeSet::from([0, 0x0E, 0x28, SWITCH_AT]),
        "{:#?}",
        r.functions
    );
    assert_eq!(r.entries(c2), BTreeSet::from([0, 4]));
    assert!(origins(&r, c1, 0).contains(&Origin::Start));
    assert!(origins(&r, c1, 0).contains(&Origin::JumpTable(0)));
    assert!(origins(&r, c2, 0).contains(&Origin::JumpTable(1)));
    assert!(origins(&r, c2, 0).contains(&Origin::Call));
    assert!(origins(&r, c2, 4).contains(&Origin::JumpTable(2)));
    assert!(origins(&r, c1, 0x28).contains(&Origin::Callback(traps::FRM_SET_EVENT_HANDLER)));
    let sw: BTreeSet<u32> = r
        .instructions
        .keys()
        .filter(|(b, o)| *b == c1 && *o >= SWITCH_AT)
        .map(|(_, o)| o - SWITCH_AT)
        .collect();
    assert_eq!(
        sw,
        BTreeSet::from([0, 4, 6, 8, 12, 22, 24, 26, 28, 30, 32, 34, 36])
    );
    assert_eq!(
        r.trap_words(),
        BTreeSet::from([traps::FRM_SET_EVENT_HANDLER, 0xA11D])
    );
    let un: Vec<(u32, &str)> = r
        .unresolved
        .iter()
        .map(|u| (u.offset, u.shape.as_str()))
        .collect();
    assert_eq!(un.len(), 1, "{un:?}");
    assert_eq!(un[0].0, 0x24);
    assert!(un[0].1.contains("not known"));
    assert_eq!(r.data0_xref_bytes, 8);
    assert!(!r.instructions.contains_key(&(c2, 8)));
}

#[test]
fn library_dispatch() {
    let r = analyze(&synth::library(), Config::default()).unwrap();
    let c1 = bank(CODE, 1);
    assert_eq!(
        r.entries(c1),
        BTreeSet::from([0, 0x1A, 0x1E, 0x22, 0x26]),
        "{:#?} {:#?}",
        r.functions,
        r.unresolved
    );
    for (i, off) in [0x1A, 0x1E, 0x22, 0x26].into_iter().enumerate() {
        assert!(origins(&r, c1, off).contains(&Origin::Dispatch(i as u16)));
    }
    for off in [0x2A, 0x2C, 0x2E, 0x30] {
        assert!(r.instructions.contains_key(&(c1, off)), "{off:#x}");
    }
    assert!(r.unresolved.is_empty(), "{:#?}", r.unresolved);
}

#[test]
fn arm_pnolet() {
    let r = analyze(&synth::arm_app(), Config::default()).unwrap();
    let a = bank(ARMC_UPPER, 1);
    assert_eq!(fourcc(a.kind), "ARMC");
    assert_eq!(
        r.entries(a),
        BTreeSet::from([0, 0x20, 0x28]),
        "{:#?}",
        r.functions
    );
    assert!(origins(&r, a, 0).contains(&Origin::ArmEntry));
    assert!(r.functions[&(a, 0x28)].thumb);
    assert!(!r.functions[&(a, 0x20)].thumb);
    assert!(r.trap_words().contains(&traps::PCE_NATIVE_CALL));
    let arm_un: Vec<_> = r.unresolved.iter().filter(|u| u.bank == a).collect();
    assert_eq!(arm_un.len(), 1, "{:#?}", r.unresolved);
    assert_eq!(arm_un[0].offset, 0x10);
}

#[test]
fn arm_v4t_profile() {
    let r = analyze(
        &synth::arm_app(),
        Config {
            arm: relift_cpu_arm32_analyze::Profile::V4t,
        },
    )
    .unwrap();
    let a = bank(ARMC_UPPER, 1);
    assert!(r.entries(a).contains(&0x20));
    assert!(!r.entries(a).contains(&0x28));
}

#[test]
fn trap_names() {
    assert_eq!(
        traps::name(traps::FRM_SET_EVENT_HANDLER),
        Some("FrmSetEventHandler")
    );
    assert_eq!(traps::group(traps::PCE_NATIVE_CALL), Some("Pce"));
    assert_eq!(traps::name(traps::SYS_RESET), Some("SysReset"));
    assert!(traps::count() > 1100);
    for c in traps::CALLBACKS {
        assert!(traps::name(c.trap).is_some(), "{:04X}", c.trap);
    }
}

#[test]
fn summary_and_json() {
    let r = analyze(&synth::patterns(), Config::default()).unwrap();
    let s = r.summary();
    assert!(s.starts_with("functions 6 "), "{s}");
    let j = r.to_json();
    assert_eq!(j["functions"].as_array().unwrap().len(), 6);
    assert_eq!(j["unresolved"].as_array().unwrap().len(), 1);
    assert!(
        j["traps"]
            .as_array()
            .unwrap()
            .iter()
            .any(|t| t["name"] == "FrmSetEventHandler")
    );
}

#[test]
fn changing_counter_loop_converges() {
    let code = synth::words(&[0x7000, 0x5280, 0x60FC]);
    let db =
        relift_palm_formats::synth::resources("Loop", b"appl", b"rlPa", &[(&CODE.0, 1, &code)]);
    let r = analyze(&db, Config::default()).unwrap();
    assert_eq!(r.bytes(), 6);
    assert!(r.unresolved.is_empty(), "{:?}", r.unresolved);
}

#[test]
fn both_paths_to_dispatch_store() {
    let code = synth::words(&[
        0x206F, 6, 0x6606, 0x43FA, 12, 0x6004, 0x43FA, 12, 0x2089, 0x4E75, 0, 4, 0x4E75, 0, 4,
        0x4E75,
    ]);
    let db =
        relift_palm_formats::synth::resources("Tables", b"libr", b"rlPa", &[(&CODE.0, 1, &code)]);
    let r = analyze(&db, Config::default()).unwrap();
    assert_eq!(r.entries(bank(CODE, 1)), BTreeSet::from([0, 24, 30]));
}

#[test]
fn both_paths_to_indirect_call() {
    for (left, right) in [(18, 20), (20, 18)] {
        let code = synth::words(&[
            0x6606,
            0x41FA,
            left - 4,
            0x6004,
            0x41FA,
            right - 10,
            0x4E90,
            0x4E75,
            0x4E71,
            0x4E75,
            0x4E75,
        ]);
        let db =
            relift_palm_formats::synth::resources("Join", b"appl", b"rlPa", &[(&CODE.0, 1, &code)]);
        let r = analyze(&db, Config::default()).unwrap();
        assert_eq!(r.entries(bank(CODE, 1)), BTreeSet::from([0, 18, 20]));
        assert!(r.unresolved.is_empty(), "{:?}", r.unresolved);
    }
}

fn analyze(
    rom: &relift_palm_formats::Database,
    config: Config,
) -> Result<Report, relift_palm_analyze::Error> {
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
