use relift_cpu_teak::{decode, lift_words};

#[test]
fn modify() {
    let mut seen = std::collections::BTreeSet::new();
    for word in 0..=u16::MAX {
        let Some((id @ (1..=2 | 84..=85 | 87..=88 | 101..=103 | 156..=165 | 168..=185), _, len)) =
            decode(word)
        else {
            continue;
        };
        let result = lift_words(0x100, &[word, if id == 164 { 15 } else { 0xface }]);
        if (id == 2 && word & 15 >= 14)
            || (matches!(id, 162 | 172 | 173) && word & 31 == 12)
            || (id == 164 && word & 7 == 3)
        {
            assert!(result.is_err());
            continue;
        }
        let block = result.unwrap_or_else(|_| panic!("form {id} word {word:04x}"));
        block.verify().unwrap();
        assert_eq!(block.len, len as u32);
        seen.insert(id);
    }
    assert_eq!(seen.len(), 37);
}
