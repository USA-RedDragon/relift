use super::{catalog_inputs, sampled_words};

#[test]
fn independent_bit_reverse_preserves_inline_words() {
    let launch = |p: &[u32]| catalog_inputs(p, 4, [2, 2, 2, 0xc0000, 0, 0]);
    let mut p = [0x7e047083, 0x7e060280, 0xf8001c0f, 0x302, 0xbf810000];
    let c = launch(&p).expect("bitwise pixel BFREV");
    let k = c.entries.keys().next().unwrap();
    assert_eq!(k.requirements, 4);
    assert_eq!(k.mode, 0xc0000);
    let mut words = &sampled_words(&c)[5..];
    let mut constants = std::collections::BTreeMap::new();
    let mut found = false;
    while let Some(&header) = words.first() {
        let count = (header >> 16) as usize;
        assert_ne!(count, 0);
        let (instruction, rest) = words.split_at(count);
        words = rest;
        match instruction {
            [0x4002b, ty, id, value] => {
                constants.insert((*ty, *id), *value);
            }
            [0x400cc, ty, _, operand] => {
                assert_eq!(constants[&(*ty, *operand)].reverse_bits(), 0xc000_0000);
                found = true;
            }
            _ => {}
        }
    }
    assert!(found);
    let mut flat = [
        0xbefc0302, 0xc80a0002, 0x7e060302, 0xf8001803, 0x302, 0xbf810000,
    ];
    let linked = |words: &[u32]| catalog_inputs(words, 2, [2, 2, 2, 0xc0000, 0, 1]);
    assert!(linked(&flat).is_ok());
    flat[2] = 0x7e067102;
    assert!(linked(&flat).is_err_and(|s| s.contains("V_BFREV_B32 outside lane-independent moves")));
    for src in [0, 1, 128, 192, 193, 208, 240, 248] {
        p[0] = 0x7e047000 | src;
        assert!(launch(&p).is_ok(), "source {src}");
    }
    for src in [2, 106, 124, 126, 209, 251, 253, 256, 258] {
        p[0] = 0x7e047000 | src;
        assert!(launch(&p).is_err(), "source {src}");
    }
    p[0] = 0x7e047103;
    p.swap(0, 1);
    assert!(launch(&p).is_ok());
    p[3] = 0x304;
    assert!(launch(&p).is_err());
}
