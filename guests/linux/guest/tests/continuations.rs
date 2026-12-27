use relift_analyze::outline_with;
use relift_cpu_x86::X64;
use relift_guest::{Module, Root, RootKind, Section, SectionKind};

fn module() -> Module {
    let mut image = vec![
        0x0f, 0xb6, 0x0f, 0x48, 0x8d, 0x15, 0x16, 0, 0, 0, 0x4c, 0x03, 0x7f, 8, 0x48, 0x63, 0x0c,
        0x8a, 0x48, 1, 0xd1, 0xff, 0xe1, 0xff, 0xc0, 0xc3,
    ];
    image.resize(32, 0);
    for i in [-9i32, -9, -7, 0, -9] {
        image.extend(i.to_le_bytes());
    }
    Module {
        name: "tag".into(),
        base: 0x1000,
        image,
        sections: vec![
            Section {
                addr: 0x1000,
                size: 26,
                kind: SectionKind::Code,
            },
            Section {
                addr: 0x1020,
                size: 20,
                kind: SectionKind::ReadOnly,
            },
        ],
        roots: vec![Root {
            addr: 0x1000,
            kind: RootKind::Unwind,
            name: None,
        }],
        pads: vec![],
        entry_regs: Default::default(),
    }
}

#[test]
fn unresolved_jump_keeps_its_edges_and_dispatches_to_independent_copies() {
    let m = module();
    let fe = X64::zen2();
    let mut layout = outline_with(&fe, &m, &mut |_| {});
    let before = layout.functions[&0x1000].clone();
    assert!(before.tables.is_empty());
    let ranges = std::iter::once(0x1000..0x101a).collect::<Vec<_>>();
    relift_analyze::continuations(&fe, &m, &mut layout, &ranges);
    assert_eq!(
        layout.functions.keys().copied().collect::<Vec<_>>(),
        [0x1000, 0x1017, 0x1019]
    );
    assert_eq!(layout.functions[&0x1000], before);
    assert!(layout.functions[&0x1017].contains(0x1019));
}
#[test]
fn ambiguity_and_noncode_are_not_crossed() {
    let mut m = module();
    let fe = X64::zen2();
    let mut l = outline_with(&fe, &m, &mut |_| {});
    let stats = relift_analyze::continuations(&fe, &m, &mut l, &[0x1000..0x101a, 0x1017..0x101a]);
    assert_eq!(stats.ambiguous, 1);
    assert!(stats.owners.is_empty());
    m.image[36..40].fill(0);
    let stats =
        relift_analyze::continuations(&fe, &m, &mut l, std::slice::from_ref(&(0x1000..0x101a)));
    assert_eq!(stats.tables, 1);
    assert_eq!(stats.owners.len(), 1);
    assert!(!l.functions.contains_key(&0x1019));
}
