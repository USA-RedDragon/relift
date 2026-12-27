use relift_cpu_teak::{decode, lift};
use relift_ir::{Flow, Next};

#[test]
fn control_forms_lift_and_advance_one_word() {
    for word in 0..=u16::MAX {
        if let Some((0 | 120..=127 | 166 | 167, _, _)) = decode(word) {
            let block = lift(0x12fff, word).unwrap_or_else(|e| panic!("{word:04x}: {e:?}"));
            block.verify().unwrap();
            assert_eq!(block.exit.next, Next::Const(0x13000));
            assert_eq!(block.exit.flow, Flow::Jump);
            assert_eq!(block.len, 1);
        }
    }
    assert!(lift(0, 0x0020).is_err());
}
