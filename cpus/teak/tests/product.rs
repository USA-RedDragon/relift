use relift_cpu_teak::{decode, lift_words};

#[test]
fn products_and_paired_addresses() {
    let mut seen = std::collections::BTreeSet::new();
    for word in 0..=u16::MAX {
        let Some((id @ (48..=83 | 86 | 326..=328 | 350..=359 | 363..=442), _, len)) = decode(word)
        else {
            continue;
        };
        let result = lift_words(0x100, &[word, 0xface]);
        if id == 74 && word & 31 == 12 {
            assert!(result.is_err());
            continue;
        }
        let block = result.unwrap_or_else(|_| panic!("form {id} word {word:04x}"));
        block.verify().unwrap();
        assert_eq!(block.len, len as u32);
        seen.insert(id);
    }
    assert_eq!(seen.len(), 130);
}
