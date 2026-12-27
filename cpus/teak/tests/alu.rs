use relift_cpu_teak::{decode, lift_words};

#[test]
fn arithmetic_modes() {
    let mut seen = [false; 44];
    for word in 0..=u16::MAX {
        let Some((id @ 4..=47, _, len)) = decode(word) else {
            continue;
        };
        let reg = word & 31;
        let op = (word >> 9) & 15;
        let unsupported = match id {
            6 => reg == 12 || (matches!(reg, 11 | 24 | 25) && !matches!(op, 0..=3 | 6 | 7)),
            33 => matches!(reg, 12 | 24 | 25),
            35..=39 => word & 7 == 3,
            _ => false,
        };
        let result = lift_words(0x100, &[word, 0xface]);
        if unsupported {
            assert!(result.is_err());
        } else {
            let block = result.unwrap_or_else(|_| panic!("form {id} word {word:04x}"));
            block.verify().unwrap();
            assert_eq!(block.len, len as u32);
            seen[id - 4] = true;
        }
    }
    assert!(seen.into_iter().all(|hit| hit));
}
