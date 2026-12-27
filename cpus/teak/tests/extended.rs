use relift_cpu_teak::lift_words;
use relift_ir::Next;

#[test]
fn extended_moves_require_an_operand() {
    for word in [0x0023, 0x0001, 0x8971, 0x8979] {
        assert!(lift_words(0, &[word]).is_err());
        for imm in [0, 1, 0x7fff, 0x8000, 0xffff] {
            let block = lift_words(0x10fff, &[word, imm]).expect("wide load");
            block.verify().unwrap();
            assert_eq!(block.exit.next, Next::Const(0x11001));
            assert_eq!(block.len, 2);
        }
    }
    assert!(lift_words(0, &[]).is_err());
    assert!(lift_words(0, &[0x0020, 0]).is_err());
    assert_eq!(lift_words(0, &[0, 0xffff]).unwrap().len, 1);
}
