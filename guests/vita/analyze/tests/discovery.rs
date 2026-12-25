//! Discovery on synthetic Vita modules assembled at test time: every
//! function of each fixture is found in its state, the import stubs are
//! bound by NID and never lifted, and every jump table resolves.

mod common;

use std::collections::BTreeSet;

use relift_vita_analyze::{BASE, Loc, Module};

const LIB_A: u32 = 0x1000_00A1;
const LIB_B: u32 = 0x1000_00B2;
const FN_A: u32 = 0x2000_0001;
const FN_B: u32 = 0x2000_0002;
const FN_C: u32 = 0x2000_0003;
const EXPORTED: u32 = 0x3000_0001;

fn loc(v: u32) -> Loc {
    Loc::rom(v & !1, v & 1 != 0)
}

fn thumb(bin: &std::path::Path) -> common::Built {
    common::build(
        bin,
        "thumb",
        common::THUMB,
        &[(EXPORTED, "exported_fn")],
        &[
            ("SceFixtureA", LIB_A, &[(FN_A, "stub_a")]),
            ("SceFixtureB", LIB_B, &[(FN_B, "stub_b")]),
        ],
    )
}

fn arm(bin: &std::path::Path) -> common::Built {
    common::build(
        bin,
        "arm",
        common::ARM,
        &[],
        &[("SceFixtureA", LIB_A, &[(FN_C, "stub_c")])],
    )
}

fn found(m: &Module) -> BTreeSet<Loc> {
    m.analyze().report.functions.keys().copied().collect()
}

#[test]
fn the_thumb_module_maps_at_the_user_base_with_its_roots_and_stubs() {
    let Some(bin) = common::toolchain() else {
        eprintln!("devkitARM not found: skipped");
        return;
    };
    let b = thumb(&bin);
    let m = Module::from_elf(&b.elf).expect("reads");
    assert_eq!(m.segments[0].base, BASE);
    assert!(m.segments[0].exec && !m.segments[1].exec);
    assert_eq!(m.segments[1].base % 0x1000, 0);
    let roots: BTreeSet<Loc> = [
        b.sym("module_start"),
        b.sym("module_stop"),
        b.sym("exported_fn"),
    ]
    .into_iter()
    .map(loc)
    .collect();
    assert_eq!(m.roots, roots);
    assert!(m.relocated.contains(&loc(b.sym("ptr_target"))));
    assert!(m.relocated.contains(&loc(b.sym("arm_func"))));
    let stubs: Vec<(u32, u32, u32)> = m
        .stubs
        .values()
        .map(|s| (s.addr, s.library_nid, s.nid))
        .collect();
    assert_eq!(
        stubs,
        [
            (b.sym("stub_a"), LIB_A, FN_A),
            (b.sym("stub_b"), LIB_B, FN_B)
        ]
    );
}

#[test]
fn discovery_finds_every_thumb_function_and_its_state() {
    let Some(bin) = common::toolchain() else {
        eprintln!("devkitARM not found: skipped");
        return;
    };
    let b = thumb(&bin);
    let m = Module::from_elf(&b.elf).expect("reads");
    let a = m.analyze();
    let want: BTreeSet<Loc> = [
        "module_start",
        "switcher",
        "switch_h",
        "it_func",
        "neon_func",
        "ptr_target",
        "exported_fn",
        "module_stop",
        "arm_func",
        "thumb_from_arm",
    ]
    .into_iter()
    .map(|s| loc(b.sym(s)))
    .collect();
    let got: BTreeSet<Loc> = a.report.functions.keys().copied().collect();
    let sh = a
        .report
        .functions
        .get(&loc(b.sym("switch_h")))
        .map(|f| f.instructions.clone());
    assert_eq!(got, want, "unresolved: {:?}", a.unresolved());
    assert!(
        a.unresolved().is_empty(),
        "{:?} switch_h: {sh:x?}",
        a.unresolved()
    );
    assert!(!loc(b.sym("arm_func")).thumb);
    assert!(a.unresolved().is_empty(), "{:?}", a.unresolved());
    for s in ["stub_a", "stub_b"] {
        let at = b.sym(s);
        assert!(
            a.report.instructions().keys().all(|l| l.addr != at),
            "{s} was walked as code"
        );
    }
    let tables: Vec<(u32, usize)> = a
        .report
        .functions
        .values()
        .flat_map(|f| f.tables.iter().map(|t| (t.site.addr, t.targets.len())))
        .collect();
    let tbb = (b.sym("switcher") & !1) + 4;
    let tbh = (b.sym("switch_h") & !1) + 6;
    assert!(tables.contains(&(tbb, 4)), "{tables:x?}");
    assert!(tables.contains(&(tbh, 3)), "{tables:x?}");
    let it = &a.report.functions[&loc(b.sym("it_func"))];
    assert_eq!(it.instructions.len(), 8);
    let wide = it.instructions.values().filter(|n| **n == 4).count();
    assert_eq!(wide, 1);
}

#[test]
fn discovery_finds_every_arm_function_and_the_ldr_pc_table() {
    let Some(bin) = common::toolchain() else {
        eprintln!("devkitARM not found: skipped");
        return;
    };
    let b = arm(&bin);
    let m = Module::from_elf(&b.elf).expect("reads");
    let a = m.analyze();
    let want: BTreeSet<Loc> = [
        "module_start",
        "dispatch",
        "by_address",
        "vfp_func",
        "module_stop",
    ]
    .into_iter()
    .map(|s| loc(b.sym(s)))
    .collect();
    assert_eq!(found(&m), want, "unresolved: {:?}", a.unresolved());
    assert!(a.unresolved().is_empty(), "{:?}", a.unresolved());
    let d = &a.report.functions[&loc(b.sym("dispatch"))];
    assert_eq!(d.tables.len(), 1);
    assert_eq!(d.tables[0].targets.len(), 3);
}
