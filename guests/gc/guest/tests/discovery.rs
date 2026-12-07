//! Discovery of `sup.dol`: a conditional return (`beqlr`) falls through to
//! the next instruction, which discovery must lift (it is the next
//! function's first instruction here).

const SUP: &[u8] = include_bytes!("../../formats/tests/prog/sup.dol");

#[test]
fn a_conditional_returns_fall_through_is_lifted() {
    let m = relift_gc::program::module(SUP).expect("a DOL");
    let fe = relift_gc::frontend::Gekko::default();
    let a = relift_analyze::discover(&fe, &m);
    let word = |pc: u64| {
        let b = m.bytes_at(pc).expect("in the DOL");
        u32::from_be_bytes([b[0], b[1], b[2], b[3]])
    };
    // Every conditional bclr (BO not "always", LK 0) is followed by lifted code.
    let mut seen = 0;
    for f in a.functions.values() {
        for &pc in f.insts.keys() {
            let w = word(pc);
            let bclr = w >> 26 == 19 && (w >> 1) & 0x3FF == 16 && w & 1 == 0;
            if bclr && (w >> 21) & 0x14 != 0x14 {
                seen += 1;
                assert!(
                    a.functions
                        .values()
                        .any(|g| g.insts.contains_key(&(pc + 4))),
                    "the fall-through of {w:#010x} at {pc:#x} is lifted"
                );
            }
        }
    }
    assert!(seen > 0, "sup.dol has a conditional return");
}

const HELLO: &[u8] = include_bytes!("../../formats/tests/prog/hello.dol");

/// libogc's `PPCEarlyInit` enters `PPCEarlyInitImpl` (0x800033C0) by an
/// `rfi` to its physical address 0x33C0: the physical constant makes its
/// cached alias a root.
#[test]
fn code_entered_by_its_physical_address_is_lifted() {
    let fe = relift_gc::frontend::Gekko::default();
    let m = relift_gc::program::module(HELLO).expect("a DOL");
    assert!(
        !relift_analyze::discover(&fe, &m)
            .functions
            .contains_key(&0x8000_33C0)
    );
    let m = relift_gc::program::with_physical_roots(&fe, m);
    assert!(
        relift_analyze::discover(&fe, &m)
            .functions
            .contains_key(&0x8000_33C0)
    );
}

/// newlib's `register_fini` (0x80003298) is reached only through the
/// `.ctors` table, a function pointer in a data section.
#[test]
fn code_named_by_a_pointer_in_data_is_lifted() {
    let fe = relift_gc::frontend::Gekko::default();
    let m = relift_gc::program::module(HELLO).expect("a DOL");
    assert!(m.roots.iter().any(|r| r.addr == 0x8000_3298));
    assert!(
        relift_analyze::discover(&fe, &m)
            .functions
            .contains_key(&0x8000_3298)
    );
}

/// A case of `_vfprintf_r`'s format switch (0x800133FC): its jump table's
/// base is spilled to the stack at 692(r1) and reloaded before the `bctr`;
/// the analysis follows it through the stack slot.
#[test]
fn code_only_a_spilled_jump_table_reaches_is_lifted() {
    let fe = relift_gc::frontend::Gekko::default();
    let m = relift_gc::program::module(HELLO).expect("a DOL");
    let m = relift_gc::program::with_physical_roots(&fe, m);
    let a = relift_analyze::discover(&fe, &m);
    assert!(
        a.functions
            .values()
            .any(|f| f.insts.contains_key(&0x8001_33FC)),
        "0x800133fc is lifted"
    );
}

const LESSON08: &[u8] = include_bytes!("../../formats/tests/prog/lesson08.dol");

/// libogc's `__SETVCDATTR` (0x80007D88) bounds its index with a conditional
/// return (`bgtlr` after `cmplwi r3,25`) and jumps through a table of
/// offsets from the table: its cases (0x80007EC8, one of them) are lifted.
#[test]
fn a_jump_table_bounded_by_a_conditional_return_is_followed() {
    let fe = relift_gc::frontend::Gekko::default();
    let m = relift_gc::program::module(LESSON08).expect("a DOL");
    let m = relift_gc::program::with_physical_roots(&fe, m);
    let a = relift_analyze::discover(&fe, &m);
    let lifted = |pc: u64| a.functions.values().any(|f| f.insts.contains_key(&pc));
    assert!(lifted(0x8000_7D88), "the function is lifted");
    assert!(lifted(0x8000_7EC8), "a case of its jump table is lifted");
}

/// The runs of text discovery leaves, reported and never lifted: libogc's
/// argv block after `__app_start`'s branch (data), the unreachable tail of
/// `main`'s closing loop, and five libogc functions nothing in the hello
/// calls or points at (`__ext_irq_handler`, `DCFlashInvalidate`,
/// `ICEnable` and its neighbours, `LCAllocOneTag` and its neighbours).
#[test]
fn the_hello_leaves_only_unreached_library_code_uncovered() {
    let fe = relift_gc::frontend::Gekko::default();
    let m = relift_gc::program::module(HELLO).expect("a DOL");
    let m = relift_gc::program::with_physical_roots(&fe, m);
    let a = relift_analyze::discover(&fe, &m);
    let starts: Vec<u64> = relift_gc::program::uncovered(&m, &a)
        .iter()
        .map(|r| r.0)
        .collect();
    assert_eq!(
        starts,
        [
            0x8000_3104,
            0x8000_3290,
            0x8000_bfe0,
            0x8000_d3f8,
            0x8000_d470,
            0x8000_d688
        ]
    );
}
