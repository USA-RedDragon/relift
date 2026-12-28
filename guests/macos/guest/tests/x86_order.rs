//! An x86-64 image lifted with x86-TSO ordering: a store lowers to a
//! release store and a load to an acquire load; unordered, the C is the
//! plain lift's.

use std::sync::Mutex;

use relift_guest::{Module, Root, RootKind, Section, SectionKind};
use relift_macos::lift::{X64, lift_images};

const BASE: u64 = 0x1_0000_0000;

fn module() -> Module {
    let image = vec![0x89, 0x08, 0x8B, 0x10, 0xC3];
    Module {
        name: "t".into(),
        base: BASE,
        sections: vec![Section {
            addr: BASE,
            size: image.len() as u64,
            kind: SectionKind::Code,
        }],
        image,
        roots: vec![Root {
            addr: BASE,
            kind: RootKind::Entry,
            name: None,
        }],
        pads: Vec::new(),
        entry_regs: Default::default(),
    }
}

fn c_of(fe: &X64) -> String {
    let files = Mutex::new(Vec::new());
    let sink = |i: usize, f: relift_emit::File| files.lock().unwrap().push((i, f.name, f.text));
    let lifted = lift_images(fe, &[module()], [0; 32], &sink);
    assert!(lifted[0].unlifted.is_empty(), "{:?}", lifted[0].unlifted);
    let mut all = files.into_inner().unwrap();
    all.sort();
    all.into_iter().map(|(_, _, t)| t).collect()
}

#[test]
fn an_ordered_lift_stores_release_and_loads_acquire() {
    let on = c_of(&X64.ordered(true));
    assert!(on.contains("rl_stlr("), "{on}");
    assert!(on.contains("rl_ldapr("), "{on}");
    let off = c_of(&X64.ordered(false));
    assert!(
        !off.contains("rl_stlr(") && !off.contains("rl_ldapr("),
        "{off}"
    );
    assert_eq!(off, c_of(&X64));
}

#[test]
fn instruction_stamp_pads_the_tail_on_the_right() {
    use relift_macos::lift::Target;

    let m = module();
    assert_eq!(X64.raw(&m, BASE + 2), 0x8b10_c300_0000_0000);
    assert_eq!(X64.raw(&m, BASE - 1), 0);
}
