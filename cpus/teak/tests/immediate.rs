use relift_cpu_teak::{decode, lift};
use relift_ir::Next;

#[test]
fn immediate_moves_and_clears_lift() {
    for word in 0..=u16::MAX {
        if let Some((207..=210 | 212 | 237 | 307..=309 | 314..=316, _, _)) = decode(word) {
            let block = lift(0x1234, word).unwrap_or_else(|e| panic!("{word:04x}: {e:?}"));
            block.verify().unwrap();
            assert_eq!(block.exit.next, Next::Const(0x1235));
        }
    }
}
