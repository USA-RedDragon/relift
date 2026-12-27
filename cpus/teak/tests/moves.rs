use relift_cpu_teak::{decode, lift_words};

#[test]
fn moves() {
    let mut seen = std::collections::BTreeSet::new();
    for word in 0..=u16::MAX {
        let Some((
            id @ (186..=199
            | 201..=206
            | 211
            | 213..=226
            | 228..=231
            | 236
            | 243..=260
            | 262
            | 264
            | 267..=282
            | 284..=306),
            _,
            len,
        )) = decode(word)
        else {
            continue;
        };
        let result = lift_words(0x100, &[word, 0xface]);
        if relift_cpu_teak::named_stop(word).is_some() {
            assert!(result.is_err());
            continue;
        }
        let block = result.unwrap_or_else(|_| panic!("form {id} word {word:04x}"));
        block.verify().unwrap();
        assert_eq!(block.len, len as u32);
        seen.insert(id);
    }
    assert_eq!(seen.len(), 97);
}
