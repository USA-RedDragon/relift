use relift_emit::{Function, Insn, Options, emit, emit_blocks};
use relift_guest::Frontend;
use relift_guest::toy::{Toy, word};
use std::collections::BTreeMap;

#[test]
fn single_blocks_match_explicit_functions_byte_for_byte() {
    let ret = word(3, 0, 0);
    let raw = u64::from(u32::from_le_bytes(ret));
    let blocks = [0x2010, 0x1000].map(|pc| (format!("f_{pc:x}"), Toy.lift(&ret, pc).unwrap(), raw));
    let explicit = [1, 0].map(|i| {
        let (name, block, raw) = &blocks[i];
        Function {
            name: name.clone(),
            entry: block.pc,
            guest_name: None,
            span: 4,
            insts: BTreeMap::from([(block.pc, Insn::Lifted { block, raw: *raw })]),
            tables: Default::default(),
            pads: Default::default(),
            guesses: Default::default(),
            entries: Default::default(),
        }
    });
    let opts = Options {
        window: 0x100,
        ..Options::default()
    };
    let expected = emit(&Toy, &explicit, &[], &opts);
    let actual = emit_blocks(&Toy, &blocks, &opts);
    assert_eq!(expected.undefined, 0);
    assert_eq!(actual.undefined, 0);
    assert!(expected.files.len() >= 2);
    assert_eq!(expected.files.len(), actual.files.len());
    for (a, b) in actual.files.iter().zip(&expected.files) {
        assert_eq!(a.name, b.name);
        assert_eq!(a.text, b.text);
    }
}
