mod common;

use relift_xbox::{Program, discover, lift, lift_ordered};

fn program() -> Program {
    let mut s = common::spec();
    let t = &mut s.sections[0].data;
    t[0..6].copy_from_slice(&[0xFF, 0x15, 0x00, 0x20, 0x01, 0x00]);
    t[6..11].copy_from_slice(&[0xE8, 0x15, 0x00, 0x00, 0x00]);
    t[11] = 0xC3;
    t[0x10] = 0xC3;
    t[0x20..0x23].copy_from_slice(&[0x31, 0xC0, 0xC3]);
    t[0x40..0x44].copy_from_slice(&[0xFA, 0xE4, 0x60, 0xC3]);
    Program::parse(&common::build_xbe(&s)).expect("program")
}

#[test]
fn entry_lifts_and_calls_are_resolved() {
    let p = program();
    let d = discover(&p);
    let entry = d.analysis.functions.get(&0x11000).expect("entry function");
    assert!(entry.insts.contains_key(&0x11000));
    assert!(d.analysis.functions.contains_key(&0x11020));
    assert_eq!(d.kernel_calls.get(&0x11000), Some(&1));
    assert!(d.unresolved.is_empty());
}

#[test]
fn tls_callbacks_and_pointer_words_are_roots() {
    let d = discover(&program());
    assert!(d.analysis.functions.contains_key(&0x11010));
    assert!(d.candidates >= 2);
}

#[test]
fn privileged_instructions_are_reported_not_fatal() {
    let p = program();
    let l = lift(&p);
    assert!(l.found.instructions >= 4);
    assert!(!l.output.files.is_empty());
    for u in &l.found.unlifted {
        assert_eq!(u.privileged, matches!(u.raw >> 56, 0xFA | 0xE4));
    }
}

fn c_of(l: &relift_xbox::Lifted) -> String {
    l.output.files.iter().map(|f| f.text.as_str()).collect()
}

/// Ordered, a guest store (`mov [eax], ecx`) lowers to a release store and a
/// load (`mov edx, [eax]`) to an acquire load; unordered, neither appears
/// and the C is the plain lift's.
#[test]
fn an_ordered_lift_stores_release_and_loads_acquire() {
    let mut s = common::spec();
    s.sections[0].data[0..5].copy_from_slice(&[0x89, 0x08, 0x8B, 0x10, 0xC3]);
    let p = Program::parse(&common::build_xbe(&s)).expect("program");
    let on = c_of(&lift_ordered(&p, true));
    assert!(on.contains("rl_stlr("), "{on}");
    assert!(on.contains("rl_ldapr("), "{on}");
    let off = c_of(&lift_ordered(&p, false));
    assert!(
        !off.contains("rl_stlr(") && !off.contains("rl_ldapr("),
        "{off}"
    );
    assert_eq!(off, c_of(&lift(&p)));
}

#[test]
fn a_non_code_entry_is_refused() {
    let mut s = common::spec();
    s.entry = 0x12000;
    s.entry_key = 0xA8FC_57AB;
    assert!(Program::parse(&common::build_xbe(&s)).is_err());
}

#[test]
fn instruction_stamp_starts_at_the_failed_entry() {
    let mut s = common::spec();
    s.sections[0].data[..16].fill(0x66);
    s.sections[0].data[0] = 0x67;
    let p = Program::parse(&common::build_xbe(&s)).unwrap();
    let d = discover(&p);
    let stop = d.unlifted.iter().find(|u| u.at == 0x11000).unwrap();
    assert_eq!(stop.raw, 0x6766_6666_6666_6666);
}
