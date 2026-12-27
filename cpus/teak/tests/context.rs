use relift_cpu_teak::{decode, lift_words};

#[test]
fn context() {
    let mut seen = std::collections::BTreeSet::new();
    for word in 0..=u16::MAX {
        let Some((id @ (96..=100 | 107..=113 | 115..=116 | 119), _, len)) = decode(word) else {
            continue;
        };
        let result = lift_words(0x100, &[word, 0xface]);
        let block = result.unwrap_or_else(|_| panic!("form {id} word {word:04x}"));
        block.verify().unwrap();
        assert_eq!(block.len, len as u32);
        seen.insert(id);
    }
    assert_eq!(seen.len(), 15);
}
