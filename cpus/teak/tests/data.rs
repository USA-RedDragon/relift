use relift_cpu_teak::{decode, lift_words};

#[test]
fn data_word_moves() {
    let mut count = 0;
    for word in 0..=u16::MAX {
        if let Some((200 | 227 | 261 | 263 | 283, _, len)) = decode(word) {
            let block = lift_words(0x100, &[word, 0xface]).expect("data word move");
            block.verify().unwrap();
            assert_eq!(block.len, len as u32);
            count += 1;
        }
    }
    assert_eq!(count, 536);
}
