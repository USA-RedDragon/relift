use relift_cpu_teak::{decode, lift_words};

#[test]
fn repeat() {
    let mut seen = std::collections::BTreeSet::new();
    for word in 0..=u16::MAX {
        let Some((id @ (89..=95 | 106 | 153..=155), _, len)) = decode(word) else {
            continue;
        };
        if matches!(id, 90 | 154) && word & 31 == 12 {
            assert_eq!(
                relift_cpu_teak::named_stop(word),
                Some("teak.repeat.pc-bus")
            );
            continue;
        }
        let result = lift_words(0x100, &[word, 0xface]);
        let block = result.unwrap_or_else(|_| panic!("form {id} word {word:04x}"));
        block.verify().unwrap();
        assert_eq!(block.len, len as u32);
        seen.insert(id);
    }
    assert_eq!(seen.len(), 11);
}
