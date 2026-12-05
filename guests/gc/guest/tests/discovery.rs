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
